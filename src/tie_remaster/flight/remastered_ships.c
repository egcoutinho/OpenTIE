#include "tie_remaster/flight/remastered_ships.h"

#include "aeron/asset/flight_model.h"
#include "aeron/asset/opt_model.h"
#include "aeron/log.h"
#include "aeron/render.h"
#include "aeron/scene/present.h"
#include "aeron/vfs.h"
#include "tie_remaster/flight/mesh_common.h"
#include "tie_remaster/flight/remastered_effects.h"
#include "tie_remaster/flight/remastered_fit.h"
#include "tie_remaster/flight/remastered_mode.h"
#include "tie_remaster/flight/remastered_ship_table.h"
#include "tie_remaster/flight/remastered_sky.h"
#include "tie_remaster/flight/remastered_split.h"
#include "tie_runtime/flight_assets/service.h"
#include "tie_runtime/snapshot/snapshot.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SHIP_MAX_BYTES ((size_t)512 * 1024 * 1024)
#define SHIP_EMISSION_EV100 15.0f /* OpenXWA exposure.ev100, as in cockpit3d.c */
#define SHIP_MAX_COLOURS 4u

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

void TieRemasteredShips_Release(void) {
	for (size_t i = 0; i < TIE_REMASTERED_SHIP_COUNT; ++i) {
		if (g_ships.ships[i].mesh)
			AeronScene_MeshDestroy(g_ships.ships[i].mesh);
		free(g_ships.ships[i].table);
		free(g_ships.ships[i].turns);
	}
	memset(&g_ships, 0, sizeof g_ships);
}

/* ---- Fit ------------------------------------------------------------------ */

static const AeronFlightBounds kEmptyBox = { { FLT_MAX, FLT_MAX, FLT_MAX }, { -FLT_MAX, -FLT_MAX, -FLT_MAX } };

static void TieRemasteredShips_GrowBox(AeronFlightBounds* box, const float pos[3]) {
	box->min = (AeronFlightVec3) { fminf(box->min.x, pos[0]), fminf(box->min.y, pos[1]), fminf(box->min.z, pos[2]) };
	box->max = (AeronFlightVec3) { fmaxf(box->max.x, pos[0]), fmaxf(box->max.y, pos[1]), fmaxf(box->max.z, pos[2]) };
}

/* Gives the model the size of the original, and its parts their places. Hardpoints and rotation axes keep their old
 * places: TieShipFit_Turns needs them so, and nothing else reads them. */
static void TieRemasteredShips_Fit(AeronFlightModel* model, const TieShipFit* fit) {
	/* The fit reads the bounds of the model, so the new ones are only stored at the end. */
	AeronFlightBounds boxes[AERON_MAX_MESH_COMPONENTS];
	AeronFlightBounds whole = kEmptyBox;
	for (uint32_t c = 0; c < model->component_count; ++c)
		boxes[c] = kEmptyBox;
	/* The vertices that only the levels of detail use come after the others. */
	const uint32_t count = model->render.vertex_count + model->render.lod_vertex_count;
	for (uint32_t i = 0; i < count; ++i) {
		AeronGltfVertex* v = &model->render.vertices[i];
		TieShipFit_Vertex(fit, (uint32_t)v->component, v->pos, v->normal, v->tangent);
		if ((uint32_t)v->component < model->component_count)
			TieRemasteredShips_GrowBox(&boxes[(uint32_t)v->component], v->pos);
		TieRemasteredShips_GrowBox(&whole, v->pos);
	}
	for (uint32_t c = 0; c < model->component_count; ++c) /* a part with nothing to draw has no box */
		model->components[c].bounds = boxes[c].min.x > boxes[c].max.x ? (AeronFlightBounds) { 0 } : boxes[c];
	model->bounds = whole;
	float widest = fmaxf(fit->entry->stern_width, fit->entry->engine_size);
	for (int axis = 0; axis < 3; ++axis)
		widest = fmaxf(widest, fit->size[axis]);
	for (uint32_t l = 0; l < model->render.lod_count; ++l)
		model->render.lods[l].error *= widest;
}

