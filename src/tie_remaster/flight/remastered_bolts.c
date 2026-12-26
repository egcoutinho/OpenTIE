#include "tie_remaster/flight/remastered_bolts.h"

#include "aeron/asset/flight_model.h"
#include "aeron/asset/opt_model.h"
#include "aeron/log.h"
#include "aeron/render.h"
#include "aeron/scene/present.h"
#include "aeron/vfs.h"
#include "tie_remaster/flight/remastered_bolt_table.h"
#include "tie_remaster/flight/remastered_mode.h"
#include "tie_remaster/flight/remastered_sky.h"
#include "tie_remaster/flight/render_math.h"
#include "tie_runtime/snapshot/snapshot.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BOLT_MAX_BYTES ((size_t)64 * 1024 * 1024)
#define BOLT_EMISSION_EV100 15.0f /* OpenXWA exposure.ev100, as in cockpit3d.c */

/* OpenXWA's `projectiles` settings (resources/remaster/config.yaml). */
#define BOLT_MIN_WIDTH_PX 1.0f
#define BOLT_FADE_WIDTH_PX 4.0f /* at 1080 lines */
#define BOLT_FADE_POWER 0.2f
#define BOLT_EMISSION_SCALE 0.04f
/* OpenXWA's 0.7, times its bloom intensity (0.15) over this game's (0.2): the glow comes out the same. */
#define BOLT_BLOOM_SCALE 0.525f

/* TFTC-C's ion bolts fill their whole picture, where the lasers only fill the middle of theirs. An ion cannon close to
 * the pilot's eye then fires a wide blade, so this mode draws the ions narrower than TFTC-C does. */
#define BOLT_ION_WIDTH 0.4f

/* The light of a warhead: XwaRemasterShip_ScenePointLight and `point_lights` of OpenXWA. */
#define WARHEAD_LIGHT_MATCH_M 27.5f
#define WARHEAD_LIGHT_ILLUMINANCE 300.0f
#define WARHEAD_LIGHT_RADIUS_M 0.25f

static struct {
	bool tried[TIE_REMASTERED_BOLT_COUNT];
	bool warned; /* that a file is missing: an import from before the bolts has none of them */
	TieRemasteredBolt bolts[TIE_REMASTERED_BOLT_COUNT]; /* mesh is NULL when not loaded */
} g_bolts;

static int TieRemasteredBolts_Find(uint16_t species) {
	/* The three magnetic pulse warheads look the same. */
	if (species == TIE_SPECIES_PROJECTILE_MAGNETIC_PULSE_2 || species == TIE_SPECIES_PROJECTILE_MAGNETIC_PULSE_3)
		species = TIE_SPECIES_PROJECTILE_MAGNETIC_PULSE;
	for (size_t i = 0; i < TIE_REMASTERED_BOLT_COUNT; ++i)
		if (kTieRemasteredBolts[i].species == species)
			return (int)i;
	return -1;
}

const TieRemasteredBolt* TieRemasteredBolts_Get(uint16_t species) {
	const int index = TieRemasteredMode_Active() ? TieRemasteredBolts_Find(species) : -1;
	return index >= 0 && g_bolts.bolts[index].mesh ? &g_bolts.bolts[index] : NULL;
}

void TieRemasteredBolts_Release(void) {
	for (size_t i = 0; i < TIE_REMASTERED_BOLT_COUNT; ++i)
		if (g_bolts.bolts[i].mesh)
			AeronScene_MeshDestroy(g_bolts.bolts[i].mesh);
	memset(&g_bolts, 0, sizeof g_bolts);
}

/* ---- Loading -------------------------------------------------------------- */

/* Lists in `looks` the variants of the model that some craft fires, colour 0 first, and points bolt->variants at
 * them. Returns how many there are, or 0 when the model has one look only. */
