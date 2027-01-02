/* Per-frame flight rendering and post-processing orchestration. */

#include "tie_remaster/flight/backdrops.h"
#include "tie_remaster/flight/billboards.h"
#include "tie_remaster/flight/classic_draw.h"
#include "tie_remaster/flight/cockpit/renderer.h"
#include "tie_remaster/flight/cockpit3d.h"
#include "tie_remaster/flight/engine_glows.h"
#include "tie_remaster/flight/hull_arcs.h"
#include "tie_remaster/flight/hull_marks.h"
#include "tie_remaster/flight/hyperspace.h"
#include "tie_remaster/flight/hyperstars.h"
#include "tie_remaster/flight/line_draw.h"
#include "tie_remaster/flight/mesh_common.h"
#include "tie_remaster/flight/pbr.h"
#include "tie_remaster/flight/point_lights.h"
#include "tie_remaster/flight/remastered_bolts.h"
#include "tie_remaster/flight/remastered_dust.h"
#include "tie_remaster/flight/remastered_effects.h"
#include "tie_remaster/flight/remastered_explosions.h"
#include "tie_remaster/flight/remastered_mode.h"
#include "tie_remaster/flight/remastered_ships.h"
#include "tie_remaster/flight/remastered_sky.h"
#include "tie_remaster/flight/remastered_suns.h"
#include "tie_remaster/flight/render_math.h"
#include "tie_remaster/flight/renderer_internal.h"
#include "tie_remaster/flight/sprite_cache.h"
#include "tie_remaster/flight/stars.h"
#include "tie_remaster/flight/target_display.h"
#include "tie_remaster/gpu_debug.h"
#include "tie_remaster/scene2d/srgb_math.h"
#include "tie_runtime/hooks/hyperspace_jump.h"

#include "aeron/asset/opt_model.h"
#include "aeron/aeron.h"
#include "aeron/log.h"
#include "aeron/scene/mesh_overlay.h"
#include "aeron/scene/sprites.h"
#include "aeron/scene/world.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aeron/scene/environment.h"
#include "tie_runtime/audio/config.h"
#include "tie_runtime/diagnostics/diagnostics.h"
#include "tie_runtime/display/classic_display.h"
#include "tie_runtime/display/classic_framebuffer.h"
#include "tie_runtime/flight_assets/model_types.h"
#include "tie_runtime/input/input.h"
#include "tie_runtime/runtime/exports.h"
#include "tie_runtime/runtime/profile.h"
#include "tie_runtime/snapshot/snapshot.h"
#include "tie_runtime/storage/storage.h"

#define TIE_FLIGHT_DEEP_SPACE_PALETTE_INDEX 0xFBu
#define TIE_FLIGHT_MB_REFERENCE_FRAME_US 32000u
/* The largest error a level of detail may show, in pixels of a 1080-line picture (OpenXWA model_lod.max_error). */
#define TIE_FLIGHT_LOD_MAX_ERROR_PX 1.0f

/* Round a float viewport rect to the HAL's integer viewport. */
static AeronRectI TieFlightPasses_ViewportRect(float x, float y, float w, float h) {
	return (AeronRectI) {
		.x = (int)lrintf(x),
		.y = (int)lrintf(y),
		.width = (int)lrintf(w),
		.height = (int)lrintf(h),
	};
}

static void TieFlightRenderer_ConfigureTemporal(TieFlightRenderer* g, int32_t delta_us,
												AeronTemporalMode mode, bool history_valid) {
	if (mode == AERON_TEMPORAL_OFF) {
		AeronScene_SetTemporal(g->scene, &(AeronSceneTemporalDesc) { .mode = AERON_TEMPORAL_OFF });
		g->fsr_reset_pending = true;
		return;
	}

	float frame_delta_ms = 16.6667f;
	if (delta_us > 0 && delta_us <= 250000) {
		frame_delta_ms = (float)delta_us / 1000.0f;
	} else {
		g->fsr_reset_pending = true;
	}
	if (!history_valid)
		g->fsr_reset_pending = true;
	AeronScene_SetTemporal(g->scene, &(AeronSceneTemporalDesc) {
										 .mode = mode,
										 .frame_time_delta_ms = frame_delta_ms,
										 .sharpness = g->fsr_sharpness,
										 .reset_history = g->fsr_reset_pending,
									 });
	g->fsr_reset_pending = false;
}

static void TieFlightRenderer_MotionBlurResetTiming(TieFlightRenderer* g, uint64_t host_time_us) {
	g->mb_pose_host_us = host_time_us;
	g->mb_velocity_span_us = 0;
	g->mb_pose_host_valid = true;
}

static void TieFlightRenderer_MotionBlurRecordPose(TieFlightRenderer* g, uint64_t host_time_us) {
	g->mb_velocity_span_us =
		g->mb_pose_host_valid && host_time_us > g->mb_pose_host_us ? host_time_us - g->mb_pose_host_us : 0;
	g->mb_pose_host_us = host_time_us;
	g->mb_pose_host_valid = true;
}

static float TieFlightRenderer_MotionBlurLogicalFrameShutter(const TieFlightRenderer* g) {
	if (g->mb_velocity_span_us == 0)
		return 0.0f;
	return (float)((double)g->mb_shutter * (double)TIE_FLIGHT_MB_REFERENCE_FRAME_US /
				   (double)g->mb_velocity_span_us);
}

/* The GLB package has exactly one required catalog skybox. */
/* Scene submissions queue the PbrLightFS block before AeronScene_Render. */

/* TIE-world → cube-sampling basis (90° about +X, proper rotation,
 * det = +1):
 *     TIE +X (right)   → cube +X (right)
 *     TIE +Y (forward) → cube -Z (forward, per cube convention)
 *     TIE +Z (up)      → cube +Y (up)
 * so cubemaps can be authored in the standard tool convention
 * (+X right, +Y up, +Z back; each face viewed from outside the
 * cube) and render un-mirrored to the player inside the cube. */
static const float k_tie_world_to_cube[9] = {
	1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f,
};

/* The catalog skybox, as an Aeron environment that only has a sky. Its
 * empty light list matters only to games that take their lights from the
 * environment; TIE keeps its own sun and never reads them. The radiance
 * path is set from the catalog after parsing this text. */
static const char k_tie_sky_environment_yaml[] =
	"environments:\n"
	"  tie_skybox:\n"
	"    radiance: catalog\n"
	"    intensity: 1.0\n"
	"    directional_lights: []\n";

void TieFlightRenderer_ReleaseSkybox(TieFlightRenderer* g) {
	AeronEnvironmentLibrary_Destroy(g->sky_library);
	AeronEnvironmentDefinitionSet_Destroy(g->sky_definitions);
	g->sky_library = NULL;
	g->sky_definitions = NULL;
	g->sky_environment = NULL;
	g->sky_tftc = false;
	TieRemasteredSuns_Clear();
}

/* The catalog skybox is required by its package, so its failure is fatal. A
 * Remastered sky is optional: any failure is a warning and the mission keeps
 * its original sky. */
static void TieFlightRenderer_SkyboxFail(TieFlightRenderer* g, const char* full_path, const char* reason,
										 bool fatal) {
	if (fatal) {
		char error[768];
		snprintf(error, sizeof error, "cannot load required ASSET/%s: %s", full_path, reason);
		Aeron_RequestFatalError("Flight Asset Error", error);
		return;
	}
	Aeron_LogWarn("tie.remastered", "Remastered sky %s: %s; using the original sky", full_path, reason);
	TieFlightRenderer_ReleaseSkybox(g);
}

/* Loads the cube `prefix` + `rel` from `vfs` as the sky. `rotation` (yaw, pitch,
 * roll in degrees) and `intensity` apply when given. The library accepts BC6H or
 * RGBA16F cubes (tools/starfield bakes BC6H). */
