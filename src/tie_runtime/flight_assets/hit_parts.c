#include "tie_runtime/flight_assets/hit_parts.h"

#include "aeron/log.h"
#include "tie/modelmesh.h"
#include "tie_runtime/species_id.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct TieHitPart {
	uint8_t species;
	uint8_t part; /* of the original model */
	uint8_t type; /* its mesh type, to know the model */
	int16_t centre[3]; /* the box of the part as Remastered mode draws it, in model units */
	int16_t size[3];
} TieHitPart;

/* Measured on the TFTC-C models, with the size and place of remastered_ship_table.h and remastered_ship_parts.h.
 * Measure again after changing the rows of these ships there. */
static const TieHitPart kTieHitParts[] = {
	{ TIE_SPECIES_DREADNAUGHT, 4, TIE_MESH_LAUNCHER, { 0, 1796, 2158 }, { 508, 442, 477 } },
	{ TIE_SPECIES_DREADNAUGHT, 5, TIE_MESH_ROTARY_COMMUNICATIONS, { 0, -3240, 2652 }, { 962, 599, 687 } },
	{ TIE_SPECIES_DREADNAUGHT, 16, TIE_MESH_ROTARY_GUN_TURRET, { 6, -8662, 2504 }, { 917, 859, 391 } },
	{ TIE_SPECIES_CALAMARI_CRUISER, 28, TIE_MESH_SMALL_GUN, { 418, 17378, -4659 }, { 692, 1012, 428 } },
	{ TIE_SPECIES_CALAMARI_CRUISER, 32, TIE_MESH_SMALL_GUN, { -3775, 2777, 166 }, { 481, 997, 638 } },
	{ TIE_SPECIES_VICTORY_STAR_DESTROYER, 14, TIE_MESH_SHIELD_GENERATOR, { 1804, 9510, 4900 }, { 617, 772, 921 } },
	{ TIE_SPECIES_VICTORY_STAR_DESTROYER, 15, TIE_MESH_SHIELD_GENERATOR, { -1804, 9510, 4900 }, { 617, 772, 921 } },
	{ TIE_SPECIES_IMPERIAL_STAR_DESTROYER, 6, TIE_MESH_SHIELD_GENERATOR, { 4280, 15194, 11368 }, { 1545, 1542, 1550 } },
	{ TIE_SPECIES_IMPERIAL_STAR_DESTROYER, 7, TIE_MESH_SHIELD_GENERATOR, { -4280, 15194, 11368 }, { 1545, 1542, 1550 } },
	{ TIE_SPECIES_PLATFORM_1, 13, TIE_MESH_ROTARY_GUN_TURRET, { -9853, -14937, 4398 }, { 542, 1186, 838 } },
	{ TIE_SPECIES_PLATFORM_1, 14, TIE_MESH_ROTARY_GUN_TURRET, { 12460, 9609, 5966 }, { 662, 1149, 760 } },
	{ TIE_SPECIES_PLATFORM_1, 17, TIE_MESH_ROTARY_GUN_TURRET, { -19040, 4833, 3089 }, { 628, 1148, 794 } },
};

#define TIE_HIT_PART_COUNT (sizeof kTieHitParts / sizeof kTieHitParts[0])

bool TieHitParts_Has(uint16_t species) {
	for (size_t i = 0; i < TIE_HIT_PART_COUNT; ++i)
		if (kTieHitParts[i].species == species)
			return true;
	return false;
}

void TieHitParts_Free(TieHitParts* parts) {
	free(parts->meshes);
	free(parts->positions);
	free(parts->faces);
	free(parts->vertex_sets);
	memset(parts, 0, sizeof *parts);
}

/* Takes a point of the original part to the new box. */
typedef struct TieHitMove {
	float from[3];
	float to[3];
	float scale[3];
} TieHitMove;

static TieHitMove TieHitParts_Move(const TieHitPart* row, const TieModelBounds* box) {
	const float low[3] = { box->min.x, box->min.y, box->min.z };
	const float high[3] = { box->max.x, box->max.y, box->max.z };
	TieHitMove move;
	for (int i = 0; i < 3; ++i) {
		move.from[i] = (low[i] + high[i]) * 0.5f;
		move.to[i] = row->centre[i];
		move.scale[i] = high[i] > low[i] ? row->size[i] / (high[i] - low[i]) : 1.0f;
	}
	return move;
}