static uint32_t TieRemasteredBolts_ListColours(TieRemasteredBolt* bolt, TieRemasteredBoltWeapon weapon,
											   const AeronGltfModel* model,
											   uint32_t looks[TIE_REMASTERED_BOLT_COLOURS]) {
	if (weapon == TIE_BOLT_WARHEAD || model->markings_count == 0)
		return 0;
	uint32_t count = 0;
	looks[count++] = Aeron_GltfMarkingsVariant(model, 0);
	for (size_t p = 0; p < TIE_REMASTERED_BOLT_PALETTE_COUNT; ++p) {
		const uint32_t colour = kTieRemasteredBoltPalettes[p].colour[weapon];
		/* A colour that the model lacks stays at colour 0. */
		if (colour >= TIE_REMASTERED_BOLT_COLOURS || colour >= model->markings_count || colour == 0 ||
			bolt->variants[colour])
			continue;
		bolt->variants[colour] = (uint8_t)count;
		looks[count++] = Aeron_GltfMarkingsVariant(model, colour);
	}
	return count;
}

void TieRemasteredBolts_Prepare(uint16_t species) {
	const int index = TieRemasteredMode_Active() ? TieRemasteredBolts_Find(species) : -1;
	if (index < 0 || g_bolts.tried[index])
		return;
	g_bolts.tried[index] = true;

	const TieRemasteredBoltEntry* entry = &kTieRemasteredBolts[index];
	TieRemasteredBolt* bolt = &g_bolts.bolts[index];
	char file[96]; /* relative to the TFRemastered folder */
	snprintf(file, sizeof file, "ships/bolts/%s.glb", entry->model);
	AeronVfs* vfs = TieRemasteredSky_Vfs();
	uint8_t* bytes = NULL;
	size_t size = 0;
	if (!vfs || !AeronVfs_ReadAll(vfs, AERON_VFS_ROOT_ASSET, file, BOLT_MAX_BYTES, &bytes, &size)) {
		if (!g_bolts.warned)
			Aeron_LogWarn("tie.remastered", "cannot read %s from the Remastered folder; using the original shot",
						  file);
		g_bolts.warned = true;
		return;
	}
	AeronFlightModel model = { 0 };
	const bool built = Aeron_FlightModelBuildMemory(bytes, size, file, &model);
	free(bytes);
	if (!built) {
		Aeron_LogWarn("tie.remastered", "%s is not a valid flight model; using the original shot", file);
		return;
	}
	/* As for the ships (remastered_ships.c). */
	const float exposure = AeronScenePresent_ExposureFromEv100(BOLT_EMISSION_EV100);
	for (uint32_t m = 0; m < model.render.material_count; ++m)
		model.render.materials[m].emissive_strength *= exposure;

	uint32_t looks[TIE_REMASTERED_BOLT_COLOURS];
	const AeronSceneMeshVariants variants = {
		.variants = looks,
		.count = TieRemasteredBolts_ListColours(bolt, entry->weapon, &model.render, looks),
	};
	const AeronSceneMeshCreateInfo create = {
		.model = &model,
		.debug_name = file,
		.variants = variants.count ? &variants : NULL,
	};
	AeronCommandBuffer* cmd = Aeron_AcquireCommandBuffer();
	AeronSceneMeshCreateStatus status = AERON_SCENE_MESH_CREATE_RESOURCE_FAILURE;
	if (cmd)
		bolt->mesh = AeronScene_MeshCreateEx(cmd, &create, &status);
	if (!bolt->mesh) {
		Aeron_CancelCommandBuffer(cmd);
	} else if (!Aeron_SubmitCommandBuffer(cmd)) {
		AeronScene_MeshDestroy(bolt->mesh);
		bolt->mesh = NULL;
		status = AERON_SCENE_MESH_CREATE_RESOURCE_FAILURE;
	}
	Aeron_FlightModelFree(&model);
	if (!bolt->mesh) {
		Aeron_LogWarn("tie.remastered", "scene mesh creation failed for %s (%s); using the original shot", file,
					  status == AERON_SCENE_MESH_CREATE_RESOURCE_FAILURE ? "GPU resource failure"
																		 : "invalid converted model");
		return;
	}
	float radius_sq = 0.0f;
	for (int axis = 0; axis < 3; ++axis) {
		const float side = fmaxf(fabsf(bolt->mesh->bound_min[axis]), fabsf(bolt->mesh->bound_max[axis]));
		radius_sq += side * side;
	}
	bolt->bound_radius = sqrtf(radius_sq);
	bolt->width = entry->weapon == TIE_BOLT_ION || entry->weapon == TIE_BOLT_ION_TURBO ? BOLT_ION_WIDTH : 1.0f;
	bolt->warhead = entry->weapon == TIE_BOLT_WARHEAD;
	Aeron_LogInfo("tie.remastered", "loaded %s: %u colours, %u lights", file, variants.count, bolt->mesh->light_count);
}

