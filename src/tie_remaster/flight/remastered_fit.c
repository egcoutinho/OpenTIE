#include "tie_remaster/flight/remastered_fit.h"

#include "aeron/asset/opt_model.h"
#include "aeron/log.h"
#include "tie_remaster/flight/remastered_ship_parts.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SHIP_HIDDEN_SET "hidden_by_profile.default"
/* The mesh types of remastered_ship_parts.h, as bits: gun turret (4), small gun (5), shield generator (8), launcher
 * (10), communication system (11), and the rotary turret, launcher and communication system (21 to 23). */
#define SHIP_PART_TYPES (1u << 4 | 1u << 5 | 1u << 8 | 1u << 10 | 1u << 11 | 1u << 21 | 1u << 22 | 1u << 23)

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
 * number, which works because the importer keeps the parts of the TFTC-C model in order. A TFTC-C release that numbers
 * them another way is used without the rows. */
static void ShipFit_FindParts(TieShipFit* fit, const char* file) {
	const AeronFlightModel* model = fit->model;
	for (size_t i = 0; i < TIE_REMASTERED_SHIP_PART_COUNT; ++i) {
		const TieRemasteredShipPart* part = &kTieRemasteredShipParts[i];
		if (part->species != fit->entry->species)
			continue;
		if (part->part >= model->component_count ||
			!(SHIP_PART_TYPES >> model->components[part->part].mesh_type & 1u)) {
			Aeron_LogWarn("tie.remastered", "%s has other parts than expected; its guns stay where TFTC-C has them",
						  file);
			fit->parts = NULL;
			fit->part_count = 0;
			return;
		}
		if (!fit->parts)
			fit->parts = part;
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
