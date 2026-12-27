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
#include <string.h>

#define SHIP_SOUNDS_UNITS_PER_METRE 40.96f
/* How far a jump is heard, in metres. XWA plays all of them at full volume from
 * anywhere. Here they fade with the distance and start louder, so one at 2 km
 * is as loud as in XWA. */
#define SHIP_SOUNDS_JUMP_RANGE 5000.0f
#define SHIP_SOUNDS_JUMP_LEVEL 1.6f
/* Nearer than this to where a hum comes from, in metres, it moves to the middle
 * little by little, so it doesn't jump from one side to the other. */
#define SHIP_SOUNDS_HUM_SIDES 50.0f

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

typedef struct ShipAxes {
	float right[3], up[3], ahead[3];
} ShipAxes;

/* The game only works out the axes of the ships it draws or aims at, so this
 * takes them from the ship's angles, as fview_calcrotatemove and
 * fview_calcrotateorient do, and leaves the ship as it is. */
static ShipAxes ShipSounds_Axes(const FlightObject* ship) {
	const float to_radians = 3.14159265f / 32768.0f;
	const float ch = cosf((float)ship->heading * to_radians), sh = sinf((float)ship->heading * to_radians);
	const float cp = cosf((float)ship->pitch * to_radians), sp = sinf((float)ship->pitch * to_radians);
	const float cr = cosf((float)ship->roll * to_radians), sr = sinf((float)ship->roll * to_radians);
	/* Before the roll. */
	const float right[3] = { ch, -sh, 0.0f };
	const float up[3] = { -sh * cp, -ch * cp, sp };
	ShipAxes axes = { .ahead = { sh * sp, ch * sp, cp } };
	for (int i = 0; i < 3; ++i) {
		axes.right[i] = right[i] * cr + up[i] * sr;
		axes.up[i] = up[i] * cr - right[i] * sr;
	}
	return axes;
}

