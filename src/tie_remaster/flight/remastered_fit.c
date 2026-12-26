#include "tie_remaster/flight/remastered_fit.h"

#include "aeron/asset/opt_model.h"
#include "aeron/log.h"
#include "tie/modelmesh.h"
#include "tie_remaster/flight/remastered_ship_parts.h"
#include "tie_remaster/flight/remastered_split.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SHIP_HIDDEN_SET "hidden_by_profile.default"
#define SHIP_FOIL_GROUP "sfoils"

const TieRemasteredShipEntry* TieShipFit_Find(uint16_t species) {
	for (size_t i = 0; i < TIE_REMASTERED_SHIP_COUNT; ++i)
		if (kTieRemasteredShips[i].species == species)
			return &kTieRemasteredShips[i];
	return NULL;
}

const AeronFlightComponentSet* TieShipFit_HiddenParts(const AeronFlightModel* model) {
	for (uint32_t s = 0; s < model->component_set_count; ++s)
		if (strcmp(model->component_sets[s].name, SHIP_HIDDEN_SET) == 0)
			return &model->component_sets[s];
	return NULL;
}

/* The width of the hull at `y`. *slope is how fast it changes there. */
static float ShipFit_Width(const TieShipFit* fit, float y, float* slope) {
	*slope = 0.0f;
	if (fit->entry->stern_width == 0.0f || fit->length <= 0.0f)
		return fit->size[0];
	const float along = (y - fit->bow) / fit->length;
	*slope = (fit->entry->stern_width - fit->size[0]) / fit->length;
	return fit->size[0] + (fit->entry->stern_width - fit->size[0]) * fminf(fmaxf(along, 0.0f), 1.0f);
}

/* The centre of the engine that the point of part `part` belongs to, or NULL when the part isn't an engine. An engine
 * mount has no glow of its own, so it looks for the nearest of the whole ship. */
static const AeronFlightVec3* ShipFit_Engine(const TieShipFit* fit, uint32_t part, const float pos[3]) {
	const AeronFlightModel* model = fit->model;
	if (fit->entry->engine_size == 0.0f || part >= model->component_count)
		return NULL;
	const uint32_t first_mount = fit->entry->engine_mounts[0];
	const bool mount = part >= first_mount && part - first_mount < fit->entry->engine_mounts[1];
	const uint32_t first = mount ? 0 : model->components[part].first_engine_glow;
	const uint32_t count = mount ? model->engine_glow_count : model->components[part].engine_glow_count;
	const AeronFlightVec3* nearest = NULL;
	float nearest_sq = FLT_MAX;
	for (uint32_t g = first; g < first + count; ++g) {
		const AeronFlightVec3* centre = &model->engine_glows[g].position;
		const float dx = pos[0] - centre->x, dz = pos[2] - centre->z;
		if (dx * dx + dz * dz < nearest_sq) {
			nearest_sq = dx * dx + dz * dz;
			nearest = centre;
		}
	}
	return nearest;
}

static void ShipFit_Normalize(float v[3]) {
	const float length = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	for (int axis = 0; length > 0.0f && axis < 3; ++axis)
		v[axis] /= length;
}

/* Gives a point the size of the original. The size goes into the vertices and not into the ship's matrix, because the
 * shader lights a surface correctly only when its matrix grows all axes the same. */
static void ShipFit_Size(const TieShipFit* fit, uint32_t part, float pos[3], float normal[3], float tangent[3]) {
	float slope;
	const float width = ShipFit_Width(fit, pos[1], &slope);
	const AeronFlightVec3* engine = ShipFit_Engine(fit, part, pos);
	/* How much a small step to the side, along or up grows here, and how far a step along also goes to the side. */
	const float grow[3] = { engine ? fit->entry->engine_size : width, fit->size[1],
							engine ? fit->entry->engine_size : fit->size[2] };
	const float skew = slope * pos[0];
	pos[0] = engine ? engine->x * width + (pos[0] - engine->x) * grow[0] : pos[0] * width;
	pos[1] *= grow[1];
	pos[2] = engine ? engine->z * fit->size[2] + (pos[2] - engine->z) * grow[2] : pos[2] * grow[2];
	if (!normal || !tangent)
		return;
	normal[1] = (normal[1] - skew * normal[0] / grow[0]) / grow[1];
	normal[0] /= grow[0];
	normal[2] /= grow[2];
	ShipFit_Normalize(normal);
	tangent[0] = tangent[0] * grow[0] + tangent[1] * skew;
	tangent[1] *= grow[1];
	tangent[2] *= grow[2];
	ShipFit_Normalize(tangent);
}

/* Turns a vector about the ship's length. */
static void ShipFit_Roll(float v[3], const TieShipFitMove* move) {
	const float x = v[0], z = v[2];
	v[0] = move->cosine * x + move->sine * z;
	v[2] = move->cosine * z - move->sine * x;
}

