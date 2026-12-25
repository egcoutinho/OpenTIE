#include "tie_remaster/flight/remastered_ships.h"

#include "aeron/asset/flight_model.h"
#include "aeron/asset/opt_model.h"
#include "aeron/log.h"
#include "aeron/render.h"
#include "aeron/scene/present.h"
#include "aeron/vfs.h"
#include "tie_remaster/flight/mesh_common.h"
#include "tie_remaster/flight/remastered_mode.h"
#include "tie_remaster/flight/remastered_ship_parts.h"
#include "tie_remaster/flight/remastered_ship_table.h"
#include "tie_remaster/flight/remastered_sky.h"
#include "tie_runtime/flight_assets/hit_parts.h"
#include "tie_runtime/snapshot/snapshot.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SHIP_MAX_BYTES ((size_t)512 * 1024 * 1024)
#define SHIP_EMISSION_EV100 15.0f /* OpenXWA exposure.ev100, as in cockpit3d.c */
#define SHIP_HIDDEN_SET "hidden_by_profile.default"
#define SHIP_MAX_COLOURS 4u
/* The mesh types of remastered_ship_parts.h, as bits: gun turret (4), small gun (5), shield generator (8), launcher
 * (10), communication system (11), and the rotary turret, launcher and communication system (21 to 23). */
#define SHIP_PART_TYPES (1u << 4 | 1u << 5 | 1u << 8 | 1u << 10 | 1u << 11 | 1u << 21 | 1u << 22 | 1u << 23)

static struct {
	bool tried[TIE_REMASTERED_SHIP_COUNT];
	TieRemasteredShip ships[TIE_REMASTERED_SHIP_COUNT]; /* mesh is NULL when not loaded */
} g_ships;

static int TieRemasteredShips_Find(uint16_t species) {
	for (size_t i = 0; i < TIE_REMASTERED_SHIP_COUNT; ++i)
		if (kTieRemasteredShips[i].species == species)
			return (int)i;
	return -1;
}

const TieRemasteredShip* TieRemasteredShips_Get(uint16_t species) {
	const int index = TieRemasteredMode_Active() ? TieRemasteredShips_Find(species) : -1;
	return index >= 0 && g_ships.ships[index].mesh ? &g_ships.ships[index] : NULL;
}

bool TieRemasteredShips_HasHitParts(void) {
	AeronVfs* vfs = TieRemasteredSky_Vfs();
	if (!vfs)
		return false;
	for (size_t i = 0; i < TIE_REMASTERED_SHIP_COUNT; ++i) {
		char file[128];
		snprintf(file, sizeof file, "ships/%s.glb", kTieRemasteredShips[i].model);
		if (TieHitParts_Has(kTieRemasteredShips[i].species) && !AeronVfs_Exists(vfs, AERON_VFS_ROOT_ASSET, file))
			return false;
	}
	return true;
}

void TieRemasteredShips_Release(void) {
	for (size_t i = 0; i < TIE_REMASTERED_SHIP_COUNT; ++i) {
		if (g_ships.ships[i].mesh)
			AeronScene_MeshDestroy(g_ships.ships[i].mesh);
		free(g_ships.ships[i].table);
	}
	memset(&g_ships, 0, sizeof g_ships);
}

/* ---- Fit ------------------------------------------------------------------ */

typedef struct ShipFit {
	const TieRemasteredShipEntry* entry;
	const AeronFlightModel* model;
	float size[3];     /* along the model's own axes */
	float bow, length; /* where the hull starts, and how long it is, in metres */
} ShipFit;

/* The width of the hull at `y`. *slope is how fast it changes there. */
static float ShipFit_Width(const ShipFit* fit, float y, float* slope) {
	*slope = 0.0f;
	if (fit->entry->stern_width == 0.0f || fit->length <= 0.0f)
		return fit->size[0];
	const float along = (y - fit->bow) / fit->length;
	*slope = (fit->entry->stern_width - fit->size[0]) / fit->length;
	return fit->size[0] + (fit->entry->stern_width - fit->size[0]) * fminf(fmaxf(along, 0.0f), 1.0f);
}

/* The centre of the engine that the point of part `part` belongs to, or NULL when the part isn't an engine. An engine
 * mount has no glow of its own, so it looks for the nearest of the whole ship. */
