/*
 * SNAPSHOT-ONLY support module — see snapshot_billboards.h for design.
 *
 * Classic tie_core behaviour is NOT modified by this module. Capture
 * sites are single-line writes to the static arrays below; classic
 * rendering reads nothing from here.
 */

#include "tie_runtime/snapshot/snapshot_billboards.h"

#include "tie_runtime/snapshot/animop.h"
#include "tie/rotscale.h"
#include "tie/tie.h" /* NUM_OBJECTS, NUM_CRAFTS */

#include <string.h>

static TieBillboardCaptureFlight s_flight_capture[NUM_OBJECTS];
static TieBillboardCaptureLightning s_lightning_capture[NUM_CRAFTS];

static struct {
	uint16_t id;
	uint32_t extent;
} s_explosion_source[NUM_OBJECTS];

/* A ring: the hit with serial s is at s % TIE_MAX_HULL_HITS. */
static TieHullHit s_hull_hits[TIE_MAX_HULL_HITS];
static uint32_t s_hull_hit_serial, s_hull_hit_void;

/* The species of the explosion that each slot had when the tick was rendered; 0 = none. */
static uint8_t s_rendered_explosion[NUM_OBJECTS];

void TieBillboardCapture_ExplosionSource(uint16_t slot, uint16_t idnumber, uint32_t extent) {
	if (slot >= NUM_OBJECTS)
		return;
	s_explosion_source[slot].id = idnumber;
	s_explosion_source[slot].extent = extent;
}

uint32_t TieBillboardCapture_ExplosionSourceFor(uint16_t slot, uint16_t idnumber) {
	if (slot >= NUM_OBJECTS || s_explosion_source[slot].id != idnumber)
		return 0;
	return s_explosion_source[slot].extent;
}

void TieBillboardCapture_HullHit(const TieHullHit* hit) {
	const uint32_t serial = ++s_hull_hit_serial;
	s_hull_hits[serial % TIE_MAX_HULL_HITS] = *hit;
	s_hull_hits[serial % TIE_MAX_HULL_HITS].serial = serial;
}

void TieBillboardCapture_VoidHullHits(void) { s_hull_hit_void = s_hull_hit_serial; }

uint32_t TieBillboardCapture_HullHitVoid(void) { return s_hull_hit_void; }

uint16_t TieBillboardCapture_HullHits(TieHullHit out[TIE_MAX_HULL_HITS]) {
	const uint32_t count = s_hull_hit_serial < TIE_MAX_HULL_HITS ? s_hull_hit_serial : TIE_MAX_HULL_HITS;
	for (uint32_t h = 0; h < count; ++h)
		out[h] = s_hull_hits[(s_hull_hit_serial - count + 1 + h) % TIE_MAX_HULL_HITS];
	return (uint16_t)count;
}

void TieBillboardCapture_BeginTick(void) {
	memset(s_flight_capture, 0, sizeof s_flight_capture);
	memset(s_lightning_capture, 0, sizeof s_lightning_capture);
	for (uint16_t i = 0; i < NUM_OBJECTS; ++i)
		s_rendered_explosion[i] = objects[i].genus == GENUS_EXPLOSION ? objects[i].ship_idx : 0;
}

bool TieBillboardCapture_HadExplosion(uint16_t slot, uint8_t ship_idx) {
	return slot < NUM_OBJECTS && ship_idx != 0 && s_rendered_explosion[slot] == ship_idx;
}

void TieBillboardCapture_Flight(uint16_t obj_slot, uint16_t op, int32_t eye_depth, uint16_t scale_q8,
								int16_t rotation_bam) {
	if (obj_slot >= NUM_OBJECTS)
		return;
	if (!animop_is_bitmap((AnimOp)op))
		return;

	/* species_idx == 0 in species_table[] is the free-slot sentinel; the
	 * engine never points draw_data at a real billboard with species 0,
	 * so this can only fire if op encodes an unusual value. Reject so the
	 * snapshot's "species == 0 means invalid" invariant holds. */
	uint8_t species_idx = animop_bitmap_species((AnimOp)op);
	if (species_idx == TIE_SPECIES_NONE)
		return;

	const uint16_t bound_hwidth = species_table[species_idx].bound_hwidth;
	const uint16_t pixel_scale_q8 = (uint16_t)rotscale_calcscale(eye_depth, bound_hwidth, scale_q8);
	TieBillboardCaptureFlight* out = &s_flight_capture[obj_slot];
	out->species_idx = species_idx;
	out->bitmap_idx = animop_bitmap_index((AnimOp)op);
	out->pixel_scale_q8 = pixel_scale_q8;
	out->bound_hwidth = bound_hwidth;
	out->rotation_bam = rotation_bam;
}

void TieBillboardCapture_Lightning(uint16_t craft_slot, uint16_t op, uint16_t pixel_scale_q8,
								   uint16_t bound_hwidth, int16_t rotation_bam) {
	if (craft_slot >= NUM_CRAFTS)
		return;
	if (!animop_is_bitmap((AnimOp)op))
		return;

	uint8_t species_idx = animop_bitmap_species((AnimOp)op);
	if (species_idx == TIE_SPECIES_NONE)
		return;

	TieBillboardCaptureLightning* out = &s_lightning_capture[craft_slot];
	out->active = 1;
	out->species_idx = species_idx;
	out->bitmap_idx = animop_bitmap_index((AnimOp)op);
	out->pixel_scale_q8 = pixel_scale_q8;
	out->bound_hwidth = bound_hwidth;
	out->rotation_bam = rotation_bam;
}

const TieBillboardCaptureFlight* TieBillboardCapture_FlightSlot(uint16_t obj_slot) {
	if (obj_slot >= NUM_OBJECTS)
		return NULL;
	return &s_flight_capture[obj_slot];
}

const TieBillboardCaptureLightning* TieBillboardCapture_LightningSlot(uint16_t craft_slot) {
	if (craft_slot >= NUM_CRAFTS)
		return NULL;
	return &s_lightning_capture[craft_slot];
}