void TieShipFit_Vertex(const TieShipFit* fit, uint32_t part, float pos[3], float normal[3], float tangent[3]) {
	ShipFit_Size(fit, part, pos, normal, tangent);
	if (part >= fit->model->component_count || !fit->moves[part].moves)
		return;
	const TieShipFitMove* move = &fit->moves[part];
	pos[0] -= move->centre[0];
	pos[2] -= move->centre[1];
	ShipFit_Roll(pos, move);
	pos[0] += move->centre[0] + move->move[0];
	pos[1] += move->move[1];
	pos[2] += move->centre[1] + move->move[2];
	if (normal && tangent) {
		ShipFit_Roll(normal, move);
		ShipFit_Roll(tangent, move);
	}
}

/* Finds the rows of the ship in kTieRemasteredShipParts, which come one after the other. They name the parts by
 * number, which works because the importer keeps the parts of the TFTC-C model in order. A TFTC-C release with other
 * parts is used without the rows. */
static void ShipFit_FindParts(TieShipFit* fit, const char* file) {
	const TieRemasteredShipEntry* entry = fit->entry;
	const uint32_t expected = entry->parts + TieShipSplit_Count(entry->species);
	if (entry->parts == 0)
		return;
	if (fit->model->component_count != expected) {
		Aeron_LogWarn("tie.remastered",
					  "%s has %u parts instead of %u; its guns stay where TFTC-C has them, and nothing turns", file,
					  fit->model->component_count, expected);
		return;
	}
	for (size_t i = 0; i < TIE_REMASTERED_SHIP_PART_COUNT; ++i) {
		if (kTieRemasteredShipParts[i].species != entry->species)
			continue;
		if (!fit->parts)
			fit->parts = &kTieRemasteredShipParts[i];
		++fit->part_count;
	}
}

void TieShipFit_Init(TieShipFit* fit, const TieRemasteredShipEntry* entry, const AeronFlightModel* model,
					 const char* file) {
	memset(fit, 0, sizeof *fit);
	fit->entry = entry;
	fit->model = model;
	fit->bow = model->bounds.min.y;
	fit->length = model->bounds.max.y - model->bounds.min.y;
	for (int axis = 0; axis < 3; ++axis)
		fit->size[entry->axes[0] ? abs(entry->axes[axis]) - 1 : axis] = entry->size[axis];
	ShipFit_FindParts(fit, file);

	/* The guns, launchers and other targets go to where the original has them: that is where the shots of the guns come
	 * from, and where the pilots aim. */
	const float degree = 3.14159265358979323846f / 180.0f;
	for (uint32_t p = 0; p < fit->part_count; ++p) {
		const TieRemasteredShipPart* part = &fit->parts[p];
		if (!(part->move[0] || part->move[1] || part->move[2] || part->roll))
			continue;
		const AeronFlightBounds* box = &model->components[part->part].bounds;
		float centre[3] = { (box->min.x + box->max.x) * 0.5f, (box->min.y + box->max.y) * 0.5f,
							(box->min.z + box->max.z) * 0.5f };
		ShipFit_Size(fit, part->part, centre, NULL, NULL);
		TieShipFitMove* move = &fit->moves[part->part];
		*move = (TieShipFitMove) { .moves = true,
								   .centre = { centre[0], centre[2] },
								   .cosine = cosf(part->roll * degree),
								   .sine = sinf(part->roll * degree) };
		for (int axis = 0; axis < 3; ++axis)
			move->move[axis] = part->move[axis] / AERON_OPT_UNITS_PER_METER;
	}
}

void TieShipFit_Matrix(const TieRemasteredShipEntry* entry, float out[16]) {
	memset(out, 0, 16 * sizeof *out);
	out[15] = 1.0f;
	for (int axis = 0; axis < 3; ++axis) {
		const int from = entry->axes[0] ? abs(entry->axes[axis]) - 1 : axis;
		out[axis * 4 + from] = entry->axes[axis] < 0 ? -1.0f : 1.0f;
		out[axis * 4 + 3] = entry->offset[axis] / AERON_OPT_UNITS_PER_METER;
	}
}

TieModelVec3f TieShipFit_Point(const TieShipFit* fit, uint32_t part, AeronFlightVec3 point) {
	float matrix[16];
	float p[3] = { point.x, point.y, point.z };
	float out[3];
	TieShipFit_Matrix(fit->entry, matrix);
	TieShipFit_Vertex(fit, part, p, NULL, NULL);
	for (int axis = 0; axis < 3; ++axis) {
		const float* row = &matrix[axis * 4];
		out[axis] = (row[0] * p[0] + row[1] * p[1] + row[2] * p[2] + row[3]) * AERON_OPT_UNITS_PER_METER;
	}
	return (TieModelVec3f) { out[0], out[1], out[2] };
}

