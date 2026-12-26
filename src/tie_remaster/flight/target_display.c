#include "tie_remaster/flight/target_display.h"

#include "aeron/aeron.h"
#include "aeron/asset/opt_model.h"
#include "aeron/log.h"
#include "aeron/scene/particles.h"
#include "aeron/scene/present.h"
#include "aeron/scene/scene3d.h"
#include "aeron/scene/sprites.h"
#include "tie_remaster/flight/billboards.h"
#include "tie_remaster/flight/pbr.h"
#include "tie_remaster/flight/point_lights.h"
#include "tie_remaster/flight/remastered_bolts.h"
#include "tie_remaster/flight/remastered_explosions.h"
#include "tie_remaster/flight/render_math.h"
#include "tie_remaster/flight/renderer_internal.h"
#include "tie_runtime/snapshot/snapshot.h"

#include <math.h>
#include <string.h>

/* The picture's size on the 640 x 480 HUD that TFTC's screen shows, before the HUD scale: OpenXWA renders it at that
 * size times the smaller of the output's height over 600 and width over 800 (hud_layout.c). */
#define PICTURE_W 140.0f
#define PICTURE_H 114.0f

/* How much wider OpenXWA's targeting computer sees than TIE's: its projection scale against the one that TIE's
 * camera distance is made for, at the same size of the target in the picture. In TIE's high resolution modes the
 * classic picture is 1.25 times larger for the same camera. */
#define VIEW_SCALE 1.116f
#define VIEW_HIRES_SCALE 1.25f

/* The light from the camera: OpenXWA's classic sun (XwaRemaster_ClassicLightIlluminance) and ambient light at its
 * fixed exposure (EV100 15), in the units of this renderer, which presents at exposure 1. */
#define CAMERA_LIGHT (0.663f * 3.14159265f)
#define AMBIENT_LIGHT 0.0336f

/* TFTC-C's Dynamic_Cockpit.cfg: wireframe_IFF_color_0 to 5 by the target's side, and wireframe_luminance_vector with
 * wireframe_contrast. sRGB values. An object without a side gets the colour of side 2 (OpenXWA's otherColor). */
static const float kSideColors[6][3] = {
	{ 0.1f, 0.7f, 0.1f }, { 0.5f, 0.1f, 0.1f }, { 0.1f, 0.1f, 0.5f },
	{ 0.3f, 0.2f, 0.1f }, { 0.3f, 0.1f, 0.1f }, { 0.5f, 0.1f, 0.5f },
};
static const float kOtherColor[3] = { 0.1f, 0.1f, 0.5f };
#define LUMINANCE { 0.33f, 0.5f, 0.16f, 3.0f }

static struct {
	AeronScene3D* scene;
	AeronScenePresentChain* present;
	AeronRenderTarget* present_rt; /* the tonemapped image */
	AeronRenderTarget* edge_rt;    /* the picture */
	AeronShader *edge_vs, *edge_fs;
	AeronGraphicsPipeline* edge_pipeline;
	AeronSampler* sampler;
	int width, height;
	AeronSampleCount samples;
	bool failed; /* don't try again with this size */
	bool has_picture;
	TieTargetPicture picture;
} s_display;

bool TieFlightTargetDisplay_Visible(const TieSnapshot* snap) {
	if (!snap || snap->scene_kind != TIE_SCENE_FLIGHT || snap->flight_screen != TIE_FLIGHT_SCREEN_NORMAL ||
		snap->replay_pod.active || snap->hyperspace.phase != 0)
		return false;
	const TieHudState* hud = &snap->hud;
	return hud->target_obj_slot != 0xFFFFu && (hud->working_subsystems & 1u) && !hud->training.active &&
		   hud->hull_max > 0 && hud->hull_damage < hud->hull_max;
}

static void DestroyTargets(void) {
	if (s_display.edge_rt)
		Aeron_DestroyRenderTarget(s_display.edge_rt);
	if (s_display.present_rt)
		Aeron_DestroyRenderTarget(s_display.present_rt);
	if (s_display.scene)
		AeronScene_Destroy(s_display.scene);
	s_display.edge_rt = NULL;
	s_display.present_rt = NULL;
	s_display.scene = NULL;
}

