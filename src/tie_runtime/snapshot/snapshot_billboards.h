#ifndef TIE_RUNTIME_SNAPSHOT_BILLBOARDS_H
#define TIE_RUNTIME_SNAPSHOT_BILLBOARDS_H

/* Captures view-dependent billboard values while classic rendering computes
 * them. End-of-tick snapshot capture cannot reconstruct these values because
 * the renderer mutates the world-to-eye basis. BeginTick clears the cache so
 * entries not rendered during the tick remain invalid. */

#include <stdbool.h>
#include <stdint.h>

#include "tie_runtime/snapshot/snapshot_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Per-flight-slot debris/explosion sprite. pixel_scale_q8 is the final
 * rotscale_calcscale result, including its depth, damage, and clamp rules. */
typedef struct TieBillboardCaptureFlight {
	uint8_t species_idx; /* 0 = not captured this tick */
	uint8_t bitmap_idx;
	uint16_t pixel_scale_q8; /* engine calcscale OUTPUT (Q8.8) */
	uint16_t bound_hwidth;   /* species_table[bitmap_species].bound_hwidth */
	int16_t rotation_bam;
} TieBillboardCaptureFlight;

/* Per-craft-slot capture for the lightning bolt the classic engine
 * emits on critically damaged craft. `active == 0` means no bolt this
 * tick. */
typedef struct TieBillboardCaptureLightning {
	uint8_t active; /* 0 = not captured this tick */
	uint8_t species_idx;
	uint8_t bitmap_idx;
	uint16_t pixel_scale_q8;
	uint16_t bound_hwidth;
	int16_t rotation_bam;
} TieBillboardCaptureLightning;

/* Reset the cache for a new tick. Called by TieSnapshotBuilder_BeginTick. */
void TieBillboardCapture_BeginTick(void);

/* Capture a flight sprite using its current eye depth, animation scale,
 * and rotation. Non-bitmap opcodes are ignored. */
void TieBillboardCapture_Flight(uint16_t obj_slot, uint16_t op, int32_t eye_depth, uint16_t scale_q8,
								int16_t rotation_bam);

/* Called from draw_drawcraft's lightning emit branch. */
void TieBillboardCapture_Lightning(uint16_t craft_slot, uint16_t op, uint16_t pixel_scale_q8,
								   uint16_t bound_hwidth, int16_t rotation_bam);

/* The length of what is blowing up, for the Remastered explosion: the longest side of its model's bounding box
 * in raw model units, 0 when not known. Recorded when the engine turns the object at `slot` into an explosion and
 * read back by (slot, idnumber), so an entry left by an earlier object in the slot is never used. It is not
 * cleared each tick: the explosion lasts several. */
void TieBillboardCapture_ExplosionSource(uint16_t slot, uint16_t idnumber, uint32_t extent);
uint32_t TieBillboardCapture_ExplosionSourceFor(uint16_t slot, uint16_t idnumber);

/* A shot opened a craft's hull and leaves a blast mark there. The serial of `hit` is set here. */
void TieBillboardCapture_HullHit(const TieHullHit* hit);

/* The flight went back to a saved moment, as a replay does when it starts: the hits up to now didn't happen. */
void TieBillboardCapture_VoidHullHits(void);
/* The serial of the last hit that didn't happen. */
uint32_t TieBillboardCapture_HullHitVoid(void);

/* Copies the newest hits, the oldest first, and returns how many. */
uint16_t TieBillboardCapture_HullHits(TieHullHit out[TIE_MAX_HULL_HITS]);

/* Whether the last rendered tick had an explosion of species `ship_idx` in the slot, drawn or not. An explosion that
 * the engine makes after rendering has no valid previous position until the next tick moves it. */
bool TieBillboardCapture_HadExplosion(uint16_t slot, uint8_t ship_idx);

/* Drain accessors used by tie_snap_emit_billboards. */
const TieBillboardCaptureFlight* TieBillboardCapture_FlightSlot(uint16_t obj_slot);
const TieBillboardCaptureLightning* TieBillboardCapture_LightningSlot(uint16_t craft_slot);

#ifdef __cplusplus
}
#endif

#endif