static float ShipSounds_Dot(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

/* A point of the world, seen from a ship. All positions here are those of the
 * previous frame, as in fsfx_calcvolume, because the camera still is there. */
static ShipPoint ShipSounds_From(const FlightObject* ship, const ShipAxes* axes, int32_t x, int32_t y, int32_t z) {
	const float d[3] = { (float)(x - ship->world_x_prev), (float)(y - ship->world_y_prev),
						 (float)(z - ship->world_z_prev) };
	return (ShipPoint) { ShipSounds_Dot(d, axes->right), ShipSounds_Dot(d, axes->up),
						 -ShipSounds_Dot(d, axes->ahead) };
}

/* And back: where a point of a ship is in the world. */
static void ShipSounds_ToWorld(const FlightObject* ship, const ShipAxes* axes, ShipPoint p, float pos[3]) {
	const float origin[3] = { (float)ship->world_x_prev, (float)ship->world_y_prev, (float)ship->world_z_prev };
	for (int i = 0; i < 3; ++i)
		pos[i] = origin[i] + p.right * axes->right[i] + p.up * axes->up[i] - p.behind * axes->ahead[i];
}

/* Moves a point near the listener to the front of them. The nearer it was, the
 * closer to straight ahead it is heard. */
static void ShipSounds_SoftenSides(const TieTftcListener* listener, float pos[3]) {
	const float near_by = SHIP_SOUNDS_HUM_SIDES * SHIP_SOUNDS_UNITS_PER_METRE;
	const float d[3] = { pos[0] - listener->pos[0], pos[1] - listener->pos[1], pos[2] - listener->pos[2] };
	const float left = near_by * near_by - ShipSounds_Dot(d, d);
	if (left <= 0.0f)
		return;
	for (int i = 0; i < 3; ++i)
		pos[i] += listener->front[i] * sqrtf(left);
}

static float ShipSounds_Nearest(float at, int min, int max) {
	const float middle = (float)(min + max) / 2.0f, quarter = (float)(max - min) / 4.0f;
	return fmaxf(middle - quarter, fminf(at, middle + quarter));
}

/* Where the hum comes from with 3D sound: the point nearest to the camera in a
 * box half as long, wide and high as the ship. So a long ship is heard from below
 * while the player flies over it, and not from its centre far ahead or behind. */
static ShipPoint ShipSounds_HumPoint(int species, ShipPoint camera_at) {
	return (ShipPoint) {
		.right = ShipSounds_Nearest(camera_at.right, modelbounds_getminx(species), modelbounds_getmaxx(species)),
		.up = ShipSounds_Nearest(camera_at.up, modelbounds_getminz(species), modelbounds_getmaxz(species)),
		.behind = ShipSounds_Nearest(camera_at.behind, modelbounds_getminy(species), modelbounds_getmaxy(species)),
	};
}

/* As XWA's: 1 at the source of the hum, and less with the square of the
 * distance, down to 0 at the radius. */
static float ShipSounds_Hum(const FlightObject* ship, ShipPoint p) {
	for (size_t i = 0; i < sizeof kShipHums / sizeof kShipHums[0]; ++i) {
		if (kShipHums[i].species != ship->ship_idx)
			continue;
		const float radius = kShipHums[i].radius ? (float)kShipHums[i].radius * SHIP_SOUNDS_UNITS_PER_METRE
												 : (float)modelbounds_getmaxextent(ship->ship_idx);
		const float behind = p.behind + (float)kShipHums[i].ahead * SHIP_SOUNDS_UNITS_PER_METRE;
		const float distance = (p.right * p.right + p.up * p.up + behind * behind) / (radius * radius);
		return distance < 1.0f ? (126.0f * (1.0f - distance) + 1.0f) / 127.0f : 0.0f;
	}
	return 0.0f;
}

/* How strong the wash of the ship's engines is where the player is, 0 to 1, as
 * XWA's collide_ApplyEngineWashDamage: a cone behind each engine that still
 * works, 8 times as long as the engine and at most twice as long as the ship.
 * `source` is where it comes from: between the engines, nearer to the closest. */
static float ShipSounds_Wash(const FlightObject* ship, ShipPoint p, ShipPoint* source) {
	const int species = ship->ship_idx;
	const CraftData* craft = ship->craft_ptr;
	if (ship->genus < GENUS_FREIGHTER || ship->genus > GENUS_STARSHIP || !craft->status_flags ||
		!craft->throttle_speed)
		return 0.0f;
	const float length = (float)modelbounds_getmaxextent(species);
	if (p.behind < -length || p.behind > 3.0f * length)
		return 0.0f;
	float strongest = 0.0f, total = 0.0f;
	*source = (ShipPoint) { 0 };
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
		const float to_right = p.right - (float)modelmesh_getcenterx((uint16_t)species, mesh);
		const float to_up = p.up - (float)modelmesh_getcenterz((uint16_t)species, mesh);
		const float closeness = 1.0f / (into * into + to_right * to_right + to_up * to_up + size * size + 1.0f);
		total += closeness;
		source->right += closeness * (p.right - to_right);
		source->up += closeness * (p.up - to_up);
		source->behind += closeness * min_y;
		if (into <= 0.0f || into > reach)
			continue;
		/* XWA's exception for the lower engines of this cruiser. */
		if (species == TIE_SPECIES_CALAMARI_CRUISER && modelmesh_getcenterz((uint16_t)species, mesh) < 0 &&
			p.up > (float)modelmesh_getboundsmaxz((uint16_t)species, mesh))
			continue;
		width *= 1.5f * (1.0f + into / reach);
		height *= 1.5f * (1.0f + into / reach);
		const float right = fabsf(to_right);
		const float up = fabsf(to_up);
		if (right > width || up > height)
			continue;
		const float damage =
			reach / 256.0f * (1.0f - into / reach) * (1.0f - (right + up) / (width + height));
		strongest = fmaxf(strongest, damage);
	}
	if (total > 0.0f) {
		source->right /= total;
		source->up /= total;
		source->behind /= total;
	}
	return fminf(16.0f * strongest / 127.0f, 1.0f);
}

static bool ShipSounds_On(void) { return TIE_FLIGHT_TIE98 && sfxenabled && inflight_sound_vol; }