static void TieFlightRenderer_LoadSkybox(TieFlightRenderer* g, AeronCommandBuffer* cmd, AeronVfs* vfs,
										 const char* prefix, const char* rel, const float* rotation,
										 float intensity, bool fatal) {
	char full[1024];
	snprintf(full, sizeof full, "%s%s", prefix, rel);

	AeronConfigError cfg_error = { 0 };
	AeronConfigFile* doc = NULL;
	const bool parsed =
		AeronConfigFile_LoadYamlMemory(AERON_VFS_ROOT_ASSET, full, k_tie_sky_environment_yaml,
									   sizeof k_tie_sky_environment_yaml - 1, &doc, &cfg_error) &&
		AeronConfigFile_SetString(doc, "environments.tie_skybox.radiance", rel, &cfg_error) &&
		(intensity == 1.0f ||
		 AeronConfigFile_SetFloat(doc, "environments.tie_skybox.intensity", intensity, &cfg_error)) &&
		AeronEnvironment_ParseDefinitions(AeronConfigNode_MapGet(AeronConfigFile_Root(doc), "environments"),
										  &g->sky_definitions, &cfg_error);
	AeronConfigFile_Destroy(doc);
	if (!parsed) {
		TieFlightRenderer_SkyboxFail(g, full, cfg_error.message, fatal);
		return;
	}

	AeronEnvironmentLibraryDesc desc = {
		.definitions = g->sky_definitions,
		.vfs = vfs,
		.root = AERON_VFS_ROOT_ASSET,
		.path_prefix = prefix,
	};
	memcpy(desc.base_world_to_cube, k_tie_world_to_cube, sizeof desc.base_world_to_cube);
	g->sky_library = AeronEnvironmentLibrary_Create(&desc);
	if (!g->sky_library) {
		TieFlightRenderer_SkyboxFail(g, full, "cannot create the environment library", fatal);
		return;
	}

	AeronEnvironmentReference reference = { 0 };
	snprintf(reference.environment, sizeof reference.environment, "%s", "tie_skybox");
	if (rotation) {
		reference.has_rotation = true;
		memcpy(reference.rotation_degrees, rotation, sizeof reference.rotation_degrees);
	}
	TIE_GPU_PUSH(cmd, "Flight skybox upload");
	const bool prepared = AeronEnvironmentLibrary_Prepare(g->sky_library, cmd, &reference, 1);
	TIE_GPU_POP(cmd);
	g->sky_environment = prepared ? AeronEnvironmentLibrary_Find(g->sky_library, 0) : NULL;
	if (!g->sky_environment) {
		const char* reason = prepared ? AeronEnvironmentLibrary_FailureReason(g->sky_library, 0) : NULL;
		TieFlightRenderer_SkyboxFail(g, full, reason ? reason : "cannot prepare the skybox", fatal);
	}
}

/* The direction to the light of the ships and the 3D cockpit: the TFTC sky's sun, or the game's own light. */
static const float* TieFlightRenderer_LightDirection(const TieSnapshot* snap) {
	const float* sun = TieRemasteredSuns_LightDirection();
	return sun ? sun : snap->directional_dir;
}

/* The light of the hyperspace jump on the cockpit and the ship. In the tunnel, the light from its end replaces the sun. */
static void TieFlightRenderer_AddJumpLight(AeronScene3D* scene, TieFlightPbrPassUniforms* pbr,
										   const TieFlightHyperspaceLight* light) {
	float* const sides[6] = { pbr->amb_pos_x, pbr->amb_neg_x, pbr->amb_pos_y,
							  pbr->amb_neg_y, pbr->amb_pos_z, pbr->amb_neg_z };
	for (int side = 0; side < 6; ++side)
		for (int c = 0; c < 3; ++c)
			sides[side][c] += light->ambient[c];
	if (!light->in_tunnel)
		return;
	memcpy(pbr->sun_color, light->key_color, sizeof pbr->sun_color);
	AeronScene_SetPbrEnvironment(scene, &light->walls);
}

/* The share of the sun's light that a camera outside the ships gives to what it sees. */
#define CAMERA_FILL 0.45f

/* Whether the camera is outside the ships: the third-person views, the replay's cameras and the hyperspace scenes. */
static bool TieFlightRenderer_CameraIsOutside(const TieSnapshot* snap) {
	return snap->camera.zoom_active != 0 || snap->replay_mode == 2;
}

/* Remastered mode: a soft light without shadows that comes from the camera, so that a ship with the sun behind it isn't
 * black. It is part of the ambient light, whose six sides the shader mixes by the square of the normal: a surface that
 * faces the camera gets CAMERA_FILL of the sun, and one that faces away gets nothing. */
static void TieFlightRenderer_AddCameraFill(TieFlightPbrPassUniforms* pbr, const TieSnapshot* snap) {
	if (!TieRemasteredMode_Active() || !TieFlightRenderer_CameraIsOutside(snap))
		return;
	float eye[9]; /* right, down and forward */
	TieRenderMath_QuaternionToMat3(snap->camera.ori, eye);
	float sum = 0.0f;
	for (int axis = 0; axis < 3; ++axis)
		sum += fabsf(eye[6 + axis] * eye[6 + axis] * eye[6 + axis]);
	if (!(sum > 0.0f))
		return;
	float* sides[3][2] = {
		{ pbr->amb_pos_x, pbr->amb_neg_x },
		{ pbr->amb_pos_y, pbr->amb_neg_y },
		{ pbr->amb_pos_z, pbr->amb_neg_z },
	};
	for (int axis = 0; axis < 3; ++axis) {
		const float to_camera = -eye[6 + axis];
		float* side = sides[axis][to_camera < 0.0f];
		for (int c = 0; c < 3; ++c) /* the sun's colour is multiplied by pi, and the ambient light isn't */
			side[c] += CAMERA_FILL * pbr->sun_color[c] / 3.14159265f * fabsf(to_camera) / sum;
	}
}

/* The headlight starts this far in front of the pilot's eye. No part of the seven cabins is farther from the eye, so
 * the whole cabin is behind the light, whichever way the pilot looks. */
#define HEADLIGHT_AHEAD_M 12.0f

/* Remastered mode, inside the craft: a soft light without shadows that shines where the pilot looks, so that what is
 * there can be seen with the sun behind it. Aeron gives a light the same strength everywhere within its source_radius,
 * so one as large as the range is as strong far away as near, until it fades out toward the range. */
static void TieFlightRenderer_AddHeadlight(AeronScene3D* scene, const float sun_color[3], const TieSnapshot* snap) {
	TieFlightPointLightParams params;
	TieFlightPointLights_GetParams(&params);
	if (!params.enabled || !(params.headlight_strength > 0.0f) || !TieRemasteredMode_Active() ||
		TieFlightRenderer_CameraIsOutside(snap))
		return;
	float eye[9]; /* right, down and forward */
	TieRenderMath_QuaternionToMat3(snap->camera.ori, eye);
	const float range = params.headlight_range_m * AERON_OPT_UNITS_PER_METER;
	AeronSceneLight light = { 0 };
	light.radius = range;
	light.source_radius = range;
	/* The whole screen is inside the full part of the cone, and nothing behind the light is lit. */
	light.spot_inner_angle = 1.30f;
	light.spot_outer_angle = 1.50f;
	for (int k = 0; k < 3; ++k) {
		light.pos[k] = eye[6 + k] * HEADLIGHT_AHEAD_M * AERON_OPT_UNITS_PER_METER;
		light.direction[k] = eye[6 + k];
		light.color[k] = params.headlight_strength * sun_color[k] * range * range;
	}
	AeronScene_AddLight(scene, &light);
}

/* ===== Per-frame driver ============================================== */

static bool TieFlightRenderer_RefreshPaletteLut(TieFlightRenderer* g, AeronCommandBuffer* cmd,
												const uint32_t snap_palette[256]) {
	/* HD mode never samples the palette texture — only the classic
	 * mesh / line FS reads it. The engine cycles palette slots
	 * 0xF8/0xF9/0xFA at ~7-14 Hz (gamesnd_drive_palette_cycle), which
	 * otherwise produces a per-cycle GPU upload here for no observable
	 * effect. Skip while HD is active; the cached snapshot goes stale
	 * but the memcmp below catches that on the next toggle to classic
	 * and brings the texture back in sync. */
	if (g->scene_model_backend)
		return true;
	/* Skip the upload if the palette didn't change. The 1KB compare
	 * is cheap relative to a copy pass. */
	if (memcmp(g->palette_cached, snap_palette, sizeof g->palette_cached) == 0)
		return true;
	memcpy(g->palette_cached, snap_palette, sizeof g->palette_cached);
	if (!TieFlightRenderer_UploadToTexture(cmd, g->palette_tex, 256, 1, 4, snap_palette)) {
		Aeron_RequestFatalRendererError("flight palette upload");
		return false;
	}
	return true;
}

static bool TieFlightRenderer_RefreshMaterialcolors(TieFlightRenderer* g, AeronCommandBuffer* cmd) {
	/* Same rationale as TieFlightRenderer_RefreshPaletteLut — HD mode doesn't sample
	 * the materialcolors LUT; only the classic mesh FS does. The cache
	 * may go stale during an HD session but the memcmp on toggle-to-
	 * classic re-syncs cleanly. */
	if (g->scene_model_backend)
		return true;
	const uint8_t* mc = TieRecoveredData_MaterialColors();
	if (!mc)
		return true;
	/* Skip the upload when the table hasn't changed. Engine row-13
	 * mutation via drawpol_setmarkingcolors is rare (per-mission
	 * setup, not per-tick), so a 720-byte memcmp here lets us avoid
	 * a copy-pass + 720-byte transfer-buffer alloc every frame. */
	if (g->materialcolors_have_cache &&
		memcmp(g->materialcolors_cached, mc, sizeof g->materialcolors_cached) == 0) {
		return true;
	}
	memcpy(g->materialcolors_cached, mc, sizeof g->materialcolors_cached);
	g->materialcolors_have_cache = true;
	if (!TieFlightRenderer_UploadToTexture(cmd, g->materialcolors_tex, 16, 45, 1, mc)) {
		Aeron_RequestFatalRendererError("flight material-color upload");
		return false;
	}
	return true;
}