/* Turns a direction of part `part` at `from` with the fit. Returns how much a length grows that way. */
static float TieRemasteredShips_FitAxis(const TieShipFit* fit, uint32_t part, const float from[3],
										const float fitted[3], AeronFlightVec3* axis) {
	const float step = 0.1f; /* in metres */
	float to[3] = { from[0] + step * axis->x, from[1] + step * axis->y, from[2] + step * axis->z };
	TieShipFit_Vertex(fit, part, to, NULL, NULL);
	for (int i = 0; i < 3; ++i)
		to[i] = (to[i] - fitted[i]) / step;
	const float growth = sqrtf(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
	if (growth > 0.0f)
		*axis = (AeronFlightVec3) { to[0] / growth, to[1] / growth, to[2] / growth };
	return growth;
}

/* Gives the engine glows the size and the places of the fitted ship. The fit finds the engines by the old places of the
 * glows, so this comes last. Returns false only when out of memory. */
static bool TieRemasteredShips_FitGlows(AeronFlightModel* model, const TieShipFit* fit) {
	if (model->engine_glow_count == 0)
		return true;
	AeronFlightEngineGlow* glows = malloc(model->engine_glow_count * sizeof *glows);
	if (!glows)
		return false;
	memcpy(glows, model->engine_glows, model->engine_glow_count * sizeof *glows);
	for (uint32_t g = 0; g < model->engine_glow_count; ++g) {
		AeronFlightEngineGlow* glow = &glows[g];
		const uint32_t part = glow->component_index;
		const float from[3] = { glow->position.x, glow->position.y, glow->position.z };
		float fitted[3] = { from[0], from[1], from[2] };
		TieShipFit_Vertex(fit, part, fitted, NULL, NULL);
		glow->position = (AeronFlightVec3) { fitted[0], fitted[1], fitted[2] };
		glow->dimensions.x *= TieRemasteredShips_FitAxis(fit, part, from, fitted, &glow->right);
		glow->dimensions.y *= TieRemasteredShips_FitAxis(fit, part, from, fitted, &glow->up);
		/* dimensions.z is no length: it says how many times the glow is drawn out. */
		(void)TieRemasteredShips_FitAxis(fit, part, from, fitted, &glow->look);
	}
	memcpy(model->engine_glows, glows, model->engine_glow_count * sizeof *glows);
	free(glows);
	return true;
}

/* Sets the matrix, which turns the model and moves it to its place, and the radius that then holds its box. */
static void TieRemasteredShips_Place(TieRemasteredShip* ship, const TieRemasteredShipEntry* entry) {
	float radius_sq = 0.0f;
	TieShipFit_Matrix(entry, ship->local);
	for (int axis = 0; axis < 3; ++axis) {
		float low = ship->local[axis * 4 + 3], high = low;
		for (int from = 0; from < 3; ++from) {
			low += ship->local[axis * 4 + from] * ship->mesh->bound_min[from];
			high += ship->local[axis * 4 + from] * ship->mesh->bound_max[from];
		}
		const float far_side = fmaxf(fabsf(low), fabsf(high));
		radius_sq += far_side * far_side;
	}
	ship->bound_radius = sqrtf(radius_sq);
}

/* ---- Loading -------------------------------------------------------------- */

/* The mesh table that hides the parts of TFTC-C's default profile. Returns false only when out of memory. */
static bool TieRemasteredShips_HideParts(TieRemasteredShip* ship, const AeronFlightModel* model) {
	const AeronFlightComponentSet* hidden = TieShipFit_HiddenParts(model);
	if (!hidden)
		return true;
	ship->table = malloc(sizeof *ship->table);
	if (!ship->table)
		return false;
	/* An object without component states gives the table with everything shown. */
	const TieFlightObjectState whole = { .genus = TIE_GENUS_UTILITY };
	TieFlightMesh_BuildmeshTable(ship->mesh, &whole, NULL, ship->table);
	for (uint32_t c = 0; c < ship->mesh->component_count; ++c)
		if (hidden->members[c >> 5] >> (c & 31u) & 1u)
			ship->table->visibility_packed[c >> 2][c & 3] = 0.0f;
	return true;
}

/* Finds the parts that turn. Without the original model, or without memory, the ship is drawn with all at rest. */
static void TieRemasteredShips_FindTurns(TieRemasteredShip* ship, const TieShipFit* fit) {
	char error[256];
	const TieFlightModelApi models = TieFlightAssets_ModelApi();
	const TieFlightModelView* original =
		models.acquire ? models.acquire(models.context, fit->entry->species, error, sizeof error) : NULL;
	if (!original)
		return;
	TieShipTurn turns[TIE_SHIP_MAX_TURNS];
	const uint32_t count = TieShipFit_Turns(fit, original, turns);
	if (count == 0)
		return;
	ship->turns = malloc(count * sizeof *turns);
	if (!ship->turns)
		return;
	memcpy(ship->turns, turns, count * sizeof *turns);
	ship->turn_count = count;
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
	if (!TieShipSplit_Apply(species, entry->parts, &model))
		Aeron_LogWarn("tie.remastered", "cannot divide the parts of %s", file);
	TieShipFit fit;
	TieShipFit_Init(&fit, entry, &model, file);
	ship->parts = fit.parts;
	ship->part_count = fit.part_count;
	ship->dock_lift = entry->dock_lift;
	TieRemasteredShips_FindTurns(ship, &fit);
	TieRemasteredShips_Fit(&model, &fit);
	if (!TieRemasteredShips_FitGlows(&model, &fit))
		model.engine_glow_count = 0;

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

	/* The pictures of the ship's hull wear and of its moving lights. */
	const AeronSceneMeshCreateInfo create = {
		.model = &model,
		.effect_atlas = TieRemasteredShip_HasEffects(entry) ? TieRemasteredEffects_Atlas() : NULL,
		.debug_name = file,
		.variants = variants.count ? &variants : NULL,
	};
	/* Each ship is uploaded on its own. When the GPU has no room for one, only that ship stays original, and not the
	 * whole mission fails to load. It also frees the upload memory of a ship while the next ones load. */
	AeronCommandBuffer* cmd = Aeron_AcquireCommandBuffer();
	AeronSceneMeshCreateStatus status = AERON_SCENE_MESH_CREATE_RESOURCE_FAILURE;
	if (cmd)
		ship->mesh = AeronScene_MeshCreateEx(cmd, &create, &status);
	/* It's submitted even without a mesh: the atlas may have grown, and the copy of its pictures is in there. */
	if (cmd && !Aeron_SubmitCommandBuffer(cmd) && ship->mesh) {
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
