#include "tie_remaster/flight/remastered_split.h"

#include "aeron/asset/opt_model.h"
#include "tie_remaster/flight/remastered_ship_parts.h"

#include <float.h>
#include <stdlib.h>
#include <string.h>

typedef struct SplitCorner {
	float pos[3];
	uint32_t vertex;
} SplitCorner;

uint32_t TieShipSplit_Count(uint16_t species) {
	uint32_t count = 0;
	for (size_t i = 0; i < TIE_REMASTERED_SHIP_SPLIT_COUNT; ++i)
		count += kTieRemasteredShipSplits[i].species == species;
	return count;
}

/* Each vertex names another of its piece, up to one that names itself: that one stands for the piece. */
static uint32_t ShipSplit_Piece(uint32_t* pieces, uint32_t vertex) {
	while (pieces[vertex] != vertex) {
		pieces[vertex] = pieces[pieces[vertex]];
		vertex = pieces[vertex];
	}
	return vertex;
}

static void ShipSplit_Join(uint32_t* pieces, uint32_t a, uint32_t b) {
	pieces[ShipSplit_Piece(pieces, a)] = ShipSplit_Piece(pieces, b);
}

static void ShipSplit_JoinTriangles(uint32_t* pieces, const uint32_t* indices, uint32_t index_count) {
	for (uint32_t i = 0; i + 2 < index_count; i += 3) {
		ShipSplit_Join(pieces, indices[i], indices[i + 1]);
		ShipSplit_Join(pieces, indices[i], indices[i + 2]);
	}
}

static int ShipSplit_ComparePositions(const void* a, const void* b) {
	const SplitCorner* left = a;
	const SplitCorner* right = b;
	for (int axis = 0; axis < 3; ++axis)
		if (left->pos[axis] != right->pos[axis])
			return left->pos[axis] < right->pos[axis] ? -1 : 1;
	return 0;
}

/* Finds what is joined to what: the corners of a triangle, and the corners of one part that are in the same place. */
static void ShipSplit_FindPieces(const AeronGltfModel* render, uint32_t vertex_count, uint32_t* pieces,
								 SplitCorner* corners) {
	for (uint32_t v = 0; v < vertex_count; ++v) {
		pieces[v] = v;
		memcpy(corners[v].pos, render->vertices[v].pos, sizeof corners[v].pos);
		corners[v].vertex = v;
	}
	ShipSplit_JoinTriangles(pieces, render->indices, render->index_count);
	ShipSplit_JoinTriangles(pieces, render->lod_indices, render->lod_index_count);
	qsort(corners, vertex_count, sizeof *corners, ShipSplit_ComparePositions);
	for (uint32_t first = 0, c = 1; c < vertex_count; ++c) {
		if (ShipSplit_ComparePositions(&corners[first], &corners[c]) != 0)
			first = c;
		/* Several parts can meet in one place, so look at all the corners there. */
		for (uint32_t other = first; other < c; ++other)
			if (render->vertices[corners[other].vertex].component == render->vertices[corners[c].vertex].component) {
				ShipSplit_Join(pieces, corners[other].vertex, corners[c].vertex);
				break;
			}
	}
}

static bool ShipSplit_InBox(const TieRemasteredShipSplit* split, const float pos[3]) {
	for (int axis = 0; axis < 3; ++axis) {
		const float at = pos[axis] * AERON_OPT_UNITS_PER_METER;
		if (at < split->min[axis] || at > split->max[axis])
			return false;
	}
	return true;
}

/* The glows of `from` whose nearest vertex went to `part` go there too: they are in the middle of its nozzle. */
static void ShipSplit_MoveGlows(AeronFlightModel* model, uint32_t vertex_count, uint32_t from, uint32_t part) {
	for (uint32_t g = 0; g < model->engine_glow_count; ++g) {
		AeronFlightEngineGlow* glow = &model->engine_glows[g];
		if (glow->component_index != from)
			continue;
		float nearest_sq = FLT_MAX;
		for (uint32_t v = 0; v < vertex_count; ++v) {
			const AeronGltfVertex* vertex = &model->render.vertices[v];
			const uint32_t owner = (uint32_t)vertex->component;
			if (owner != from && owner != part)
				continue;
			const float dx = vertex->pos[0] - glow->position.x, dy = vertex->pos[1] - glow->position.y,
						dz = vertex->pos[2] - glow->position.z;
			const float distance_sq = dx * dx + dy * dy + dz * dz;
			if (distance_sq < nearest_sq) {
				nearest_sq = distance_sq;
				glow->component_index = owner;
			}
		}
	}
}

bool TieShipSplit_Apply(uint16_t species, uint32_t parts, AeronFlightModel* model) {
	const uint32_t added = TieShipSplit_Count(species);
	if (added == 0)
		return true;
	if (model->component_count != parts)
		return false;
	/* The rows of the controls come after those of the parts, so new parts would take their place. */
	if (model->control_count != 0 || model->component_count + added > AERON_MAX_MESH_COMPONENTS)
		return false;
	AeronGltfModel* render = &model->render;
	const uint32_t vertex_count = render->vertex_count + render->lod_vertex_count;
	uint32_t* pieces = malloc((vertex_count + 1u) * sizeof *pieces);
	SplitCorner* corners = malloc((vertex_count + 1u) * sizeof *corners);
	bool* moves = malloc((vertex_count + 1u) * sizeof *moves);
	AeronFlightComponent* components = NULL;
	if (pieces && corners && moves)
		components = realloc(model->components, (model->component_count + added) * sizeof *components);
	if (components) {
		model->components = components;
		ShipSplit_FindPieces(render, vertex_count, pieces, corners);
		for (size_t i = 0; i < TIE_REMASTERED_SHIP_SPLIT_COUNT; ++i) {
			const TieRemasteredShipSplit* split = &kTieRemasteredShipSplits[i];
			if (split->species != species)
				continue;
			memset(moves, 0, vertex_count * sizeof *moves);
			for (uint32_t v = 0; v < vertex_count; ++v)
				if ((uint32_t)render->vertices[v].component == split->part &&
					ShipSplit_InBox(split, render->vertices[v].pos))
					moves[ShipSplit_Piece(pieces, v)] = true;
			const uint32_t part = model->component_count++;
			for (uint32_t v = 0; v < vertex_count; ++v)
				if ((uint32_t)render->vertices[v].component == split->part && moves[ShipSplit_Piece(pieces, v)])
					render->vertices[v].component = (float)part;
			ShipSplit_MoveGlows(model, vertex_count, split->part, part);
			/* Only the drawing uses the new parts, and that needs no more than their type. The bounds come with the
			 * fit. */
			components[part] = (AeronFlightComponent) { .mesh_type = components[split->part].mesh_type };
		}
	}
	free(pieces);
	free(corners);
	free(moves);
	return components != NULL;
}