/* Load the configured GLB-mode skybox once for each battle transition. */
static void TieFlightRenderer_RefreshSkybox(TieFlightRenderer* g, AeronCommandBuffer* cmd,
											const TieSnapshot* snap) {
	const uint8_t battle_id = snap->battle_id;
	/* Swap the live world-ambient cube alongside the skybox so PBR
	 * shading and sky pixels stay in sync. The call is cheap when
	 * the battle hasn't changed (own same-battle bail). */
	TieFlightPbr_RefreshForBattle(battle_id);

	if (g->skybox_loaded_battle == (int)battle_id && strcmp(g->sky_mission, snap->mission_name) == 0) {
		/* Already loaded for this battle and mission. */
		return;
	}
	/* Battle or mission changed — release any previous cube. */
	TieFlightRenderer_ReleaseSkybox(g);
	g->skybox_loaded_battle = (int)battle_id;
	snprintf(g->sky_mission, sizeof g->sky_mission, "%s", snap->mission_name);

	/* Remastered mode: the mission's TFTC sky from the cache folder. */
	TieRemasteredSkyChoice choice;
	if (TieRemasteredSky_Find(snap->mission_name, &choice)) {
		TieFlightRenderer_LoadSkybox(g, cmd, TieRemasteredSky_Vfs(), "", choice.path, choice.rotation,
									 choice.intensity, /*fatal=*/false);
		if (g->sky_environment) {
			g->sky_tftc = true;
			TieRemasteredSuns_Load(choice.key);
			Aeron_LogInfo("tie.remastered", "TFTC sky %s for mission %s (rotation %.1f %.1f %.1f, intensity %g)",
						  choice.path, snap->mission_name, (double)choice.rotation[0],
						  (double)choice.rotation[1], (double)choice.rotation[2], (double)choice.intensity);
			return;
		}
		/* It could not be loaded: continue with the original sky. */
	}

	const TieFlightAssetBundle* catalog =
		TieFlightAssetSource_IsRemastered(g->assets) ? g->assets->catalog : NULL;
	if (!catalog)
		return;
	const char* root = TieFlightAssets_ContentPrefix(catalog);
	const char* rel = TieFlightAssets_Skybox(catalog);
	if (!rel)
		return;

	char sky_prefix[1024];
	snprintf(sky_prefix, sizeof sky_prefix, "%s/", root);
	TieFlightRenderer_LoadSkybox(g, cmd, g->assets->vfs, sky_prefix, rel, NULL, 1.0f, /*fatal=*/true);
	if (g->sky_environment)
		Aeron_LogInfo("tie.flight", "skybox loaded: %s/%s (battle=%u)", root, rel, (unsigned)battle_id);
}

/* ===== Per-craft state batching helpers ============================
 * The main flight pass iterates a sorted, frustum-culled list of
 * draw-eligible craft so that:
 *  - Visible craft of the same species draw consecutively → species
 *    VBO/IBO/decal-SSBO bindings change only between species, not
 *    between craft (with the same-species rebind-skip in the loop).
 *  - Off-screen craft are skipped before any per-craft uniform push.
 * Wins are biggest on bandwidth-constrained targets (Switch, PS4)
 * where descriptor-set updates and command-buffer recording dominate.
 * --------------------------------------------------------------- */

/* Shared frustum helpers for classic and scene-model draws. */
void TieFlightRenderer_BuildFrustumPlanes(TieFlightFrustumPlanes* fp, const float view_proj[16]) {
	const float* r0 = &view_proj[0];
	const float* r1 = &view_proj[4];
	const float* r3 = &view_proj[12];
	/* Plane = row3 ± row_k. Inside half-space: dot(plane, p4) ≥ 0. */
	float raw[4][4];
	for (int j = 0; j < 4; ++j)
		raw[0][j] = r3[j] + r0[j]; /* Left */
	for (int j = 0; j < 4; ++j)
		raw[1][j] = r3[j] - r0[j]; /* Right */
	for (int j = 0; j < 4; ++j)
		raw[2][j] = r3[j] + r1[j]; /* Bottom */
	for (int j = 0; j < 4; ++j)
		raw[3][j] = r3[j] - r1[j]; /* Top */
	for (int k = 0; k < 4; ++k) {
		const float nx = raw[k][0], ny = raw[k][1], nz = raw[k][2];
		const float len = sqrtf(nx * nx + ny * ny + nz * nz);
		const float inv = (len > 1e-9f) ? (1.0f / len) : 0.0f;
		fp->p[k][0] = nx * inv;
		fp->p[k][1] = ny * inv;
		fp->p[k][2] = nz * inv;
		fp->p[k][3] = raw[k][3] * inv;
	}
}

/* True when the sphere lies entirely outside at least one side plane.
 * Conservative: false-negatives (cull misses) impossible; false-
 * positives (rendering an off-screen craft) impossible only for the
 * 4 sides — corners can still slip through. Good enough for our use
 * case where ships are roughly sphere-shaped. */
bool TieFlightRenderer_SphereOutsideFrustum(const TieFlightFrustumPlanes* fp, const float center[3],
											float radius) {
	for (int k = 0; k < 4; ++k) {
		const float d =
			fp->p[k][0] * center[0] + fp->p[k][1] * center[1] + fp->p[k][2] * center[2] + fp->p[k][3];
		if (d < -radius)
			return true;
	}
	return false;
}

/* Sort key: ship_idx in high bits, draw-index in low bits. Sorting
 * uint32 ascending groups craft by species. */
int TieFlightRenderer_CmpDrawKey(const void* a, const void* b) {
	const uint32_t ka = *(const uint32_t*)a;
	const uint32_t kb = *(const uint32_t*)b;
	return (ka > kb) - (ka < kb);
}

/* What Remastered mode's hyperspace jump shows in this frame, when there is one. */
static TieHyperspaceJumpPhase TieFlightRenderer_JumpPhase(const TieFlightRenderer* g, const TieSnapshot* snap) {
	return g->hyperspace && TieRemasteredMode_Active() ? (TieHyperspaceJumpPhase)snap->hyperspace.jump_phase
													   : TIE_HYPERSPACE_JUMP_NONE;
}

bool TieFlightRenderer_ShowsJump(const TieFlightRenderer* g) {
	return g && g->hyperspace && TieRemasteredMode_Active();
}

/* ===== Skybox cube selection =====================================
 *
 * Picks the cube map for the current hyperspace phase / backdrop
 * state; the draw itself is the first operation in Aeron's color pass.
 * Returns NULL for the sky-less phases. */
static const AeronPreparedEnvironment* TieFlightRenderer_SelectSkyEnvironment(TieFlightRenderer* g,
																			  const TieSnapshot* curr) {
	/* Per-phase cubemap selection:
	 *   phase 3/5  cockpit-view streak phases — no skybox (engine
	 *              gates rtsvga2_drawstars off here).
	 *   phase 4    external mid-jump — configured GLB skybox.
	 *   phase 6    external arrival — per-battle cube unconditionally.
	 *   any other  per-battle cube, gated on backdrops.draw_enabled.
	 * Remastered mode's jump stretches the sky, and then hides it. */
	const TieHyperspaceJumpPhase jump = TieFlightRenderer_JumpPhase(g, curr);
	if (jump == TIE_HYPERSPACE_JUMP_TUNNEL)
		return NULL;
	if (jump == TIE_HYPERSPACE_JUMP_ENTRY)
		return g->sky_environment;
	if (jump == TIE_HYPERSPACE_JUMP_EXIT)
		return curr->backdrops.draw_enabled ? g->sky_environment : NULL;
	switch (curr->hyperspace.phase) {
		case 3:
		case 5:
			return NULL;
		case 4:
			return g->sky_environment;
		case 6:
			return g->sky_environment;
		default:
			return curr->backdrops.draw_enabled ? g->sky_environment : NULL;
	}
}

/* Scene hooks read `g->frame`, which is valid only during AeronScene_Render. */

/* BEFORE_OPAQUE — early draws of the color pass. In classic mode,
 * where no instances are submitted, this records the classic
 * palette mesh + line passes. The sky cube draws scene-side just
 * before this hook (AeronScene_SetSkyCube, pushed by prep). */