static const AeronFlightVec3* ShipFit_Engine(const ShipFit* fit, uint32_t part, const float pos[3]) {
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

/* Moves one vertex to the fitted hull, and turns its normal and tangent with the surface. */
static void ShipFit_Vertex(const ShipFit* fit, AeronGltfVertex* v) {
	float slope;
	const float width = ShipFit_Width(fit, v->pos[1], &slope);
	const AeronFlightVec3* engine = ShipFit_Engine(fit, (uint32_t)v->component, v->pos);
	/* How much a small step to the side, along or up grows here, and how far a step along also goes to the side. */
	const float grow[3] = { engine ? fit->entry->engine_size : width, fit->size[1],
							engine ? fit->entry->engine_size : fit->size[2] };
	const float skew = slope * v->pos[0];
	v->pos[0] = engine ? engine->x * width + (v->pos[0] - engine->x) * grow[0] : v->pos[0] * width;
	v->pos[1] *= grow[1];
	v->pos[2] = engine ? engine->z * fit->size[2] + (v->pos[2] - engine->z) * grow[2] : v->pos[2] * grow[2];
	v->normal[1] = (v->normal[1] - skew * v->normal[0] / grow[0]) / grow[1];
	v->normal[0] /= grow[0];
	v->normal[2] /= grow[2];
	ShipFit_Normalize(v->normal);
	v->tangent[0] = v->tangent[0] * grow[0] + v->tangent[1] * skew;
	v->tangent[1] *= grow[1];
	v->tangent[2] *= grow[2];
	ShipFit_Normalize(v->tangent);
}

static const AeronFlightBounds kEmptyBox = { { FLT_MAX, FLT_MAX, FLT_MAX }, { -FLT_MAX, -FLT_MAX, -FLT_MAX } };

/* Turns a direction about the ship's length. */
static void ShipFit_Roll(float v[3], float c, float s) {
	const float x = v[0], z = v[2];
	v[0] = c * x + s * z;
	v[2] = c * z - s * x;
}

static void ShipFit_GrowBox(AeronFlightBounds* box, const float pos[3]) {
	box->min = (AeronFlightVec3) { fminf(box->min.x, pos[0]), fminf(box->min.y, pos[1]), fminf(box->min.z, pos[2]) };
	box->max = (AeronFlightVec3) { fmaxf(box->max.x, pos[0]), fmaxf(box->max.y, pos[1]), fmaxf(box->max.z, pos[2]) };
}

/* Moves the guns, launchers and other targets to where the original has them: that is where they are hit, and where the
 * shots of the guns come from. The importer keeps the parts of the TFTC-C model in order, so they are named by number.
 */
static void ShipFit_MoveParts(const TieRemasteredShip* ship, AeronFlightModel* model, uint32_t vertex_count) {
	const float degree = 3.14159265358979323846f / 180.0f;
	for (uint32_t p = 0; p < ship->part_count; ++p) {
		const TieRemasteredShipPart* part = &ship->parts[p];
		if (part->part >= model->component_count || !(part->move[0] || part->move[1] || part->move[2] || part->roll))
			continue;
		AeronFlightBounds* box = &model->components[part->part].bounds;
		const float centre[3] = { (box->min.x + box->max.x) * 0.5f, 0.0f, (box->min.z + box->max.z) * 0.5f };
		const float c = cosf(part->roll * degree), s = sinf(part->roll * degree);
		*box = kEmptyBox;
		for (uint32_t i = 0; i < vertex_count; ++i) {
			AeronGltfVertex* v = &model->render.vertices[i];
			if ((uint32_t)v->component != part->part)
				continue;
			const float x = v->pos[0] - centre[0], z = v->pos[2] - centre[2];
			v->pos[0] = centre[0] + c * x + s * z + part->move[0] / AERON_OPT_UNITS_PER_METER;
			v->pos[1] += part->move[1] / AERON_OPT_UNITS_PER_METER;
			v->pos[2] = centre[2] - s * x + c * z + part->move[2] / AERON_OPT_UNITS_PER_METER;
			ShipFit_Roll(v->normal, c, s);
			ShipFit_Roll(v->tangent, c, s);
			ShipFit_GrowBox(box, v->pos);
		}
	}
}

/* Gives the model the size of the original. It changes the vertices and not the ship's matrix, because the shader
 * lights a surface correctly only when its matrix grows all axes the same. Hardpoints, engine glows and rotation axes
 * keep their old places: nothing reads them. */
static void TieRemasteredShips_Fit(AeronFlightModel* model, const TieRemasteredShipEntry* entry,
								   const TieRemasteredShip* ship) {
	ShipFit fit = { .entry = entry,
					.model = model,
					.bow = model->bounds.min.y,
					.length = model->bounds.max.y - model->bounds.min.y };
	for (int axis = 0; axis < 3; ++axis)
		fit.size[entry->axes[0] ? abs(entry->axes[axis]) - 1 : axis] = entry->size[axis];

	for (uint32_t c = 0; c < model->component_count; ++c)
		model->components[c].bounds = kEmptyBox;
	/* The vertices that only the levels of detail use come after the others. */
	const uint32_t count = model->render.vertex_count + model->render.lod_vertex_count;
	for (uint32_t i = 0; i < count; ++i) {
		AeronGltfVertex* v = &model->render.vertices[i];
		ShipFit_Vertex(&fit, v);
		if ((uint32_t)v->component < model->component_count)
			ShipFit_GrowBox(&model->components[(uint32_t)v->component].bounds, v->pos);
	}
	ShipFit_MoveParts(ship, model, count);
	model->bounds = kEmptyBox;
	for (uint32_t i = 0; i < count; ++i)
		ShipFit_GrowBox(&model->bounds, model->render.vertices[i].pos);
	for (uint32_t c = 0; c < model->component_count; ++c)
		if (model->components[c].bounds.min.x > model->components[c].bounds.max.x)
			model->components[c].bounds = (AeronFlightBounds) { 0 }; /* a part with nothing to draw */
	float widest = fmaxf(entry->stern_width, entry->engine_size);
	for (int axis = 0; axis < 3; ++axis)
		widest = fmaxf(widest, fit.size[axis]);
	for (uint32_t l = 0; l < model->render.lod_count; ++l)
		model->render.lods[l].error *= widest;
}

/* Sets the matrix, which turns the model and moves it to its place, and the radius that then holds its box. */
static void TieRemasteredShips_Place(TieRemasteredShip* ship, const TieRemasteredShipEntry* entry) {
	float radius_sq = 0.0f;
	memset(ship->local, 0, sizeof ship->local);
	ship->local[15] = 1.0f;
	for (int axis = 0; axis < 3; ++axis) {
		const int from = entry->axes[0] ? abs(entry->axes[axis]) - 1 : axis;
		const float sign = entry->axes[axis] < 0 ? -1.0f : 1.0f;
		const float offset = entry->offset[axis] / AERON_OPT_UNITS_PER_METER;
		ship->local[axis * 4 + from] = sign;
		ship->local[axis * 4 + 3] = offset;
		const float low = fabsf(ship->mesh->bound_min[from] * sign + offset);
		const float high = fabsf(ship->mesh->bound_max[from] * sign + offset);
		const float far_side = fmaxf(low, high);
		radius_sq += far_side * far_side;
	}
	ship->bound_radius = sqrtf(radius_sq);
}

/* ---- Loading -------------------------------------------------------------- */

/* The mesh table that hides the parts of TFTC-C's default profile (spare cockpits, other droids, other wings).
 * Returns false only when out of memory. */
static bool TieRemasteredShips_HideParts(TieRemasteredShip* ship, const AeronFlightModel* model) {
	for (uint32_t s = 0; s < model->component_set_count; ++s) {
		const AeronFlightComponentSet* set = &model->component_sets[s];
		if (strcmp(set->name, SHIP_HIDDEN_SET) != 0)
			continue;
		ship->table = malloc(sizeof *ship->table);
		if (!ship->table)
			return false;
		/* An object without component states gives the table with everything shown. */
		const TieFlightObjectState whole = { .genus = TIE_GENUS_UTILITY };
		TieFlightMesh_BuildmeshTable(ship->mesh, &whole, NULL, ship->table);
		for (uint32_t c = 0; c < ship->mesh->component_count; ++c)
			if (set->members[c >> 5] >> (c & 31u) & 1u)
				ship->table->visibility_packed[c >> 2][c & 3] = 0.0f;
		break;
	}
	return true;
}

/* Finds the rows of `species` in kTieRemasteredShipParts, which come one after the other. They name the parts by
 * number, so a TFTC-C release that numbers them another way is drawn without them. */
static void TieRemasteredShips_FindParts(TieRemasteredShip* ship, uint16_t species, const AeronFlightModel* model,
										 const char* file) {
	ship->parts = NULL;
	ship->part_count = 0;
	for (size_t i = 0; i < TIE_REMASTERED_SHIP_PART_COUNT; ++i) {
		const TieRemasteredShipPart* part = &kTieRemasteredShipParts[i];
		if (part->species != species)
			continue;
		if (part->part >= model->component_count ||
			!(SHIP_PART_TYPES >> model->components[part->part].mesh_type & 1u)) {
			Aeron_LogWarn("tie.remastered", "%s has other parts than expected; its guns stay where TFTC-C has them",
						  file);
			ship->parts = NULL;
			ship->part_count = 0;
			return;
		}
		if (!ship->parts)
			ship->parts = part;
		++ship->part_count;
	}
}

void TieRemasteredShips_Prepare(uint16_t species) {
	const int index = TieRemasteredMode_Active() ? TieRemasteredShips_Find(species) : -1;
	if (index < 0 || g_ships.tried[index])
		return;
	g_ships.tried[index] = true;

	const TieRemasteredShipEntry* entry = &kTieRemasteredShips[index];
	TieRemasteredShip* ship = &g_ships.ships[index];
	char file[96]; /* relative to the TFRemastered folder */
	snprintf(file, sizeof file, "ships/%s.glb", entry->model);
	AeronVfs* vfs = TieRemasteredSky_Vfs();
	uint8_t* bytes = NULL;
	size_t size = 0;
	if (!vfs || !AeronVfs_ReadAll(vfs, AERON_VFS_ROOT_ASSET, file, SHIP_MAX_BYTES, &bytes, &size)) {
		Aeron_LogWarn("tie.remastered", "cannot read %s from the Remastered folder; using the original ship",
					  file);
		return;
	}
	AeronFlightModel model = { 0 };
	const bool built = Aeron_FlightModelBuildMemory(bytes, size, file, &model);
	free(bytes);
	if (!built) {
		Aeron_LogWarn("tie.remastered", "%s is not a valid flight model; using the original ship", file);
		return;
	}
	TieRemasteredShips_FindParts(ship, species, &model, file);
	ship->dock_lift = entry->dock_lift;
	TieRemasteredShips_Fit(&model, entry, ship);

	/* The importer bakes emission in W/m^2/sr, which OpenXWA shows at EV100 15; this renderer presents at
	 * exposure 1.0 (cockpit3d.c does the same). */
	const float exposure = AeronScenePresent_ExposureFromEv100(SHIP_EMISSION_EV100);
	for (uint32_t m = 0; m < model.render.material_count; ++m)
		model.render.materials[m].emissive_strength *= exposure;
	for (uint32_t f = 0; f < model.render.flipbook_count; ++f)
		model.render.flipbooks[f].emissive_strength *= exposure;

	/* Only the colours of the original are uploaded: some ships have more skins than a TIE mission can show. */
	uint32_t colours[SHIP_MAX_COLOURS];
	AeronSceneMeshVariants variants = { .variants = colours, .count = model.render.markings_count };
	if (variants.count > entry->colours)
		variants.count = entry->colours;
	for (uint32_t c = 0; c < variants.count; ++c)
		colours[c] = Aeron_GltfMarkingsVariant(&model.render, c);

	/* No effect atlas: the 3D cockpit owns the only one, and drops it when the mode is switched. */
	const AeronSceneMeshCreateInfo create = {
		.model = &model,
		.debug_name = file,
		.variants = variants.count ? &variants : NULL,
	};
	/* Each ship is uploaded on its own. When the GPU has no room for one, only that ship stays original, and not the
	 * whole mission fails to load. It also frees the upload memory of a ship while the next ones load. */
	AeronCommandBuffer* cmd = Aeron_AcquireCommandBuffer();
	AeronSceneMeshCreateStatus status = AERON_SCENE_MESH_CREATE_RESOURCE_FAILURE;
	if (cmd)
		ship->mesh = AeronScene_MeshCreateEx(cmd, &create, &status);
	if (!ship->mesh) {
		Aeron_CancelCommandBuffer(cmd);
	} else if (!Aeron_SubmitCommandBuffer(cmd)) {
		AeronScene_MeshDestroy(ship->mesh);
		ship->mesh = NULL;
		status = AERON_SCENE_MESH_CREATE_RESOURCE_FAILURE;
	}
	if (!ship->mesh) {
		Aeron_LogWarn("tie.remastered", "scene mesh creation failed for %s (%s); using the original ship",
					  file,
					  status == AERON_SCENE_MESH_CREATE_RESOURCE_FAILURE ? "GPU resource failure"
																		 : "invalid converted model");
	} else if (!TieRemasteredShips_HideParts(ship, &model)) {
		Aeron_LogWarn("tie.remastered", "out of memory for %s; using the original ship", file);
		AeronScene_MeshDestroy(ship->mesh);
		ship->mesh = NULL;
	} else {
		TieRemasteredShips_Place(ship, entry);
		Aeron_LogInfo("tie.remastered", "loaded %s: %u vertices, %u materials, %u colours, %u levels of detail",
					  file, ship->mesh->vertex_count, ship->mesh->material_count, ship->mesh->variant_count,
					  ship->mesh->lod_count);
	}
	Aeron_FlightModelFree(&model);
}