/* The shaders, the pipeline and the sampler, which don't depend on the size. */
static bool EnsurePipeline(void) {
	if (!s_display.present)
		s_display.present = AeronScenePresentChain_Create(AERON_TEXTURE_FORMAT_RGBA16_FLOAT);
	if (!s_display.sampler)
		s_display.sampler = Aeron_CreateSampler(&(AeronSamplerDesc) {
			.min_filter = AERON_FILTER_LINEAR,
			.mag_filter = AERON_FILTER_LINEAR,
			.address_u = AERON_ADDRESS_CLAMP_TO_EDGE,
			.address_v = AERON_ADDRESS_CLAMP_TO_EDGE,
		});
	if (!s_display.edge_vs)
		s_display.edge_vs = Aeron_CreateShader(
			&(AeronShaderDesc) { .name = "fullscreen.vert", .stage = AERON_SHADER_STAGE_VERTEX });
	if (!s_display.edge_fs)
		s_display.edge_fs = Aeron_CreateShader(&(AeronShaderDesc) {
			.name = "target_display_edges.frag",
			.stage = AERON_SHADER_STAGE_FRAGMENT,
			.sampler_count = 1,
			.uniform_buffer_count = 1,
		});
	if (!s_display.present || !s_display.sampler || !s_display.edge_vs || !s_display.edge_fs)
		return false;
	if (!s_display.edge_pipeline) {
		const AeronColorTargetStateDesc target = { .format = AERON_TEXTURE_FORMAT_RGBA16_FLOAT };
		s_display.edge_pipeline = Aeron_CreateGraphicsPipeline(&(AeronGraphicsPipelineDesc) {
			.vertex_shader = s_display.edge_vs,
			.fragment_shader = s_display.edge_fs,
			.primitive_type = AERON_PRIMITIVE_TRIANGLES,
			.cull_mode = AERON_CULL_NONE,
			.depth = { .depth_test = 0, .depth_write = 0, .compare = AERON_COMPARE_ALWAYS },
			.color_target_count = 1,
			.color_targets = &target,
		});
	}
	return s_display.edge_pipeline != NULL;
}

static AeronRenderTarget* CreateTarget(int width, int height, const char* name) {
	return Aeron_CreateRenderTarget(&(AeronRenderTargetDesc) {
		.width = width,
		.height = height,
		.format = AERON_TEXTURE_FORMAT_RGBA16_FLOAT,
		.debug_name = name,
	});
}

static bool EnsureTargets(int width, int height, AeronSampleCount samples) {
	if (s_display.width == width && s_display.height == height && s_display.samples == samples &&
		(s_display.scene || s_display.failed))
		return !s_display.failed;
	DestroyTargets();
	s_display.width = width;
	s_display.height = height;
	s_display.samples = samples;
	s_display.scene = AeronScene_Create(&(AeronScene3DDesc) {
		.rt_width = width,
		.rt_height = height,
		.color_format = AERON_TEXTURE_FORMAT_RGBA16_FLOAT,
		.with_normal_rt = 0,
		.sample_count = samples,
		.temporal_mode = AERON_TEMPORAL_OFF,
		.view_space_to_meters = AERON_OPT_METERS_PER_UNIT,
	});
	s_display.present_rt = CreateTarget(width, height, "target display image");
	s_display.edge_rt = CreateTarget(width, height, "target display edges");
	s_display.failed = !EnsurePipeline() || !s_display.scene || !s_display.present_rt || !s_display.edge_rt;
	if (s_display.failed) {
		DestroyTargets();
		Aeron_LogWarn("tie.cockpit3d", "cannot create the targeting computer's picture (%dx%d); it stays empty",
					  width, height);
		return false;
	}
	/* The explosions' shaders now, and not at the first explosion that the picture shows. */
	if (TieRemasteredExplosions_Pool()) {
		(void)AeronScene_PrepareSprites(s_display.scene);
		if (TieRemasteredExplosions_TrailRing())
			(void)AeronScene_PrepareParticles(s_display.scene);
	}
	return true;
}