static void TieFlightRenderer_SceneHookBeforeOpaque(AeronCommandBuffer* cmd, AeronRenderPass* pass, int rt_w,
													int rt_h, void* user) {
	TieFlightRenderer* g = (TieFlightRenderer*)user;
	const TieFlightSceneFrame* fr = &g->frame;
	if (!fr->curr || !pass)
		return;

	/* Backdrop planets follow as batched SKY scene billboards, drawn
	 * by the scene right after this hook returns. */

	if (fr->stars_ready) {
		float sky_view_proj[16];
		TieRenderMath_BuildSkyViewProj(&fr->fcam, fr->curr->camera.y_aspect, AeronScene_ViewProj(g->scene),
									   AeronScene_JitteredViewProj(g->scene), sky_view_proj);
		TieFlightStars_DrawInPass(g->stars, cmd, pass, fr->curr, &fr->fcam, sky_view_proj);
	}

	if (fr->hyperspace_tunnel)
		TieFlightHyperspace_DrawTunnel(g->hyperspace, cmd, pass, rt_w, rt_h);

	if (!g->scene_model_backend) {
		TieFlightRenderer_ClassicDrawPass(g, cmd, pass, fr->curr, fr->fcam.view_proj);
		TieFlightRenderer_LinesDrawPass(g, cmd, pass, fr->curr, fr->fcam.view_proj);
	}
}

/* AFTER_OPAQUE — hyperspace streaks over the meshes (billboards moved
 * to the scene's batched OVERLAY stage, drawn just before this hook;
 * their velocity stamping moved into the scene's prepass), before the
 * velocity viz / motion-blur resolve / cockpit tail. */
static void TieFlightRenderer_SceneHookAfterOpaque(AeronCommandBuffer* cmd, AeronRenderPass* pass, int rt_w,
												   int rt_h, void* user) {
	(void)rt_w;
	(void)rt_h;
	TieFlightRenderer* g = (TieFlightRenderer*)user;
	const TieFlightSceneFrame* fr = &g->frame;
	if (!fr->curr || !pass)
		return;

	if (fr->hyperstars_ready) {
		TIE_GPU_MARKER(cmd, "Hyperstars");
		TieFlightHyperstars_DrawInPass(g->hyperstars, cmd, pass, &fr->vp, &fr->fcam);
	}
}

/* AFTER_UPSCALE — cockpit / HUD / PIP overlay, drawn last into the
 * output-resolution HDR target so it stays sharp over the reconstructed
 * scene. Cockpit pipelines target rt_format (HDR), so authored LDR
 * pixels sit in linear HDR alongside the 3D scene: bloom sees the
 * combined frame and bright HUD elements bloom diegetically, and the
 * present-time tonemap applies to cockpit pixels along with the rest
 * of the frame. */
static void TieFlightRenderer_SceneHookAfterUpscale(AeronCommandBuffer* cmd, AeronRenderPass* pass, int rt_w,
													int rt_h, void* user) {
	(void)rt_w;
	(void)rt_h;
	TieFlightRenderer* g = (TieFlightRenderer*)user;
	const TieFlightSceneFrame* fr = &g->frame;
	if (!fr->curr || !pass)
		return;
	/* The hyperspace entry and exit go over the scene and under the HUD: TieFlightRenderer_RenderHyperspace. */
	if (g->cockpit && !fr->hyperspace_warp) {
		TIE_GPU_MARKER(cmd, "Cockpit and flight HUD");
		TieCockpitRenderer_RenderInPass(g->cockpit, cmd, pass, AeronScene_SceneRt(g->scene), g->scene, fr->curr);
	}
}

static bool TieFlightRenderer_PrepareClassicMeshTables(TieFlightRenderer* g, AeronCommandBuffer* cmd,
													   const TieSnapshot* snapshot,
													   const TieFlightObjectState* pip_flight) {
	if (snapshot->flight_count > TIE_MAX_FLIGHT_OBJECTS || snapshot->static_count > TIE_MAX_STATIC_OBJECTS)
		return false;
	const uint16_t object_count =
		snapshot->flight_count + (g->scene_model_backend ? 0 : snapshot->static_count);
	for (uint16_t i = 0; i < object_count; ++i) {
		TieFlightObjectState static_flight;
		const TieFlightObjectState* flight = TieFlightMesh_ClassicObject(snapshot, i, &static_flight);
		if (!flight)
			continue;
		uint16_t species = flight->genus == TIE_GENUS_DEBRIS ? flight->parent_ship_idx : flight->ship_idx;
		const TieFlightSpeciesMesh* mesh =
			species < TIE_FLIGHT_MAX_SPECIES && g->meshes[species].ready ? &g->meshes[species] : NULL;
		TieFlightMesh_BuildclassicMeshTable(mesh, flight, snapshot, TIE_FLIGHT_MESH_TABLE_MAIN,
											&g->classic_mesh_tables.tables[i]);
	}
	g->classic_pip_table_index = object_count;
	TieFlightObjectState empty = { 0 };
	const TieFlightObjectState* flight = pip_flight ? pip_flight : &empty;
	const TieFlightSpeciesMesh* mesh = NULL;
	if (pip_flight && pip_flight->ship_idx < TIE_FLIGHT_MAX_SPECIES && g->meshes[pip_flight->ship_idx].ready)
		mesh = &g->meshes[pip_flight->ship_idx];
	TieFlightMesh_BuildclassicMeshTable(mesh, flight, snapshot, TIE_FLIGHT_MESH_TABLE_PIP,
										&g->classic_mesh_tables.tables[g->classic_pip_table_index]);
	g->classic_mesh_tables.count = object_count + 1;
	return Aeron_UploadBufferDataCmd(cmd, g->classic_mesh_tables.buffer, 0, g->classic_mesh_tables.tables,
									 g->classic_mesh_tables.count * sizeof(TieClassicMeshTable)) != 0;
}