static TieModelVec3f TieHitParts_Point(const TieHitMove* move, TieModelVec3f p) {
	return (TieModelVec3f) {
		(p.x - move->from[0]) * move->scale[0] + move->to[0],
		(p.y - move->from[1]) * move->scale[1] + move->to[1],
		(p.z - move->from[2]) * move->scale[2] + move->to[2],
	};
}

static TieModelBounds TieHitParts_Bounds(const TieHitMove* move, TieModelBounds box) {
	return (TieModelBounds) { TieHitParts_Point(move, box.min), TieHitParts_Point(move, box.max) };
}

/* A box that isn't a cube turns the normals too. */
static TieModelVec3f TieHitParts_Normal(const TieHitMove* move, TieModelVec3f n) {
	const float x = n.x / move->scale[0];
	const float y = n.y / move->scale[1];
	const float z = n.z / move->scale[2];
	const float length = sqrtf(x * x + y * y + z * z);
	return length > 0.0f ? (TieModelVec3f) { x / length, y / length, z / length } : n;
}

bool TieHitParts_Build(const TieFlightModelView* original, TieHitParts* out) {
	memset(out, 0, sizeof *out);
	size_t position_count = 0;
	size_t row_count = 0;
	for (size_t i = 0; i < TIE_HIT_PART_COUNT; ++i) {
		const TieHitPart* row = &kTieHitParts[i];
		if (row->species != original->model_type)
			continue;
		if (row->part >= original->mesh_count || row->part >= original->collision_vertex_set_count ||
			original->meshes[row->part].mesh_type != row->type || !original->meshes[row->part].vertex_count) {
			Aeron_LogWarn("tie.assets", "species %u isn't the known model; shots count where the original has its parts",
						  (unsigned)original->model_type);
			return false;
		}
		position_count += original->meshes[row->part].vertex_count;
		row_count++;
	}
	if (!row_count)
		return false;

	out->meshes = malloc(original->mesh_count * sizeof *out->meshes);
	out->positions = malloc(position_count * sizeof *out->positions);
	out->faces = malloc((original->collision_face_count + 1u) * sizeof *out->faces);
	out->vertex_sets = malloc(original->collision_vertex_set_count * sizeof *out->vertex_sets);
	if (!out->meshes || !out->positions || !out->faces || !out->vertex_sets) {
		TieHitParts_Free(out);
		return false;
	}
	memcpy(out->meshes, original->meshes, original->mesh_count * sizeof *out->meshes);
	if (original->collision_face_count)
		memcpy(out->faces, original->collision_faces, original->collision_face_count * sizeof *out->faces);
	memcpy(out->vertex_sets, original->collision_vertex_sets,
		   original->collision_vertex_set_count * sizeof *out->vertex_sets);

	TieModelVec3f* positions = out->positions;
	for (size_t i = 0; i < TIE_HIT_PART_COUNT; ++i) {
		const TieHitPart* row = &kTieHitParts[i];
		if (row->species != original->model_type)
			continue;
		TieModelMeshView* mesh = &out->meshes[row->part];
		TieModelCollisionVertexSet* set = &out->vertex_sets[row->part];
		const TieHitMove move = TieHitParts_Move(row, &set->bounds);
		for (uint32_t vertex = 0; vertex < mesh->vertex_count; ++vertex)
			positions[vertex] = TieHitParts_Point(&move, mesh->vertices[vertex]);
		mesh->vertices = positions;
		positions += mesh->vertex_count;
		mesh->bounds = TieHitParts_Bounds(&move, mesh->bounds);
		mesh->center = TieHitParts_Point(&move, mesh->center);
		mesh->span.x *= move.scale[0];
		mesh->span.y *= move.scale[1];
		mesh->span.z *= move.scale[2];
		/* A turret still turns on its own foot. */
		mesh->rotation_scale.pivot = TieHitParts_Point(&move, mesh->rotation_scale.pivot);
		set->bounds = TieHitParts_Bounds(&move, set->bounds);
		set->vertices = mesh->vertices;
		for (uint32_t n = 0; n < original->collision_node_count; ++n) {
			const TieModelCollisionNode* node = &original->collision_nodes[n];
			if (node->kind != 1 || node->vertex_set != row->part)
				continue;
			for (uint32_t face = node->first_face; face < node->first_face + node->face_count; ++face)
				out->faces[face].normal = TieHitParts_Normal(&move, out->faces[face].normal);
		}
	}
	out->view = *original;
	out->view.meshes = out->meshes;
	out->view.collision_vertex_sets = out->vertex_sets;
	out->view.collision_faces = out->faces;
	return true;
}