/* The camera of the picture. */
typedef struct DisplayCamera {
	AeronSceneCamera scene;
	float rows[9]; /* its axes: right, down, forward */
	float tan_h, tan_v;
	float view_proj[16];
} DisplayCamera;

/* TIE's camera of the targeting computer, with OpenXWA's field of view. False when the engine didn't set one. */
static bool BuildCamera(const TieSnapshot* snap, int width, int height, DisplayCamera* out) {
	const TieCockpitState* cockpit = &snap->cockpit;
	if (cockpit->pip_fov_h_half_rad <= 0.0f || cockpit->pip_fov_v_half_rad <= 0.0f || cockpit->pip_w == 0 ||
		cockpit->pip_h == 0)
		return false;
	const float classic_h = tanf(cockpit->pip_fov_h_half_rad), classic_v = tanf(cockpit->pip_fov_v_half_rad);
	/* The height of a classic pixel over its width. */
	const float pixel = (classic_v / (float)cockpit->pip_h) / (classic_h / (float)cockpit->pip_w);
	const float resolution = snap->classic_w > 320 ? VIEW_HIRES_SCALE : 1.0f;
	out->tan_v = classic_v * VIEW_SCALE / (pixel * resolution);
	out->tan_h = out->tan_v * 100.0f / 82.0f;

	memset(&out->scene, 0, sizeof out->scene);
	float view[16], proj[16];
	TieRenderMath_BuildPipCamera(out->scene.pos, view, cockpit->pip_back_step, cockpit->pip_cam_ori);
	memcpy(out->scene.ori, cockpit->pip_cam_ori, sizeof out->scene.ori);
	out->scene.h_half_rad = atanf(out->tan_h);
	out->scene.v_half_rad = atanf(out->tan_v);
	out->scene.near_z = 1.0f;
	out->scene.viewport = (AeronRectI) { 0, 0, width, height };
	TieRenderMath_Mat4PerspectiveReverseZ(proj, out->scene.h_half_rad, out->scene.v_half_rad, out->scene.near_z);
	TieRenderMath_Mat4Multiply(out->view_proj, proj, view);
	TieRenderMath_QuaternionToMat3(cockpit->pip_cam_ori, out->rows);
	return true;
}

static bool IsShot(const TieFlightObjectState* object) {
	return object->genus == TIE_GENUS_PROJECTILE_PLAYER || object->genus == TIE_GENUS_PROJECTILE_NPC;
}

/* The scene's light: the sun at the camera, so that the visible side is never dark, and a weak ambient light. */
static void SetLight(const DisplayCamera* camera) {
	const float direction[3] = { -camera->rows[6], -camera->rows[7], -camera->rows[8] };
	TieFlightPbrPassUniforms pbr;
	TieFlightPbr_BuildPassUniforms(&pbr, direction, NULL);
	float* ambient[6] = { pbr.amb_pos_x, pbr.amb_neg_x, pbr.amb_pos_y, pbr.amb_neg_y, pbr.amb_pos_z, pbr.amb_neg_z };
	for (int c = 0; c < 3; ++c) {
		pbr.sun_color[c] = CAMERA_LIGHT;
		for (int side = 0; side < 6; ++side)
			ambient[side][c] = AMBIENT_LIGHT;
	}
	AeronScene_SetFrameUniformData(s_display.scene, AERON_SHADER_STAGE_FRAGMENT, 1, &pbr, sizeof pbr);
	AeronScene_SetPbrDebugViews(s_display.scene, pbr.debug_isolate_term != 0.0f || pbr.spec_geom_adapt == 0.0f);
}