static bool TieFlightRenderer_PreparePip(TieFlightRenderer* g, AeronCommandBuffer* cmd,
										 const TieSnapshot* snap) {
	if (!g || !cmd || !snap || snap->scene_kind != TIE_SCENE_FLIGHT)
		return false;
	g->pip_texture = NULL;
	const TieFlightObjectState* fl = NULL;
	TieFlightObjectState synth_static = { 0 };
	const uint16_t target_slot = snap->cockpit.pip_target_slot;
	if (snap->cockpit.pip_target_present && target_slot >= 0x3800u) {
		const uint16_t static_idx = (uint16_t)(target_slot - 0x3800u);
		for (uint16_t i = 0; i < snap->static_count; ++i) {
			const TieStaticObjectState* so = &snap->statics[i];
			if (so->slot != static_idx)
				continue;
			synth_static.genus = TIE_GENUS_UTILITY;
			synth_static.ship_idx = so->species;
			synth_static.slot = so->slot;
			synth_static.highlight = so->highlight;
			synth_static.component_start = so->component_start;
			synth_static.component_count = so->component_count;
			memcpy(synth_static.world_pos, so->world_pos, sizeof synth_static.world_pos);
			memcpy(synth_static.ori, so->ori, sizeof synth_static.ori);
			fl = &synth_static;
			break;
		}
	} else if (snap->cockpit.pip_target_present) {
		for (uint16_t i = 0; i < snap->flight_count; ++i) {
			if (snap->flights[i].slot == target_slot) {
				fl = &snap->flights[i];
				break;
			}
		}
	}
	if (!TieFlightRenderer_PrepareClassicMeshTables(g, cmd, snap, fl))
		return false;

	/* The modern targeting computer has a picture of its own, and nothing else shows the classic one. */
	if (TieFlightCockpit3d_ModernHud(snap)) {
		TieFlightTargetDisplay_Prepare(g, cmd, snap, fl);
		return true;
	}
	TieFlightTargetDisplay_Clear();

	float h_half = snap->cockpit.pip_fov_h_half_rad;
	float v_half = snap->cockpit.pip_fov_v_half_rad;
	if (h_half <= 0.0f || v_half <= 0.0f) {
		h_half = snap->camera.fov_h_half_rad > 0.0f ? snap->camera.fov_h_half_rad : 0.5586f;
		v_half = snap->camera.fov_v_half_rad > 0.0f ? snap->camera.fov_v_half_rad : 0.3f;
	}

	float cam_pos[3] = { 0.0f, 0.0f, 0.0f };
	float view[16];
	float view_proj[16];
	float proj[16];
	TieRenderMath_Mat4PerspectiveReverseZ(proj, h_half, v_half, 1.0f);
	if (fl) {
		TieRenderMath_BuildPipCamera(cam_pos, view, snap->cockpit.pip_back_step, snap->cockpit.pip_cam_ori);
		TieRenderMath_Mat4Multiply(view_proj, proj, view);
	}

	float clear[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	TieScene2dSrgb_PalToLinearRgb(snap->palette[48], &clear[0], &clear[1], &clear[2]);

	const bool hd_ready = g->scene_model_backend && fl && fl->ship_idx < TIE_FLIGHT_MAX_SPECIES &&
						  g->scene_ships[fl->ship_idx].ready;
	const bool clear_hd = g->scene_model_backend && !snap->cockpit.pip_target_present;
	if (hd_ready || clear_hd) {
		AeronSceneCamera camera = {
				.pos = {cam_pos[0], cam_pos[1], cam_pos[2]},
				.ori = {
						fl ? snap->cockpit.pip_cam_ori[0] : snap->camera.ori[0],
						fl ? snap->cockpit.pip_cam_ori[1] : snap->camera.ori[1],
						fl ? snap->cockpit.pip_cam_ori[2] : snap->camera.ori[2],
						fl ? snap->cockpit.pip_cam_ori[3] : snap->camera.ori[3],
				},
				.h_half_rad = h_half,
				.v_half_rad = v_half,
				.near_z = 1.0f,
				.viewport = {0, 0, TIE_FLIGHT_PIP_W, TIE_FLIGHT_PIP_H},
		};
		if (!AeronScene_Begin(g->pip_scene, &camera))
			return false;
		AeronScene_SetClearColor(g->pip_scene, clear);
		if (!AeronScene_SetMeshSampler(g->pip_scene, g->opt_sampler))
			return false;
		TieFlightPointLightFrame point_frame = { 0 };
		if (fl)
			TieFlightPointLights_Derive(&point_frame, snap, fl->world_pos);
		TieFlightPointLights_Submit(g->pip_scene, &point_frame, false);
		if (!TieFlightPointLights_ConfigureScene(g->pip_scene))
			return false;
		TieFlightPbrPassUniforms pbr;
		TieFlightPbr_BuildPassUniforms(&pbr, TieFlightRenderer_LightDirection(snap), NULL);
		AeronScene_SetFrameUniformData(g->pip_scene, AERON_SHADER_STAGE_FRAGMENT, 1, &pbr, sizeof pbr);
		AeronScene_SetPbrDebugViews(g->pip_scene,
									pbr.debug_isolate_term != 0.0f || pbr.spec_geom_adapt == 0.0f);
		if (fl && !TieFlightRenderer_SceneAddPipInstance(g, g->pip_scene, snap, fl, view_proj, cam_pos))
			return false;
		TieRemasteredBolts_ConfigureScene(g->pip_scene, TIE_FLIGHT_PIP_H);
		if (!AeronScene_Render(g->pip_scene, cmd))
			return false;
		g->pip_texture = AeronScene_ColorTexture(g->pip_scene);
		return g->pip_texture != NULL;
	}

	if (!g->classic_pip_mesh_pipeline || !g->classic_pip_color_rt || !g->classic_pip_depth_rt)
		return false;
	TIE_GPU_PUSH(cmd, "Flight PIP (CMD CRT)");
	AeronRenderPass* pass = Aeron_BeginRenderPass(&(AeronRenderPassDesc) {
		.color_target = g->classic_pip_color_rt,
		.depth_target = g->classic_pip_depth_rt,
		.viewport = { 0, 0, TIE_FLIGHT_PIP_W, TIE_FLIGHT_PIP_H },
		.clear_color = 1,
		.clear_color_rgba = { clear[0], clear[1], clear[2], clear[3] },
		.clear_depth = 1,
		.clear_depth_value = 0.0f,
		.command_buffer = cmd,
	});
	if (!pass) {
		TIE_GPU_POP(cmd);
		return false;
	}
	if (fl && fl->ship_idx < TIE_FLIGHT_MAX_SPECIES && g->meshes[fl->ship_idx].ready) {
		TieFlightRenderer_ClassicDrawSingle(g, cmd, pass, snap, fl, view_proj, TIE_FLIGHT_PIP_W,
											TIE_FLIGHT_PIP_H);
		TieFlightRenderer_LinesDrawSingle(g, cmd, pass, snap, fl, view_proj, TIE_FLIGHT_PIP_W,
										  TIE_FLIGHT_PIP_H);
	}
	Aeron_EndRenderPass(pass);
	TIE_GPU_POP(cmd);
	g->pip_texture = Aeron_RenderTargetGetTexture(g->classic_pip_color_rt);
	return g->pip_texture != NULL;
}

static bool TieFlightRenderer_SpeciesLfdLocationsEqual(const TieSpeciesLfdLocation* left,
													   const TieSpeciesLfdLocation* right) {
	return left->entry == right->entry && left->resource_set == right->resource_set &&
		   left->lfd_file == right->lfd_file;
}

static bool TieFlightRenderer_PrepareDosModel(TieFlightRenderer* g, AeronCommandBuffer* cmd,
											  uint16_t species) {
	uint8_t* bytes = NULL;
	size_t size = 0;
	char error[768];
	if (!TieFlightAssetSource_ReadModel(g->assets, species, &bytes, &size, NULL, error, sizeof error)) {
		Aeron_RequestFatalError("Flight Asset Error", error);
		return false;
	}
	const bool prepared = TieFlightRenderer_EnsureSpeciesMesh(g, cmd, species, bytes, size, false);
	free(bytes);
	if (!prepared && !Aeron_FatalErrorRequested()) {
		snprintf(error, sizeof error,
				 "TIE95 original flight models: ShipModelData conversion failed "
				 "for species %u",
				 species);
		Aeron_RequestFatalError("Flight Asset Error", error);
	}
	return prepared;
}

static bool TieFlightRenderer_PrepareDosGeneration(TieFlightRenderer* g, AeronCommandBuffer* cmd,
												   const TieSnapshot* snapshot) {
	TieSpeciesLfdLocation locations[TIE_SPECIES_COUNT];
	for (uint16_t model_index = 0; model_index < snapshot->required_model_species_count; ++model_index) {
		const uint16_t species = snapshot->required_model_species[model_index];
		TieSpeciesLfdLocation* location = &locations[model_index];
		if (!TieRecoveredData_SpeciesDosModelLocation(species, location)) {
			char error[256];
			snprintf(error, sizeof error,
					 "TIE95 original flight models: required model species %u has no "
					 "loaded ShipModelData source",
					 species);
			Aeron_RequestFatalError("Flight Asset Error", error);
			return false;
		}
		uint16_t owner_species = UINT16_MAX;
		for (uint16_t preceding = 0; preceding < model_index; ++preceding) {
			if (TieFlightRenderer_SpeciesLfdLocationsEqual(location, &locations[preceding])) {
				owner_species = snapshot->required_model_species[preceding];
				break;
			}
		}
		if (owner_species != UINT16_MAX) {
			g->meshes[species] = g->meshes[owner_species];
			g->meshes[species].owns_resources = false;
		} else if (!TieFlightRenderer_PrepareDosModel(g, cmd, species)) {
			return false;
		}
	}
	for (uint16_t species = TIE_SPECIES_PROJECTILE_FIRST; species <= TIE_SPECIES_PROJECTILE_LAST; ++species) {
		size_t size = 0;
		const void* bytes = tie_laser_species_poly(species, &size);
		/* Retail intentionally has no polygon for the space bomb. */
		if (species == TIE_SPECIES_PROJECTILE_SPACE_BOMB && !bytes && size == 0)
			continue;
		if (!bytes || !size || !TieFlightRenderer_EnsureSpeciesMesh(g, cmd, species, bytes, size, true)) {
			char error[256];
			snprintf(error, sizeof error,
					 "TIE95 original flight models: built-in projectile species %u "
					 "is invalid",
					 species);
			Aeron_RequestFatalError("Flight Asset Error", error);
			return false;
		}
	}
	return true;
}

static bool TieFlightRenderer_PrepareSceneGeneration(TieFlightRenderer* g, AeronCommandBuffer* cmd,
													 const TieSnapshot* snapshot) {
	for (uint16_t index = 0; index < snapshot->required_model_species_count; ++index)
		if (!TieFlightRenderer_EnsureSceneSpeciesShip(g, cmd, snapshot->required_model_species[index]))
			return false;
	/* Scene modes source the immutable projectile models from their catalog. */
	for (uint16_t species = TIE_SPECIES_PROJECTILE_FIRST; species <= TIE_SPECIES_PROJECTILE_LAST; ++species)
		if (!TieFlightRenderer_EnsureSceneSpeciesShip(g, cmd, species))
			return false;
	return true;
}

/* Remastered explosions: loads their flipbooks (only while the mode is active) and makes the sprites' shaders now,
 * outside a render pass, so the first explosion does not wait for them. Without flipbooks it does nothing. */
static void TieFlightRenderer_WarmExplosions(TieFlightRenderer* g) {
	if (g->scene && TieRemasteredExplosions_Prepare()) {
		(void)AeronScene_PrepareSprites(g->scene);
		if (TieRemasteredExplosions_TrailRing())
			(void)AeronScene_PrepareParticles(g->scene); /* the particles' shaders, so the first ones do not stall */
		if (TieHullArcs_Prepare())
			(void)AeronScene_PrepareMeshOverlays(g->scene); /* and those of the arcs */
	}
}

static bool TieFlightRenderer_WarmFlightSpecies(TieFlightRenderer* g, AeronCommandBuffer* cmd,
												const TieSnapshot* snapshot) {
	(void)TieFlightRenderer_SceneConsumeReload(g);
	const uint32_t mission_gen = snapshot->mission_load_generation;
	if (mission_gen != g->last_warmed_mission_gen) {
		AeronCommandBufferUploadUsage upload_before = { 0 };
		AeronCommandBufferUploadUsage upload_after = { 0 };
		(void)Aeron_CommandBufferGetUploadUsage(cmd, &upload_before);
		for (uint16_t species = 0; species < TIE_FLIGHT_MAX_SPECIES; ++species) {
			TieFlightRenderer_ReleaseSpeciesMesh(&g->meshes[species]);
			TieFlightRenderer_ReleaseSceneSpeciesShip(g, &g->scene_ships[species]);
		}
		TieRemasteredShips_Release(); /* PrepareRemasteredShips loads those of the new mission */
		TieRemasteredBolts_Release();
		char error[768];
		TieFlightSpriteCache_Reset(g->sprites);
		TieFlightBillboards_ResetExplosions(g->billboards);
		if (!TieFlightSpriteCache_Prepare(g->sprites, cmd, snapshot->required_sprite_species,
										  snapshot->required_sprite_species_count, error, sizeof error)) {
			Aeron_RequestFatalError("Flight Asset Error", error);
			return false;
		}
		TieFlightRenderer_WarmExplosions(g);
		const bool prepared = TieFlightAssetSource_IsTie95(g->assets)
								  ? TieFlightRenderer_PrepareDosGeneration(g, cmd, snapshot)
								  : TieFlightRenderer_PrepareSceneGeneration(g, cmd, snapshot);
		if (!prepared)
			return false;
		(void)Aeron_CommandBufferGetUploadUsage(cmd, &upload_after);
		Aeron_LogInfo("tie.assets", "mission generation %u warmup: %llu staged bytes, %u copies", mission_gen,
					  (unsigned long long)(upload_after.staged_bytes - upload_before.staged_bytes),
					  upload_after.copy_count - upload_before.copy_count);
		g->last_warmed_mission_gen = mission_gen;
	}
	return !Aeron_FatalErrorRequested();
}

/* Called every frame; does work only after Remastered mode was switched.
 * Releases what the mode's features loaded, so each one reloads from the right
 * source: the sky from TFTC or the original one, the 3D cockpit only while the
 * mode is active. A new Remastered feature releases its resources here. */
static void TieFlightRenderer_ApplyRemasteredMode(TieFlightRenderer* g) {
	const unsigned generation = TieRemasteredMode_Generation();
	if (g->remastered_generation == generation)
		return;
	g->remastered_generation = generation;
	TieFlightRenderer_ReleaseSkybox(g); /* RefreshSkybox loads it again */
	g->skybox_loaded_battle = -1;
	g->sky_mission[0] = '\0';
	TieFlightCockpit3d_Release(); /* Prepare loads it again while the mode is active */
	TieRemasteredShips_Release();
	TieRemasteredBolts_Release();
	TieRemasteredEffects_Release(); /* after the cockpit and the ships, which use it */
	TieRemasteredExplosions_Release();
	TieHullArcs_Release();
	TieEngineGlows_Release();
	TieRemasteredDust_Release();
	TieFlightBillboards_ResetExplosions(g->billboards);
	TieFlightRenderer_WarmExplosions(g); /* loads the explosions again while the mode is active */
}

/* Loads the effect pictures, the Remastered ships of the mission's species, their engine glow, and the shots. Each one
 * is tried once per mission, and once more after Remastered mode is switched, so on most frames this does nothing. */
static void TieFlightRenderer_PrepareRemasteredShips(TieFlightRenderer* g, const TieSnapshot* snapshot) {
	if (!g->scene_model_backend || !TieRemasteredMode_Active())
		return;
	if (TieRemasteredEffects_Prepare() && g->scene)
		(void)AeronScene_PrepareMeshOverlays(g->scene); /* so that the first blast mark doesn't stall */
	for (uint16_t index = 0; index < snapshot->required_model_species_count; ++index)
		TieRemasteredShips_Prepare(snapshot->required_model_species[index]);
	TieEngineGlows_Prepare();
	/* The missions don't list the shots (PrepareSceneGeneration loads all of the originals too). */
	for (uint16_t species = TIE_SPECIES_PROJECTILE_FIRST; species <= TIE_SPECIES_PROJECTILE_LAST; ++species)
		TieRemasteredBolts_Prepare(species);
}

bool TieFlightRenderer_PrepareMissionAssets(TieFlightRenderer* g, AeronCommandBuffer* cmd,
											const TieSnapshot* snapshot) {
	if (!g || !cmd || !snapshot)
		return false;
	if (snapshot->scene_kind != TIE_SCENE_FLIGHT_LOADING && snapshot->scene_kind != TIE_SCENE_FLIGHT)
		return true;

	TieFlightRenderer_ApplyRemasteredMode(g);
	TieRemasteredEffects_BeginFrame();
	TieFlightRenderer_RefreshSkybox(g, cmd, snapshot);
	if (Aeron_FatalErrorRequested())
		return false;
	if (!TieFlightRenderer_WarmFlightSpecies(g, cmd, snapshot))
		return false;
	TieFlightRenderer_PrepareRemasteredShips(g, snapshot);
	if (TieRemasteredMode_Active() && !g->hyperspace_tried) {
		g->hyperspace_tried = true;
		g->hyperspace = TieFlightHyperspace_Create(g->rt_format);
	}
	return true;
}

bool TieFlightRenderer_PrepareFrame(TieFlightRenderer* g, AeronCommandBuffer* cmd, const TieSnapshot* prev,
									const TieSnapshot* curr, int32_t delta_us, uint64_t host_time_us,
									bool paused) {
	if (!g || !cmd)
		return false;
	if (!curr || curr->scene_kind != TIE_SCENE_FLIGHT) {
		/* Outside flight: no work, no pass. */
		return true;
	}
	if (!paused && delta_us > 0) /* the Remastered explosion clips' clock: real time, but not while paused */
		g->explosion_clock_us += (uint64_t)(delta_us <= 250000 ? delta_us : 250000);

	/* --- Per-tick uploads (must precede the render pass: copy passes
	 * cannot run inside an active render pass). --- */
	if (!TieFlightRenderer_RefreshMaterialcolors(g, cmd) ||
		!TieFlightRenderer_RefreshPaletteLut(g, cmd, curr->palette)) {
		return false;
	}
	/* The procedural sky has no background primitive: classic fills every
	 * uncovered main-viewport pixel with deepspacecolor (0xFB), then draws
	 * palette-indexed stars over it. Keep the HDR scene clear tied to the
	 * same live palette entry instead of Aeron's generic scene default. */
	float deep_space_clear[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	TieScene2dSrgb_PalToLinearRgb(curr->palette[TIE_FLIGHT_DEEP_SPACE_PALETTE_INDEX], &deep_space_clear[0],
								  &deep_space_clear[1], &deep_space_clear[2]);
	AeronScene_SetClearColor(g->scene, deep_space_clear);

	if (!TieFlightRenderer_PrepareMissionAssets(g, cmd, curr))
		return false;
	if (g->scene_model_backend)
		TieFlightCockpit3d_Prepare(cmd, curr);

	/* Build view-projection + viewport rects. The helper preserves the
	 * captured classic aperture's focal scale while extending the
	 * projection over the full output, and aligns the projection center
	 * with the classic aperture and reticle. The same helper is used by
	 * HD overlays that project world coordinates (e.g. target box).
	 * The scene recomputes the identical view_proj from the camera
	 * scalars below (same transplanted math). */
	TieFlightCamera fcam;
	TieCameraState camera = curr->camera;
	TieFlightCockpit3d_AdjustCamera(curr, &camera);
	const TieHyperspaceJumpPhase jump = TieFlightRenderer_JumpPhase(g, curr);
	const bool in_tunnel = jump == TIE_HYPERSPACE_JUMP_TUNNEL;
	if (jump != TIE_HYPERSPACE_JUMP_NONE)
		TieFlightHyperspace_ShakeCamera(curr, camera.ori);
	TieRenderMath_BuildCamera(&fcam, &camera, g->rt_w, g->rt_h);

	const AeronRectI vp =
		TieFlightPasses_ViewportRect(fcam.flight_vp_x, fcam.flight_vp_y, fcam.flight_vp_w, fcam.flight_vp_h);
	fcam.camera.viewport = vp;

	const float* view_proj = fcam.view_proj;

	/* Post-stack gating. SSAO and motion blur run only in the
	 * full-fidelity HD style — not classic, not XvT. Whether the
	 * scene-side chains actually built is the scene's own concern; a
	 * failed chain degrades to the monolithic pass (SSAO) or no blur
	 * (MB) exactly like the pre-switch pipeline-gate checks did. */
	const bool hd_full = g->scene_model_backend;
	/* The tunnel says nothing about how it moves, so nothing can blur or rebuild it. */
	const bool mb_on = g->mb_quality != MB_OFF && hd_full && !in_tunnel;
	const bool fsr_on = g->fsr_mode != AERON_TEMPORAL_OFF && hd_full && curr->hyperspace.phase == 0;
	const bool ssao_on = g->ssao.ssao_quality != SSAO_OFF && g->ssao.ssao_intensity > 0.0f && hd_full;

	/* Build the previous-frame transform context for velocity. A valid
	 * prev requires the same scene / battle / hyperspace phase —
	 * otherwise the camera teleported or the scene was re-entered and any
	 * velocity would be a garbage smear, so we fall back to
	 * prev == current (zero velocity). */
	TieFlightMotionBlurPrevious mb = { 0 };
	int mb_prev_index[TIE_MAX_FLIGHT_OBJECTS];
	if (mb_on || fsr_on) {
		const bool prev_ok = prev && prev->scene_kind == TIE_SCENE_FLIGHT &&
							 prev->battle_id == curr->battle_id &&
							 prev->hyperspace.phase == curr->hyperspace.phase &&
							 prev->camera.pilotview == curr->camera.pilotview &&
							 prev->camera.target_obj_slot == curr->camera.target_obj_slot &&
							 prev->camera.zoom_active == curr->camera.zoom_active;
		if (prev_ok) {
			TieFlightCamera fcam_prev;
			TieCameraState prev_camera = prev->camera;
			TieFlightCockpit3d_AdjustCamera(prev, &prev_camera);
			if (jump != TIE_HYPERSPACE_JUMP_NONE)
				TieFlightHyperspace_ShakeCamera(prev, prev_camera.ori);
			TieRenderMath_BuildCameraAtOrigin(&fcam_prev, &prev_camera, fcam.origin_world, g->rt_w, g->rt_h);
			memcpy(mb.prev_view_proj, fcam_prev.view_proj, sizeof mb.prev_view_proj);
			/* IDs are unique for ships but absent or shared by projectiles,
			 * explosions, debris, and training gates. Match those classes by
			 * slot, guarded by genus and species to reject slot reuse. */
			for (uint16_t i = 0; i < curr->flight_count; ++i) {
				mb_prev_index[i] = -1;
				const TieFlightObjectState* cf = &curr->flights[i];
				const bool by_slot = (cf->id == 0) || cf->genus == TIE_GENUS_EXPLOSION ||
									 cf->genus == TIE_GENUS_DEBRIS || cf->genus == TIE_GENUS_GATE;
				for (uint16_t j = 0; j < prev->flight_count; ++j) {
					const TieFlightObjectState* pf = &prev->flights[j];
					if (pf->genus != cf->genus || pf->ship_idx != cf->ship_idx)
						continue;
					const bool match = by_slot ? (pf->slot == cf->slot) : (pf->id == cf->id);
					if (match) {
						mb_prev_index[i] = (int)j;
						break;
					}
				}
			}
			mb.prev = prev;
			mb.prev_index = mb_prev_index;
			mb.enabled = true;
		} else {
			/* Prev invalid → prev = current view_proj (zero velocity);
			 * the camera fill then also emits zero. */
			memcpy(mb.prev_view_proj, view_proj, sizeof mb.prev_view_proj);
			mb.enabled = false;
		}
	}
	const bool mb_regen = (mb_on || fsr_on) && mb.enabled && curr->flight_frame != prev->flight_frame;
	if (!mb.enabled || !g->mb_pose_host_valid)
		TieFlightRenderer_MotionBlurResetTiming(g, host_time_us);
	else if (mb_regen)
		TieFlightRenderer_MotionBlurRecordPose(g, host_time_us);

	/* Hyperspace-streak prepare — vertex + index build, copy-pass
	 * uploads. No-op outside hyperspace phases 3 & 5. */
	bool hyperstars_ready = g->hyperstars && jump == TIE_HYPERSPACE_JUMP_NONE &&
							TieFlightHyperstars_Prepare(g->hyperstars, cmd, curr, &fcam);
	bool stars_ready = g->stars && !in_tunnel && !g->sky_tftc && !TieFlightAssetSource_IsRemastered(g->assets) &&
					   TieFlightStars_Prepare(g->stars, cmd, curr, g->starfield_style);

	/* === Scene frame ===================================================
	 *
	 * Latch the camera (the scene rebuilds the same view_proj), forward
	 * the post knobs, set the motion context, register the hooks, and
	 * translate the snapshot into mesh instances. The scene then owns
	 * the whole pass topology: prepass (+ camera velocity fill) → SSAO
	 * → forward color with AO → billboards/hyperstars via hooks → MB
	 * resolve → cockpit tail. */
	TieFlightRenderer_ConfigureTemporal(g, delta_us, fsr_on ? g->fsr_mode : AERON_TEMPORAL_OFF, mb.enabled);
	if (!AeronScene_Begin(g->scene, &fcam.camera))
		return false;
	if (!TieFlightHyperspace_Prepare(g->hyperspace, cmd, g->scene, curr, &fcam, jump))
		return false;
	const TieFlightHyperspaceLight* jump_light = TieFlightHyperspace_Light(g->hyperspace);
	TieFlightCockpit3d_UpdateExposure(g->scene, curr, TieFlightHyperspace_HoldsExposure(g->hyperspace));
	/* The Remastered ships have levels of detail; the original models have none. */
	AeronScene_SetLodMaxError(g->scene, TieRemasteredMode_Active()
											? TIE_FLIGHT_LOD_MAX_ERROR_PX * (float)g->rt_h / 1080.0f
											: 0.0f);
	TieFlightPointLightFrame point_frame = { 0 };
	if (g->scene_model_backend)
		TieFlightPointLights_DerivePrimaryView(&point_frame, curr, curr->camera.world_pos);

	/* The classic and XvT styles intentionally retain their original
	 * unshadowed presentation. Full HD uses the normalized
	 * surface-to-light direction. Scene instances are local to the current
	 * camera origin while cascade snapping retains its absolute position. */
	const float* light_dir = in_tunnel ? jump_light->key_direction : TieFlightRenderer_LightDirection(curr);
	if (hd_full && g->shadows.enabled) {
		const TieFlightShadowSettings* settings = &g->shadows;
		const AeronSceneDirectionalShadowDesc shadow = {
				.enabled = 1,
				.light_dir = {
						light_dir[0],
						light_dir[1],
						light_dir[2],
				},
				.world_origin = { (double)fcam.origin_world[0], (double)fcam.origin_world[1],
								  (double)fcam.origin_world[2] },
				.atlas_size = (uint32_t) settings->atlas_size,
				.cascade_count = (uint32_t) settings->cascade_count,
				.fit_mode = settings->fit_mode,
				.max_distance = settings->max_distance,
				.split_lambda = settings->split_lambda,
				.explicit_splits = settings->explicit_splits,
				.split_positions = {
						settings->split_positions[0],
						settings->split_positions[1],
						settings->split_positions[2],
				},
				.light_angular_radius_degrees = settings->light_angular_radius_degrees,
				.max_filter_radius = settings->max_filter_radius,
				.pcss_min_filter_radius = settings->pcss_min_filter_radius,
				.normal_bias_texels = settings->normal_bias_texels,
				.depth_bias_texels = settings->depth_bias_texels,
				.transition_fraction = settings->transition_fraction,
				.distance_fade_fraction = settings->distance_fade_fraction,
				.debug_cascades = settings->debug_cascades,
				.receiver_local_near_distance = settings->receiver_local_near_distance_m * AERON_OPT_UNITS_PER_METER,
		};
		AeronScene_SetDirectionalShadow(g->scene, &shadow);
	}

	/* Sky: phase/backdrop selection stays game-side; Aeron draws it first in
	 * the color pass. Intensity 1.0 = the old exposure 1.0. NULL = no sky. */
	const AeronPreparedEnvironment* sky = TieFlightRenderer_SelectSkyEnvironment(g, curr);
	AeronScene_SetSkyEnvironment(g->scene, sky);
	if (sky && g->sky_tftc)
		TieRemasteredSuns_Submit(g->scene, fcam.camera.pos, (double)g->explosion_clock_us * 1.0e-6);

	/* Normalize the retained snapshot displacement to OpenXWA's 32 ms
	 * reference frame so a configured shutter has the same exposure at every
	 * unlocked update rate. */
	const bool mb_allow = !paused || g->mb_pause_keep_blur;
	const float mb_shutter = mb_allow ? TieFlightRenderer_MotionBlurLogicalFrameShutter(g) : 0.0f;
	AeronScenePostDesc post = {
		.ssao_quality = ssao_on ? (g->ssao.ssao_quality == SSAO_LOW ? 1 : 2) : 0,
		.ssao_method = g->ssao.ssao_method,
		.ssao_intensity = g->ssao.ssao_intensity,
		.ssao_power = g->ssao.ssao_power,
		.ssao_radius_view = g->ssao.ssao_radius_view,
		.ssao_bias_view = g->ssao.ssao_bias_view,
		.ssao_direct = g->ssao.ssao_direct,
		.ssao_debug_viz = g->ssao.ssao_debug_viz,
		.ssao_min_screen_frac = g->ssao.ssao_min_screen_frac,
		.ssao_max_screen_frac = g->ssao.ssao_max_screen_frac,
		.ssao_sample_jitter = g->ssao.ssao_sample_jitter,
		.mb_quality = mb_on ? (g->mb_quality == MB_HIGH ? 2 : 1) : 0,
		.mb_shutter = mb_shutter,
		.mb_camera_blur = g->mb_camera_blur,
		.mb_velocity_viz = g->mb_velocity_viz,
	};
	AeronScene_SetPost(g->scene, &post);

	/* Regenerate velocity only on host ticks where the flight sim
	 * actually advanced — the snapshot is emitted every host tick, but
	 * the sim advances on its own time-gated cadence, so consecutive
	 * host-tick snapshots are often identical (→ zero pos delta). On
	 * duplicate ticks the scene HOLDS its velocity buffer; regenerating
	 * would stamp a spurious zero and drop the blur on that frame. An
	 * invalid prev (scene re-entry) invalidates the held velocity
	 * outright (NULL prev_view_proj). */
	AeronScene_SetMotionContext(g->scene, mb.enabled ? mb.prev_view_proj : NULL, /*prev_ori=*/NULL, mb_regen);

	/* Atlas sampler tracks the render style (XvT = point-sampled). */
	if (!AeronScene_SetMeshSampler(g->scene, g->opt_sampler))
		return false;
	/* Hook context + registration (idempotent). */
	g->frame.curr = curr;
	g->frame.fcam = fcam;
	g->frame.vp = vp;
	g->frame.stars_ready = stars_ready;
	g->frame.hyperstars_ready = hyperstars_ready;
	g->frame.hyperspace_tunnel = in_tunnel;
	g->frame.hyperspace_warp = TieFlightHyperspace_Warps(g->hyperspace);
	g->frame.hd_full = hd_full;
	g->frame.ssao_on = ssao_on;
	AeronScene_SetPassHook(g->scene, AERON_SCENE_HOOK_BEFORE_OPAQUE, TieFlightRenderer_SceneHookBeforeOpaque,
						   g);
	AeronScene_SetPassHook(g->scene, AERON_SCENE_HOOK_AFTER_OPAQUE, TieFlightRenderer_SceneHookAfterOpaque,
						   g);
	AeronScene_SetPassHook(g->scene, AERON_SCENE_HOOK_AFTER_UPSCALE, TieFlightRenderer_SceneHookAfterUpscale,
						   g);

	/* Backdrop planets and billboard sprites are submitted in every render
	 * style through the scene's SKY and OVERLAY stages. */
	const TieFlightLegacyRenderConvention legacy_render = curr->legacy_render_convention;
	/* The Remastered sky already paints the planets, so the original
	 * backdrop sprites stay hidden while it is in use. */
	if (g->backdrop && !g->sky_tftc && !in_tunnel)
		TieFlightBackdrop_Submit(g->backdrop, g->scene, cmd, curr, &fcam, legacy_render);
	if (g->billboards)
		TieFlightBillboards_Submit(g->billboards, g->scene, cmd, curr, &fcam, mb.enabled ? &mb : NULL,
								   legacy_render, g->explosion_clock_us);
	TieRemasteredDust_Submit(g->scene, curr, &fcam);

	TieFlightPbrAoParams frame_ao = {
		.intensity = ssao_on ? g->ssao.ssao_intensity : 0.0f,
		.power = g->ssao.ssao_power,
		.direct = g->ssao.ssao_direct,
	};
	TieFlightPbrPassUniforms frame_pbr;
	TieFlightPbr_BuildPassUniforms(&frame_pbr, light_dir, &frame_ao);
	if (jump_light)
		TieFlightRenderer_AddJumpLight(g->scene, &frame_pbr, jump_light);
	/* The tunnel lights the ship from all around. */
	if (!in_tunnel)
		TieFlightRenderer_AddCameraFill(&frame_pbr, curr);
	/* Before the ships, whose engine glows could fill the scene's 256 lights. */
	if (g->scene_model_backend && !in_tunnel)
		TieFlightRenderer_AddHeadlight(g->scene, frame_pbr.sun_color, curr);

	/* Snapshot → mesh instances (HD only; classic geometry draws via
	 * the BEFORE_OPAQUE hook instead). */
	TieRemasteredEffects_SetScene(g->scene);
	TieHullMarks_Update(curr);
	TieFlightRenderer_SceneSubmit(g, curr, view_proj, fcam.camera.pos, &mb);
	if (g->scene_model_backend)
		TieFlightCockpit3d_Submit(g->scene, curr, fsr_on && mb.enabled ? prev : NULL, &fcam.camera,
								  (double)g->explosion_clock_us * 1.0e-6, g->frame.hyperspace_warp);
	TieFlightPointLights_Submit(g->scene, &point_frame, true);
	if (g->billboards && g->scene_model_backend)
		TieFlightBillboards_AddLights(g->billboards, g->scene, fcam.origin_world,
									  TieFlightCockpit3d_Active(curr) ? fcam.camera.pos : NULL);
	if (!TieFlightPointLights_ConfigureScene(g->scene))
		return false;
	AeronScene_SetFrameUniformData(g->scene, AERON_SHADER_STAGE_FRAGMENT, 1, &frame_pbr, sizeof frame_pbr);
	AeronScene_SetPbrDebugViews(g->scene,
								frame_pbr.debug_isolate_term != 0.0f || frame_pbr.spec_geom_adapt == 0.0f);
	return TieFlightRenderer_PreparePip(g, cmd, curr);
}

/* What stays in place while the scene stretches: at least 5 m around the eye, as in OpenXWA, and the whole cockpit. */
#define HYPERSPACE_KEEP_M 5.0f

/* The hyperspace entry or exit over the finished scene, and then the HUD, which would stretch too if it were under it. */
static bool TieFlightRenderer_RenderHyperspace(TieFlightRenderer* g, AeronCommandBuffer* cmd, const TieSnapshot* snap) {
	const float keep = fmaxf(HYPERSPACE_KEEP_M * AERON_OPT_UNITS_PER_METER, TieFlightCockpit3d_ExtentUnits(snap));
	AeronRenderTarget* target = TieFlightHyperspace_RenderWarp(g->hyperspace, cmd, g->scene,
															   TieFlightRenderer_SelectSkyEnvironment(g, snap), keep);
	if (!target)
		return false;
	g->scene_rt = target;
	if (!g->cockpit)
		return true;
	AeronRenderPass* pass = Aeron_BeginRenderPass(&(AeronRenderPassDesc) {
		.color_target = target,
		.viewport = { 0, 0, g->rt_w, g->rt_h },
		.command_buffer = cmd,
		.debug_label = "Cockpit and flight HUD",
	});
	if (!pass)
		return false;
	TieCockpitRenderer_RenderInPass(g->cockpit, cmd, pass, target, g->scene, snap);
	Aeron_EndRenderPass(pass);
	return true;
}

bool TieFlightRenderer_RenderFrame(TieFlightRenderer* g, AeronCommandBuffer* cmd) {
	if (!g || !cmd || !g->frame.curr)
		return false;
	const TieSnapshot* curr = g->frame.curr;
	TieRemasteredBolts_ConfigureScene(g->scene, g->rt_h);
	TIE_GPU_PUSH(cmd, "Flight scene (HDR)");
	bool ok = AeronScene_Render(g->scene, cmd) != 0;
	TIE_GPU_POP(cmd);
	if (!ok) {
		g->frame.curr = NULL;
		return false;
	}
	TieFlightPointLights_CaptureSceneStats(g->scene);

	/* Scene RT for bloom + present: the scene's mb_rt when the motion-
	 * blur resolve ran this frame, its color RT otherwise. */
	g->scene_rt = AeronScene_SceneRt(g->scene);
	if (g->frame.hyperspace_warp && !TieFlightRenderer_RenderHyperspace(g, cmd, curr)) {
		g->frame.curr = NULL;
		return false;
	}
	g->frame.curr = NULL; /* hooks must not outlive the snapshot */

	/* === Bloom (operates on the scene RT → bloom chain) ===
	 * Internal sequence of small render passes on the bloom-chain
	 * mips. Computes the message-bar scissor along the way and
	 * caches the bar_y_uv on the TieFlightRenderer instance for the present
	 * pass to consume. Bloom runs only in the full-fidelity HD style —
	 * the classic and XvT styles are post-free. */
	return !g->frame.hd_full || TieFlightRenderer_ApplyBloom(g, cmd, curr);
}