/* ---- Drawing -------------------------------------------------------------- */

uint32_t TieRemasteredBolts_Variant(const TieRemasteredBolt* bolt, const TieFlightObjectState* shot) {
	if (bolt->warhead)
		return 0;
	const TieRemasteredBoltWeapon weapon = kTieRemasteredBolts[bolt - g_bolts.bolts].weapon;
	for (size_t p = 0; p < TIE_REMASTERED_BOLT_PALETTE_COUNT; ++p) {
		const TieRemasteredBoltPalette* palette = &kTieRemasteredBoltPalettes[p];
		if (shot->parent_ship_idx < palette->first || shot->parent_ship_idx > palette->last)
			continue;
		const uint8_t colour = palette->colour[weapon];
		return colour < TIE_REMASTERED_BOLT_COLOURS ? bolt->variants[colour] : 0;
	}
	return 0;
}

bool TieRemasteredBolts_Light(const TieFlightObjectState* shot, const float position[3],
							  const float warhead_color[3], AeronSceneLight* out) {
	const TieRemasteredBolt* bolt = TieRemasteredBolts_Get(shot->ship_idx);
	if (!bolt)
		return false;
	const float exposure = AeronScenePresent_ExposureFromEv100(BOLT_EMISSION_EV100);
	float transform[16];
	TieRenderMath_Mat4FromQuaternionTranslation(transform, shot->ori, position, AERON_OPT_UNITS_PER_METER);
	/* A bolt has one light for each of its colours. */
	const uint32_t variant = TieRemasteredBolts_Variant(bolt, shot);
	for (uint32_t i = 0; i < bolt->mesh->light_count; ++i)
		if (AeronScene_MeshLight(bolt->mesh, i, transform, AERON_OPT_UNITS_PER_METER, /*table=*/NULL, variant,
								 /*hidden_tag_groups=*/0, exposure / AERON_SCENE_LUMENS_PER_WATT, 1.0f, out))
			return true;
	const float* low = bolt->mesh->bound_min;
	const float* high = bolt->mesh->bound_max;
	const AeronFlightLight tube = {
		.position = { 0.5f * (low[0] + high[0]), 0.5f * (low[1] + high[1]), 0.5f * (low[2] + high[2]) },
		.color = { warhead_color[0], warhead_color[1], warhead_color[2] },
		.intensity = 0.5f * WARHEAD_LIGHT_MATCH_M * WARHEAD_LIGHT_ILLUMINANCE / AERON_OPT_UNITS_PER_METER,
		.shape = AERON_FLIGHT_LIGHT_TUBE,
		.half_x = { 0.0f, 0.5f * (high[1] - low[1]), 0.0f },
		.source_radius = WARHEAD_LIGHT_RADIUS_M,
	};
	return AeronScene_FlightLight(&tube, transform, AERON_OPT_UNITS_PER_METER, exposure, 1.0f, out) != 0;
}

void TieRemasteredBolts_ConfigureScene(AeronScene3D* scene, int height) {
	AeronScene_SetEmissionMinWidth(scene, BOLT_MIN_WIDTH_PX);
	AeronScene_SetEmissionFade(scene, BOLT_FADE_WIDTH_PX * (float)height / 1080.0f, BOLT_FADE_POWER);
	AeronScene_SetEmissionLight(scene, BOLT_EMISSION_SCALE, BOLT_BLOOM_SCALE);
}