void TieShipSounds_Jump(uint16_t obj_idx, bool arriving) {
	if (!ShipSounds_On() || obj_idx >= NUM_CRAFTS || obj_idx == pstate.object_idx)
		return;
	const FlightObject* ship = &objects[obj_idx];
	const float dx = (float)(ship->world_x_prev - camera.x);
	const float dy = (float)(ship->world_y_prev - camera.y);
	const float dz = (float)(ship->world_z_prev - camera.z);
	const float distance = sqrtf(dx * dx + dy * dy + dz * dz);
	const float level = 1.0f - distance / (SHIP_SOUNDS_JUMP_RANGE * SHIP_SOUNDS_UNITS_PER_METRE);
	if (level <= 0.0f)
		return;
	const float right =
		(dx * (float)worldeyeA1 + dy * (float)worldeyeB1 + dz * (float)worldeyeC1) / 32768.0f / fmaxf(distance, 1.0f);
	const int pan = (int)(63.5f * (1.0f + fmaxf(-1.0f, fminf(right, 1.0f))));
	/* It stays where the ship jumped. */
	TieTftcPlace place = TieShipSounds_Place(obj_idx);
	place.object = TIE_TFTC_NO_OBJECT;
	place.level = level * SHIP_SOUNDS_JUMP_LEVEL;
	TieTftcSounds_Play(arriving ? TIE_TFTC_JUMP_IN : TIE_TFTC_JUMP_OUT, ship->ship_idx, ship->fg_idx,
					   level * SHIP_SOUNDS_JUMP_LEVEL, pan, (int)(125.0f * level), &place);
}

TieTftcPlace TieShipSounds_Place(uint16_t obj_idx) {
	const FlightObject* object = &objects[obj_idx];
	return (TieTftcPlace) {
		.pos = { (float)object->world_x_prev, (float)object->world_y_prev, (float)object->world_z_prev },
		.object = obj_idx,
		.age = (uint16_t)object->age_ticks,
	};
}

/* The age of an object goes up once a second. It starts again when the slot goes
 * to another one, and when the object blows up. */
static void ShipSounds_Follow(TieTftcPlace* place) {
	const FlightObject* object = &objects[place->object];
	if (!object->ship_idx || (uint16_t)object->age_ticks < place->age) {
		place->object = TIE_TFTC_NO_OBJECT;
		return;
	}
	const TieTftcPlace now = TieShipSounds_Place(place->object);
	memcpy(place->pos, now.pos, sizeof place->pos);
	place->age = now.age;
}

/* The player hears from the camera, and so also in the outside views. */
static TieTftcListener ShipSounds_Listener(void) {
	return (TieTftcListener) {
		.pos = { (float)camera.x, (float)camera.y, (float)camera.z },
		.front = { (float)worldeyeA3 / 32768.0f, (float)worldeyeB3 / 32768.0f, (float)worldeyeC3 / 32768.0f },
		.up = { -(float)worldeyeA2 / 32768.0f, -(float)worldeyeB2 / 32768.0f, -(float)worldeyeC2 / 32768.0f },
	};
}

void TieShipSounds_Update(void) {
	TieTftcLoop loops[2 * NUM_CRAFTS];
	size_t count = 0;
	const TieTftcListener listener = ShipSounds_Listener();
	const bool heard = ShipSounds_On();
	const FlightObject* player = pstate.object_idx < NUM_CRAFTS ? &objects[pstate.object_idx] : NULL;
	for (uint16_t i = 0; heard && i < NUM_CRAFTS; ++i) {
		const FlightObject* ship = &objects[i];
		if (i == pstate.object_idx || !ship->ship_idx || !ship->craft_ptr)
			continue;
		const ShipAxes axes = ShipSounds_Axes(ship);
		const ShipPoint camera_at = ShipSounds_From(ship, &axes, camera.x, camera.y, camera.z);
		const float hum = ShipSounds_Hum(ship, camera_at);
		if (hum > 0.0f) {
			TieTftcLoop* loop = &loops[count++];
			*loop = (TieTftcLoop) { .sound_id = TIE_TFTC_HUM, .species = ship->ship_idx, .level = hum, .object = i };
			ShipSounds_ToWorld(ship, &axes, ShipSounds_HumPoint(ship->ship_idx, camera_at), loop->pos);
			ShipSounds_SoftenSides(&listener, loop->pos);
		}
		if (!player || !player->ship_idx)
			continue;
		const ShipPoint player_at =
			ShipSounds_From(ship, &axes, player->world_x_prev, player->world_y_prev, player->world_z_prev);
		ShipPoint engines;
		const float wash = ShipSounds_Wash(ship, player_at, &engines);
		if (wash > 0.0f) {
			TieTftcLoop* loop = &loops[count++];
			*loop = (TieTftcLoop) {
				.sound_id = TIE_TFTC_ENGINE_WASH, .species = ship->ship_idx, .level = wash, .object = i
			};
			ShipSounds_ToWorld(ship, &axes, engines, loop->pos);
		}
	}
	TieTftcSounds_SetLoops(loops, count);
	TieTftcSounds_Move(&listener, ShipSounds_Follow);
}