/* ---- Parts that turn ------------------------------------------------------ */

static float ShipFit_Dot(TieModelVec3f a, TieModelVec3f b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

static TieModelVec3f ShipFit_Cross(TieModelVec3f a, TieModelVec3f b) {
	return (TieModelVec3f) { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}

/* The direction of `v`, 1 long, or 0 when it has none. */
static TieModelVec3f ShipFit_Unit(TieModelVec3f v) {
	const float length = sqrtf(ShipFit_Dot(v, v));
	return length > 1e-6f ? (TieModelVec3f) { v.x / length, v.y / length, v.z / length } : (TieModelVec3f) { 0 };
}

/* The end of a step of 1 m from the hinge's pivot. */
static AeronFlightVec3 ShipFit_Step(const AeronFlightRotation* hinge, AeronFlightVec3 way) {
	return (AeronFlightVec3) { hinge->pivot.x + way.x, hinge->pivot.y + way.y, hinge->pivot.z + way.z };
}

/* Which way a direction of the hinge goes on the fitted ship, in the game's frame. */
static TieModelVec3f ShipFit_Way(const TieShipFit* fit, uint32_t part, const AeronFlightRotation* hinge,
								 AeronFlightVec3 way) {
	const TieModelVec3f from = TieShipFit_Point(fit, part, hinge->pivot);
	const TieModelVec3f to = TieShipFit_Point(fit, part, ShipFit_Step(hinge, way));
	return ShipFit_Unit((TieModelVec3f) { to.x - from.x, to.y - from.y, to.z - from.z });
}

/* Puts the hinge on the fitted ship. False when it has no axis or no direction. */
static bool ShipFit_Hinge(const TieShipFit* fit, uint32_t part, const AeronFlightRotation* hinge, TieShipTurn* out) {
	TieTurningPart* turn = &out->turn;
	turn->pivot = TieShipFit_Point(fit, part, hinge->pivot);
	turn->axis = ShipFit_Way(fit, part, hinge, hinge->rotation_axis);
	const TieModelVec3f way = ShipFit_Way(fit, part, hinge, hinge->direction_axis);
	const float along = ShipFit_Dot(way, turn->axis);
	turn->front = ShipFit_Unit((TieModelVec3f) { way.x - turn->axis.x * along, way.y - turn->axis.y * along,
												 way.z - turn->axis.z * along });
	turn->side = ShipFit_Cross(turn->axis, turn->front);
	const AeronFlightVec3 end = ShipFit_Step(hinge, hinge->rotation_axis);
	memcpy(out->pivot, &hinge->pivot, sizeof out->pivot);
	memcpy(out->axis, &end, sizeof out->axis);
	TieShipFit_Vertex(fit, part, out->pivot, NULL, NULL);
	TieShipFit_Vertex(fit, part, out->axis, NULL, NULL);
	for (int axis = 0; axis < 3; ++axis)
		out->axis[axis] -= out->pivot[axis];
	return ShipFit_Dot(turn->axis, turn->axis) > 0.0f && ShipFit_Dot(turn->front, turn->front) > 0.0f;
}

static bool ShipFit_IsGun(int32_t mesh_type) {
	return mesh_type == TIE_MESH_GUN_TURRET || mesh_type == TIE_MESH_SMALL_GUN ||
		   mesh_type == TIE_MESH_ROTARY_GUN_TURRET;
}

/* The antennas and beam systems that the original turns to and fro (anim_updateanimation). */
static bool ShipFit_Sweeps(int32_t mesh_type) {
	return mesh_type == TIE_MESH_COMMUNICATIONS || mesh_type == TIE_MESH_ROTARY_COMMUNICATIONS ||
		   mesh_type == TIE_MESH_BEAM_SYSTEM || mesh_type == TIE_MESH_ROTARY_BEAM_SYSTEM ||
		   mesh_type == TIE_MESH_COMMAND_BEAM || mesh_type == TIE_MESH_ROTARY_COMMAND_BEAM;
}

/* The S-foil that moves the part for `row`: its own, or, for one that TFTC-C only moves with the landing gear, that of
 * another part of the same wing. */
static const AeronFlightArticulation* ShipFit_Foil(const TieShipFit* fit, const TieRemasteredShipPart* row) {
	const AeronFlightModel* model = fit->model;
	const AeronFlightArticulation* found = NULL;
	for (uint32_t a = 0; a < model->articulation_count; ++a) {
		const AeronFlightArticulation* foil = &model->articulations[a];
		if (strcmp(foil->group, SHIP_FOIL_GROUP) != 0 || foil->component >= model->component_count)
			continue;
		if (foil->component == row->part)
			return foil;
		for (uint32_t p = 0; p < fit->part_count && !found; ++p)
			if (fit->parts[p].part == foil->component && fit->parts[p].original == row->original)
				found = foil;
	}
	return found;
}

static bool ShipFit_FoilTurn(const TieShipFit* fit, const TieRemasteredShipPart* row, const TieModelMeshView* original,
							 TieShipTurn* out) {
	/* How far the original turns them: anim_updateanimation. Only these two ships move theirs. */
	switch (row->species) {
		case TIE_SPECIES_X_WING: out->turn.closed = original->center.z < 0.0f ? 8 : 12; break;
		case TIE_SPECIES_B_WING: out->turn.closed = 0x40; break;
		default: return false;
	}
	const AeronFlightArticulation* foil = ShipFit_Foil(fit, row);
	if (!foil || !fit->model->components[foil->component].has_rotation)
		return false;
	out->turn.closed_angle = foil->angle * (-2.0f * 3.14159265358979323846f / 256.0f);
	return ShipFit_Hinge(fit, row->part, &fit->model->components[foil->component].rotation, out);
}

/* Whether the muzzles of a gun are on the other side of its hinge than its direction says. On three TFTC-C guns the
 * direction is that of the back. */
static bool ShipFit_FacesBack(const TieShipFit* fit, uint32_t part, const TieTurningPart* turn) {
	const AeronFlightComponent* gun = &fit->model->components[part];
	float ahead = 0.0f;
	for (uint32_t h = 0; h < gun->hardpoint_count; ++h) {
		const TieModelVec3f muzzle = TieShipFit_Point(fit, part, gun->hardpoints[h].position);
		ahead += ShipFit_Dot((TieModelVec3f) { muzzle.x - turn->pivot.x, muzzle.y - turn->pivot.y,
											   muzzle.z - turn->pivot.z },
							 turn->front);
	}
	return ahead < 0.0f;
}

static bool ShipFit_GunTurn(const TieShipFit* fit, const TieRemasteredShipPart* row, const TieModelMeshView* original,
							TieShipTurn* out) {
	const AeronFlightComponent* part = &fit->model->components[row->part];
	TieTurningPart* turn = &out->turn;
	if (part->mesh_type != TIE_MESH_ROTARY_GUN_TURRET || !part->has_rotation ||
		!ShipFit_Hinge(fit, row->part, &part->rotation, out))
		return false;
	if (ShipFit_FacesBack(fit, row->part, turn)) {
		turn->front = (TieModelVec3f) { -turn->front.x, -turn->front.y, -turn->front.z };
		turn->side = (TieModelVec3f) { -turn->side.x, -turn->side.y, -turn->side.z };
	}
	if (original->mesh_type != TIE_MESH_ROTARY_GUN_TURRET || !original->has_rotation_scale)
		return true;
	/* Without a target it looks where the original looks. When the original turns about another axis, only the angle is
	 * the same. */
	const TieModelRotationScale* hinge = &original->rotation_scale;
	const bool same_axis = fabsf(ShipFit_Dot(ShipFit_Unit(hinge->rotation_axis), turn->axis)) > 0.5f;
	turn->original_front = same_axis ? ShipFit_Unit(hinge->direction_axis) : turn->front;
	turn->original_side = same_axis ? ShipFit_Unit(hinge->up_axis) : turn->side;
	return true;
}

static bool ShipFit_SweepTurn(const TieShipFit* fit, const TieRemasteredShipPart* row, const TieModelMeshView* original,
							  TieShipTurn* out) {
	const AeronFlightComponent* part = &fit->model->components[row->part];
	if (!original->has_rotation_scale || !part->has_rotation || !ShipFit_Hinge(fit, row->part, &part->rotation, out))
		return false;
	out->turn.original_front = out->turn.front;
	out->turn.original_side = out->turn.side;
	return true;
}

uint32_t TieShipFit_Turns(const TieShipFit* fit, const TieFlightModelView* original,
						  TieShipTurn out[TIE_SHIP_MAX_TURNS]) {
	uint32_t count = 0;
	for (uint32_t p = 0; p < fit->part_count && count < TIE_SHIP_MAX_TURNS; ++p) {
		const TieRemasteredShipPart* row = &fit->parts[p];
		if (row->original >= original->mesh_count)
			continue;
		const TieModelMeshView* mesh = &original->meshes[row->original];
		TieShipTurn* turn = &out[count];
		*turn = (TieShipTurn) { .turn = { .part = row->part, .original = row->original } };
		if (mesh->mesh_type == TIE_MESH_ROTARY_WING ? ShipFit_FoilTurn(fit, row, mesh, turn)
			: ShipFit_IsGun(mesh->mesh_type)		? ShipFit_GunTurn(fit, row, mesh, turn)
			: ShipFit_Sweeps(mesh->mesh_type) && ShipFit_SweepTurn(fit, row, mesh, turn))
			++count;
	}
	return count;
}