/* Draws the target, the shots and the explosions, with the target at the scene's origin. */
static bool RenderScene(TieFlightRenderer* g, AeronCommandBuffer* cmd, const TieSnapshot* snap,
						const TieFlightObjectState* target, const DisplayCamera* camera) {
	static const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	AeronScene3D* scene = s_display.scene;
	if (!AeronScene_Begin(scene, &camera->scene))
		return false;
	AeronScene_SetClearColor(scene, clear);
	if (!AeronScene_SetMeshSampler(scene, g->opt_sampler))
		return false;

	if (IsShot(target))
		TieFlightRenderer_SceneAddShot(g, scene, target, target->world_pos, camera->view_proj, camera->scene.pos,
									   s_display.width, s_display.height);
	else if (!TieFlightRenderer_SceneAddPipInstance(g, scene, snap, target, camera->view_proj, camera->scene.pos))
		return false;
	/* Only the shots of the target and of the player, as OpenXWA (hud_cmd.c). */
	const uint16_t player = snap->camera.target_obj_slot;
	for (uint16_t i = 0; i < snap->flight_count; ++i) {
		const TieFlightObjectState* shot = &snap->flights[i];
		if (shot != target && IsShot(shot) && (shot->source_slot == snap->hud.target_obj_slot || shot->source_slot == player))
			TieFlightRenderer_SceneAddShot(g, scene, shot, target->world_pos, camera->view_proj, camera->scene.pos,
										   s_display.width, s_display.height);
	}
	if (g->billboards)
		TieFlightBillboards_SubmitTarget(g->billboards, scene, target->world_pos, camera->scene.pos, camera->rows);

	static TieFlightPointLightFrame lights;
	TieFlightPointLights_DeriveTarget(&lights, snap, target->world_pos, snap->hud.target_obj_slot, player);
	TieFlightPointLights_Submit(scene, &lights, false);
	if (g->billboards)
		TieFlightBillboards_AddLights(g->billboards, scene, target->world_pos, /*cockpit_eye=*/NULL);
	if (!TieFlightPointLights_ConfigureScene(scene))
		return false;
	SetLight(camera);
	TieRemasteredBolts_ConfigureScene(scene, s_display.height);
	return AeronScene_Render(scene, cmd) != 0;
}

