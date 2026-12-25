#include "tie_remaster/flight/remastered_ships.h"

#include "aeron/asset/flight_model.h"
#include "aeron/asset/opt_model.h"
#include "aeron/log.h"
#include "aeron/scene/present.h"
#include "aeron/vfs.h"
#include "tie_remaster/flight/mesh_common.h"
#include "tie_remaster/flight/remastered_mode.h"
#include "tie_remaster/flight/remastered_sky.h"
#include "tie_runtime/snapshot/snapshot.h"
#include "tie_runtime/species_id.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SHIP_MAX_BYTES ((size_t)512 * 1024 * 1024)
#define SHIP_EMISSION_EV100 15.0f /* OpenXWA exposure.ev100, as in cockpit3d.c */
#define SHIP_HIDDEN_SET "hidden_by_profile.default"
#define SHIP_MAX_COLOURS 4u

typedef struct TieRemasteredShipEntry {
	uint16_t species;
	const char* file; /* relative to the TFRemastered folder */
	/* The two models have the same axes and unit, but not the same origin, and a few not the same size. These were
	 * measured by laying the outlines of the hulls over each other. */
	float scale;
	float offset[3]; /* OPT units, after the scale: x to the side, -y forward, z up */
	/* How many squadron colours the original model shows (FG.camoflage). With 1, the ship always looks the same,
	 * even when TFTC-C has more colours for it. */
	uint32_t colours;
} TieRemasteredShipEntry;

static const TieRemasteredShipEntry k_entries[] = {
	{ TIE_SPECIES_X_WING, "ships/Xwing.glb", 1.0f, { 0.0f, -28.0f, 0.0f }, 4 },
	{ TIE_SPECIES_B_WING, "ships/Bwing.glb", 1.0f, { 0.0f, -10.0f, 0.0f }, 4 },
	{ TIE_SPECIES_TIE_FIGHTER, "ships/TieFighter.glb", 1.0f, { 0.0f, 0.0f, 0.0f }, 4 },
	{ TIE_SPECIES_TIE_BOMBER, "ships/TieBomber.glb", 1.3f, { 0.0f, 56.0f, 0.0f }, 4 },
	{ TIE_SPECIES_IMPERIAL_STAR_DESTROYER, "ships/ImperialStarDestroyerTFTC-C.glb", 1.0f,
	  { 0.0f, -7000.0f, -600.0f }, 1 },
};
#define SHIP_ENTRY_COUNT (sizeof k_entries / sizeof k_entries[0])

static struct {
	bool tried[SHIP_ENTRY_COUNT];
	TieRemasteredShip ships[SHIP_ENTRY_COUNT]; /* mesh is NULL when not loaded */
} g_ships;

static int TieRemasteredShips_Find(uint16_t species) {
	for (size_t i = 0; i < SHIP_ENTRY_COUNT; ++i)
		if (k_entries[i].species == species)
			return (int)i;
	return -1;
}

const TieRemasteredShip* TieRemasteredShips_Get(uint16_t species) {
	const int index = TieRemasteredMode_Active() ? TieRemasteredShips_Find(species) : -1;
	return index >= 0 && g_ships.ships[index].mesh ? &g_ships.ships[index] : NULL;
}

void TieRemasteredShips_Release(void) {
	for (size_t i = 0; i < SHIP_ENTRY_COUNT; ++i) {
		if (g_ships.ships[i].mesh)
			AeronScene_MeshDestroy(g_ships.ships[i].mesh);
		free(g_ships.ships[i].table);
	}
	memset(&g_ships, 0, sizeof g_ships);
}

/* Sets the matrix, and the radius that holds the model's box once it is moved and scaled. */
static void TieRemasteredShips_Place(TieRemasteredShip* ship, const TieRemasteredShipEntry* entry) {
	float radius_sq = 0.0f;
	memset(ship->local, 0, sizeof ship->local);
	ship->local[15] = 1.0f;
	for (int axis = 0; axis < 3; ++axis) {
		const float offset = entry->offset[axis] / AERON_OPT_UNITS_PER_METER;
		ship->local[axis * 5] = entry->scale;
		ship->local[axis * 4 + 3] = offset;
		const float low = fabsf(ship->mesh->bound_min[axis] * entry->scale + offset);
		const float high = fabsf(ship->mesh->bound_max[axis] * entry->scale + offset);
		const float far_side = fmaxf(low, high);
		radius_sq += far_side * far_side;
	}
	ship->bound_radius = sqrtf(radius_sq);
}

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

void TieRemasteredShips_Prepare(AeronCommandBuffer* cmd, uint16_t species) {
	const int index = cmd && TieRemasteredMode_Active() ? TieRemasteredShips_Find(species) : -1;
	if (index < 0 || g_ships.tried[index])
		return;
	g_ships.tried[index] = true;

	const TieRemasteredShipEntry* entry = &k_entries[index];
	TieRemasteredShip* ship = &g_ships.ships[index];
	AeronVfs* vfs = TieRemasteredSky_Vfs();
	uint8_t* bytes = NULL;
	size_t size = 0;
	if (!vfs || !AeronVfs_ReadAll(vfs, AERON_VFS_ROOT_ASSET, entry->file, SHIP_MAX_BYTES, &bytes, &size)) {
		Aeron_LogWarn("tie.remastered", "cannot read %s from the Remastered folder; using the original ship",
					  entry->file);
		return;
	}
	AeronFlightModel model = { 0 };
	const bool built = Aeron_FlightModelBuildMemory(bytes, size, entry->file, &model);
	free(bytes);
	if (!built) {
		Aeron_LogWarn("tie.remastered", "%s is not a valid flight model; using the original ship", entry->file);
		return;
	}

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
		.debug_name = entry->file,
		.variants = variants.count ? &variants : NULL,
	};
	AeronSceneMeshCreateStatus status = AERON_SCENE_MESH_CREATE_SUCCESS;
	ship->mesh = AeronScene_MeshCreateEx(cmd, &create, &status);
	if (!ship->mesh) {
		Aeron_LogWarn("tie.remastered", "scene mesh creation failed for %s (%s); using the original ship",
					  entry->file,
					  status == AERON_SCENE_MESH_CREATE_RESOURCE_FAILURE ? "GPU resource failure"
																		 : "invalid converted model");
	} else if (!TieRemasteredShips_HideParts(ship, &model)) {
		Aeron_LogWarn("tie.remastered", "out of memory for %s; using the original ship", entry->file);
		AeronScene_MeshDestroy(ship->mesh);
		ship->mesh = NULL;
	} else {
		TieRemasteredShips_Place(ship, entry);
		Aeron_LogInfo("tie.remastered", "loaded %s: %u vertices, %u materials, %u colours, %u levels of detail",
					  entry->file, ship->mesh->vertex_count, ship->mesh->material_count, ship->mesh->variant_count,
					  ship->mesh->lod_count);
	}
	Aeron_FlightModelFree(&model);
}
