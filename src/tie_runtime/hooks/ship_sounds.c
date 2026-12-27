#include "tie_runtime/hooks/ship_sounds.h"

#include "tie/edition.h"
#include "tie/modelbounds.h"
#include "tie/modelmesh.h"
#include "tie/option.h"
#include "tie/tie.h"
#include "tie/transfm2.h"
#include "tie_runtime/audio/tftc_sounds.h"
#include "tie_runtime/species_id.h"

#include <math.h>

#define SHIP_SOUNDS_UNITS_PER_METRE 40.96f
/* How far a jump is heard, in metres. XWA plays all of them at full volume from
 * anywhere. Here they fade with the distance and start louder, so one at 2 km
 * is as loud as in XWA. */
#define SHIP_SOUNDS_JUMP_RANGE 5000.0f
#define SHIP_SOUNDS_JUMP_LEVEL 1.6f

/* Where TFTC-C's ships hum: from a point ahead of their centre, up to a radius,
 * in metres (AmbientSoundOffsetY and AmbientSoundDistance in its FlightModels
 * folder). Without a radius it is the length of the ship. */
static const struct {
	uint8_t species;
	int16_t ahead;
	int16_t radius;
} kShipHums[] = {
	{ TIE_SPECIES_FREIGHTER, 35, 200 },
	{ TIE_SPECIES_CARGO_FERRY, 0, 0 },
	{ TIE_SPECIES_MODULAR_CONVEYOR, 30, 150 },
	{ TIE_SPECIES_CONTAINER_TRANSPORT, 50, 200 },
	{ TIE_SPECIES_CORELLIAN_CORVETTE, 35, 200 },
	{ TIE_SPECIES_MODIFIED_CORVETTE, 35, 200 },
	{ TIE_SPECIES_NEBULON_B_FRIGATE, 100, 440 },
	{ TIE_SPECIES_NEBULON_B_2_FRIGATE, 100, 440 },
	{ TIE_SPECIES_C_3_PASSENGER_LINER, 30, 200 },
	{ TIE_SPECIES_CARRACK_CRUISER, 50, 250 },
	{ TIE_SPECIES_STRIKE_CRUISER, 50, 450 },
	{ TIE_SPECIES_ESCORT_CARRIER, 120, 514 },
	{ TIE_SPECIES_DREADNAUGHT, 140, 570 },
	{ TIE_SPECIES_CALAMARI_CRUISER, 300, 1000 },
	{ TIE_SPECIES_LIGHT_CALAMARI_CRUISER, 0, 512 },
	{ TIE_SPECIES_INTERDICTOR, 400, 1200 },
	{ TIE_SPECIES_VICTORY_STAR_DESTROYER, 200, 900 },
	{ TIE_SPECIES_IMPERIAL_STAR_DESTROYER, 400, 1200 },
	{ TIE_SPECIES_PLATFORM_XQ1, 0, 1000 },
	{ TIE_SPECIES_PLATFORM_XQ2, 0, 1000 },
	{ TIE_SPECIES_PLATFORM_XQ3, 0, 1000 },
	{ TIE_SPECIES_PLATFORM_XQ4, 0, 1000 },
	{ TIE_SPECIES_PLATFORM_XQ5, 0, 1000 },
	{ TIE_SPECIES_PLATFORM_XQ6, 0, 1000 },
	{ TIE_SPECIES_FACTORY, 0, 500 },
};

/* A point seen from a ship, in model units. */
typedef struct ShipPoint {
	float right, up, behind;
} ShipPoint;

/* The game only works out the axes of the ships it draws or aims at, so this
 * takes them from the ship's angles, as fview_calcrotatemove and
 * fview_calcrotateorient do, and leaves the ship as it is. */
static ShipPoint ShipSounds_From(const FlightObject* ship, int32_t x, int32_t y, int32_t z) {
	const float to_radians = 3.14159265f / 32768.0f;
	const float ch = cosf((float)ship->heading * to_radians), sh = sinf((float)ship->heading * to_radians);
	const float cp = cosf((float)ship->pitch * to_radians), sp = sinf((float)ship->pitch * to_radians);
	const float cr = cosf((float)ship->roll * to_radians), sr = sinf((float)ship->roll * to_radians);
	const float dx = (float)(x - ship->world_x);
	const float dy = (float)(y - ship->world_y);
	const float dz = (float)(z - ship->world_z);
	/* Before the roll. */
	const float right = dx * ch - dy * sh;
	const float up = dz * sp - (dx * sh + dy * ch) * cp;
	const float ahead = (dx * sh + dy * ch) * sp + dz * cp;
	return (ShipPoint) { right * cr + up * sr, up * cr - right * sr, -ahead };
}

/* As XWA's: 1 at the source of the hum, and less with the square of the
 * distance, down to 0 at the radius. */
static float ShipSounds_Hum(const FlightObject* ship) {
	for (size_t i = 0; i < sizeof kShipHums / sizeof kShipHums[0]; ++i) {
		if (kShipHums[i].species != ship->ship_idx)
			continue;
		const float radius = kShipHums[i].radius ? (float)kShipHums[i].radius * SHIP_SOUNDS_UNITS_PER_METRE
												 : (float)modelbounds_getmaxextent(ship->ship_idx);
		const ShipPoint p = ShipSounds_From(ship, camera.x, camera.y, camera.z);
		const float behind = p.behind + (float)kShipHums[i].ahead * SHIP_SOUNDS_UNITS_PER_METRE;
		const float distance = (p.right * p.right + p.up * p.up + behind * behind) / (radius * radius);
		return distance < 1.0f ? (126.0f * (1.0f - distance) + 1.0f) / 127.0f : 0.0f;
	}
	return 0.0f;
}

