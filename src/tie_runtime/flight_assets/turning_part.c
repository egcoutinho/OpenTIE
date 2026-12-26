#include "tie_runtime/flight_assets/turning_part.h"

#include "tie/spec.h"

#include <math.h>

#define GUNNER_SLOT 2 /* WeaponSlot.type */
#define NO_TARGET 0xFFFFu
/* CraftData.current_order: below this one, the original's turrets don't move either (anim_updateanimation). */
#define FIRST_ACTIVE_ORDER 3
#define ROTATION_TO_RADIANS (2.0f * 3.14159265358979323846f / 256.0f)

static float TurningPart_Dot(TieModelVec3f a, TieModelVec3f b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

/* The world position of a craft or a static object. */
static bool TurningPart_ObjectPosition(uint16_t object, int32_t out[3]) {
	if (object < NUM_OBJECTS) {
		const FlightObject* o = &objects[object];
		out[0] = o->world_x;
		out[1] = o->world_y;
		out[2] = o->world_z;
		return o->ship_idx != 0;
	}
	if (object < OBJ_REF_STATIC_BASE || object >= OBJ_REF_STATIC_BASE + NUM_STATIC_OBJECTS)
		return false;
	const StaticObject* s = &staticobjects[object - OBJ_REF_STATIC_BASE];
	out[0] = (int32_t)s->world_x * 256;
	out[1] = (int32_t)s->world_y * 256;
	out[2] = (int32_t)s->world_z * 256;
	return s->species != 0;
}

bool TieTurningPart_Target(const FlightObject* ship, uint8_t original, TieModelVec3f* target) {
	const CraftData* craft = ship->craft_ptr;
	if (!craft || !craft->status_flags || craft->current_order < FIRST_ACTIVE_ORDER)
		return false;
	const SpecData* spec = &spec_data[craft->species_idx];
	const int slots = sizeof craft->weapon_slots / sizeof craft->weapon_slots[0];
	bool found = false;
	/* A part with several gunners follows the last one, as in the original. */
	for (int w = 0; w < craft->weapon_group_cnt && w < slots; ++w) {
		const WeaponSlot* slot = &craft->weapon_slots[w];
		int32_t at[3];
		if (slot->type != GUNNER_SLOT || spec->hp[w].component != original || slot->target_obj == NO_TARGET ||
			!TurningPart_ObjectPosition(slot->target_obj, at))
			continue;
		const float x = (float)((int64_t)at[0] - ship->world_x);
		const float y = (float)((int64_t)at[1] - ship->world_y);
		const float z = (float)((int64_t)at[2] - ship->world_z);
		const float q15 = 1.0f / 32768.0f;
		*target = (TieModelVec3f) { (x * ship->side_x + y * ship->side_y + z * ship->side_z) * q15,
									-(x * ship->fwd_x + y * ship->fwd_y + z * ship->fwd_z) * q15,
									(x * ship->up_x + y * ship->up_y + z * ship->up_z) * q15 };
		found = true;
	}
	return found;
}

float TieTurningPart_Angle(const TieTurningPart* part, uint8_t rotation, const TieModelVec3f* target) {
	if (part->closed)
		return part->closed_angle * fminf((float)rotation / part->closed, 1.0f);
	if (!target && TurningPart_Dot(part->original_front, part->original_front) == 0.0f)
		return 0.0f; /* the original has it fixed */
	TieModelVec3f to;
	if (target) {
		to = (TieModelVec3f) { target->x - part->pivot.x, target->y - part->pivot.y, target->z - part->pivot.z };
	} else {
		const float cosine = cosf(rotation * ROTATION_TO_RADIANS);
		const float sine = sinf(rotation * ROTATION_TO_RADIANS);
		to = (TieModelVec3f) { part->original_front.x * cosine + part->original_side.x * sine,
							   part->original_front.y * cosine + part->original_side.y * sine,
							   part->original_front.z * cosine + part->original_side.z * sine };
	}
	return atan2f(TurningPart_Dot(to, part->side), TurningPart_Dot(to, part->front));
}

TieModelVec3f TieTurningPart_Turn(const TieTurningPart* part, TieModelVec3f point, float angle) {
	const TieModelVec3f from = { point.x - part->pivot.x, point.y - part->pivot.y, point.z - part->pivot.z };
	const TieModelVec3f axis = part->axis;
	const TieModelVec3f across = { axis.y * from.z - axis.z * from.y, axis.z * from.x - axis.x * from.z,
								   axis.x * from.y - axis.y * from.x };
	const float cosine = cosf(angle);
	const float sine = sinf(angle);
	const float along = TurningPart_Dot(axis, from) * (1.0f - cosine);
	return (TieModelVec3f) { part->pivot.x + from.x * cosine + across.x * sine + axis.x * along,
							 part->pivot.y + from.y * cosine + across.y * sine + axis.y * along,
							 part->pivot.z + from.z * cosine + across.z * sine + axis.z * along };
}