/* Tonemaps the scene, as the main view is, and then draws its edges. */
static bool RenderPicture(AeronCommandBuffer* cmd, const float side_color[3]) {
	const int width = s_display.width, height = s_display.height;
	static const float tint[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	AeronRenderPass* pass = Aeron_BeginRenderPass(&(AeronRenderPassDesc) {
		.color_target = s_display.present_rt,
		.clear_color = 1,
		.command_buffer = cmd,
		.debug_label = "target display tonemap",
	});
	if (!pass)
		return false;
	AeronScenePresentChain_Draw(s_display.present, pass,
								Aeron_RenderTargetGetTexture(AeronScene_SceneRt(s_display.scene)), s_display.sampler,
								/*bloom_tex=*/NULL, 0.0f, /*exposure=*/1.0f, /*exposure_tex=*/NULL, width, height,
								/*bar_y_uv=*/1.0f, tint, /*src_coverage=*/1, /*mesh=*/NULL, /*source_uv=*/NULL);
	Aeron_EndRenderPass(pass);

	const struct {
		float edge_color[4];
		float luminance[4];
		float size[4];
	} uniform = {
		{ side_color[0], side_color[1], side_color[2], 1.0f },
		LUMINANCE,
		{ (float)width, (float)height, 1.0f / (float)width, 1.0f / (float)height },
	};
	pass = Aeron_BeginRenderPass(&(AeronRenderPassDesc) {
		.color_target = s_display.edge_rt,
		.clear_color = 1,
		.command_buffer = cmd,
		.debug_label = "target display edges",
	});
	if (!pass)
		return false;
	Aeron_SetViewport(pass, &(AeronRectI) { 0, 0, width, height });
	Aeron_BindGraphicsPipeline(pass, s_display.edge_pipeline);
	Aeron_BindTextureSampler(pass, AERON_SHADER_STAGE_FRAGMENT, 0, Aeron_RenderTargetGetTexture(s_display.present_rt),
							 s_display.sampler);
	Aeron_BindUniformData(pass, AERON_SHADER_STAGE_FRAGMENT, 0, &uniform, (uint32_t)sizeof uniform);
	Aeron_Draw(pass, 3, 0);
	Aeron_EndRenderPass(pass);
	return true;
}

void TieFlightTargetDisplay_Clear(void) {
	memset(&s_display.picture, 0, sizeof s_display.picture);
	s_display.has_picture = false;
}

void TieFlightTargetDisplay_Prepare(TieFlightRenderer* g, AeronCommandBuffer* cmd, const TieSnapshot* snap,
									const TieFlightObjectState* target) {
	TieFlightTargetDisplay_Clear();
	if (!g || !cmd || !target || !g->scene_model_backend || !TieFlightTargetDisplay_Visible(snap) ||
		snap->hud.target_obj_slot != snap->cockpit.pip_target_slot)
		return;
	/* A craft that is blowing up leaves the display empty (hud_cmd.c). */
	const bool craft = target->genus <= TIE_GENUS_PLATFORM;
	if (target->genus == TIE_GENUS_EXPLOSION || (craft && (target->flags & TIE_FOBJ_DESTROYED)))
		return;
	if (target->ship_idx >= TIE_FLIGHT_MAX_SPECIES || !g->scene_ships[target->ship_idx].ready ||
		g->scene_ships[target->ship_idx].mesh->index_count == 0)
		return;

	const float scale = fminf((float)g->rt_h / 600.0f, (float)g->rt_w / 800.0f);
	const int width = (int)lroundf(PICTURE_W * scale), height = (int)lroundf(PICTURE_H * scale);
	DisplayCamera camera;
	if (width < 16 || height < 16 || !BuildCamera(snap, width, height, &camera) ||
		!EnsureTargets(width, height, g->requested_sample_count))
		return;
	/* A static object has no side of its own. */
	const bool has_side = snap->hud.target_obj_slot < 0x3800u && target->side < 6;
	if (!RenderScene(g, cmd, snap, target, &camera) ||
		!RenderPicture(cmd, has_side ? kSideColors[target->side] : kOtherColor))
		return;
	s_display.picture.texture = Aeron_RenderTargetGetTexture(s_display.edge_rt);
	s_display.has_picture = s_display.picture.texture != NULL;

	/* The marker of the selected component. */
	if (snap->hud.target_subsystem_box_engine_ok && snap->hud.target_obj_slot < 32) {
		float d[3], eye[3];
		for (int i = 0; i < 3; ++i)
			d[i] = (float)snap->hud.target_subsystem_offset[i] - camera.scene.pos[i];
		for (int r = 0; r < 3; ++r)
			eye[r] = camera.rows[r * 3] * d[0] + camera.rows[r * 3 + 1] * d[1] + camera.rows[r * 3 + 2] * d[2];
		if (eye[2] > 1.0f) {
			s_display.picture.has_marker = true;
			s_display.picture.marker_x = 0.5f + 0.5f * eye[0] / (eye[2] * camera.tan_h);
			s_display.picture.marker_y = 0.5f + 0.5f * eye[1] / (eye[2] * camera.tan_v);
		}
	}
}

bool TieFlightTargetDisplay_Picture(TieTargetPicture* out) {
	if (!out || !s_display.has_picture)
		return false;
	*out = s_display.picture;
	return true;
}

void TieFlightTargetDisplay_Release(void) {
	DestroyTargets();
	if (s_display.edge_pipeline)
		Aeron_DestroyGraphicsPipeline(s_display.edge_pipeline);
	if (s_display.edge_fs)
		Aeron_DestroyShader(s_display.edge_fs);
	if (s_display.edge_vs)
		Aeron_DestroyShader(s_display.edge_vs);
	if (s_display.sampler)
		Aeron_DestroySampler(s_display.sampler);
	if (s_display.present)
		AeronScenePresentChain_Destroy(s_display.present);
	memset(&s_display, 0, sizeof s_display);
}