/* How strong the wash of the ship's engines is where the player is, 0 to 1, as
 * XWA's collide_ApplyEngineWashDamage: a cone behind each engine that still
 * works, 8 times as long as the engine and at most twice as long as the ship. */
static float ShipSounds_Wash(const FlightObject* ship, const FlightObject* player) {
	const int species = ship->ship_idx;
	const CraftData* craft = ship->craft_ptr;
	if (ship->genus < GENUS_FREIGHTER || ship->genus > GENUS_STARSHIP || !craft->status_flags ||
		!craft->throttle_speed)
		return 0.0f;
	const float length = (float)modelbounds_getmaxextent(species);
	const ShipPoint p = ShipSounds_From(ship, player->world_x, player->world_y, player->world_z);
	if (p.behind < -length || p.behind > 3.0f * length)
		return 0.0f;
	float strongest = 0.0f;
	const int meshes = modelmesh_getcount((uint16_t)species);
	for (int mesh = 0; mesh < meshes && mesh < (int)sizeof craft->mesh_component_hp; ++mesh) {
		if (modelmesh_gettype((uint16_t)species, mesh) != TIE_MESH_ENGINE || !craft->mesh_component_hp[mesh])
			continue;
		const float min_y = (float)modelmesh_getboundsminy((uint16_t)species, mesh);
		float width =
			(float)(modelmesh_getboundsmaxx((uint16_t)species, mesh) - modelmesh_getboundsminx((uint16_t)species, mesh));
		float height =
			(float)(modelmesh_getboundsmaxz((uint16_t)species, mesh) - modelmesh_getboundsminz((uint16_t)species, mesh));
		const float size = fmaxf((float)modelmesh_getboundsmaxy((uint16_t)species, mesh) - min_y, fmaxf(width, height));
		const float reach = fminf(8.0f * size, 2.0f * length);
		const float into = p.behind - min_y;
		if (into <= 0.0f || into > reach)
			continue;
		/* XWA's exception for the lower engines of this cruiser. */
		if (species == TIE_SPECIES_CALAMARI_CRUISER && modelmesh_getcenterz((uint16_t)species, mesh) < 0 &&
			p.up > (float)modelmesh_getboundsmaxz((uint16_t)species, mesh))
			continue;
		width *= 1.5f * (1.0f + into / reach);
		height *= 1.5f * (1.0f + into / reach);
		const float right = fabsf(p.right - (float)modelmesh_getcenterx((uint16_t)species, mesh));
		const float up = fabsf(p.up - (float)modelmesh_getcenterz((uint16_t)species, mesh));
		if (right > width || up > height)
			continue;
		const float damage =
			reach / 256.0f * (1.0f - into / reach) * (1.0f - (right + up) / (width + height));
		strongest = fmaxf(strongest, damage);
	}
	return fminf(16.0f * strongest / 127.0f, 1.0f);
}

static bool ShipSounds_On(void) { return TIE_FLIGHT_TIE98 && sfxenabled && inflight_sound_vol; }

void TieShipSounds_Jump(uint16_t obj_idx, bool arriving) {
	if (!ShipSounds_On() || obj_idx >= NUM_CRAFTS || obj_idx == pstate.object_idx)
		return;
	const FlightObject* ship = &objects[obj_idx];
	const float dx = (float)(ship->world_x - camera.x);
	const float dy = (float)(ship->world_y - camera.y);
	const float dz = (float)(ship->world_z - camera.z);
	const float distance = sqrtf(dx * dx + dy * dy + dz * dz);
	const float level = 1.0f - distance / (SHIP_SOUNDS_JUMP_RANGE * SHIP_SOUNDS_UNITS_PER_METRE);
	if (level <= 0.0f)
		return;
	const float right =
		(dx * (float)worldeyeA1 + dy * (float)worldeyeB1 + dz * (float)worldeyeC1) / 32768.0f / fmaxf(distance, 1.0f);
	const int pan = (int)(63.5f * (1.0f + fmaxf(-1.0f, fminf(right, 1.0f))));
	TieTftcSounds_Play(arriving ? TIE_TFTC_JUMP_IN : TIE_TFTC_JUMP_OUT, ship->ship_idx, ship->fg_idx,
					   level * SHIP_SOUNDS_JUMP_LEVEL, pan, (int)(125.0f * level));
}

void TieShipSounds_Update(void) {
	TieTftcLoop loops[2 * NUM_CRAFTS];
	size_t count = 0;
	const bool heard = ShipSounds_On();
	const FlightObject* player = pstate.object_idx < NUM_CRAFTS ? &objects[pstate.object_idx] : NULL;
	for (uint16_t i = 0; heard && i < NUM_CRAFTS; ++i) {
		const FlightObject* ship = &objects[i];
		if (i == pstate.object_idx || !ship->ship_idx || !ship->craft_ptr)
			continue;
		const float hum = ShipSounds_Hum(ship);
		if (hum > 0.0f)
			loops[count++] = (TieTftcLoop) { TIE_TFTC_HUM, ship->ship_idx, hum };
		const float wash = player && player->ship_idx ? ShipSounds_Wash(ship, player) : 0.0f;
		if (wash > 0.0f)
			loops[count++] = (TieTftcLoop) { TIE_TFTC_ENGINE_WASH, ship->ship_idx, wash };
	}
	TieTftcSounds_SetLoops(loops, count);
}
