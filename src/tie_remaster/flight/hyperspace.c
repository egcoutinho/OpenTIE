#include "tie_remaster/flight/hyperspace.h"

#include "aeron/aeron.h"
#include "aeron/asset/opt_model.h"
#include "aeron/log.h"
#include "aeron/scene/environment.h"
#include "tie_remaster/flight/render_math.h"
#include "tie_runtime/hooks/hyperspace_jump.h"
#include "tie_runtime/snapshot/snapshot.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The values are OpenXWA's (resources/remaster/config.yaml: hyperspace_tunnel, hyperspace_jump, hyperspace_camera).
 * Its colours are in units of the classic white, which is 1 here. */

#define TICKS_PER_SECOND 236.0f
#define ENTRY_SECONDS ((float)TIE_HYPERSPACE_ENTRY_TICKS / TICKS_PER_SECOND)
#define EXIT_SECONDS ((float)TIE_HYPERSPACE_EXIT_TICKS / TICKS_PER_SECOND)

/* The tunnel. */
#define TUNNEL_TRAVEL_SPEED 13.0f
#define TUNNEL_ROTATION_SPEED -2.3f
#define TUNNEL_NOISE_SCALE 0.5f
#define TUNNEL_BRIGHTNESS 0.6f
#define TUNNEL_HIGHLIGHT_STRENGTH 3.0f
#define TUNNEL_FOCAL_LENGTH 0.9f
#define TUNNEL_TWIST 0.1f
#define TUNNEL_CAP_RADIUS 0.001f
#define TUNNEL_CAP_FALLOFF 30.0f
#define TUNNEL_ENTRY_BRIGHTNESS 2.0f /* how much brighter it starts and ends */
#define TUNNEL_SETTLE_SECONDS 0.15f
#define TUNNEL_EXIT_SECONDS 0.25f /* it brightens again before the exit */
static const float k_tunnel_dark[3] = { 0.0f, 0.0f, 0.0f };
static const float k_tunnel_body[3] = { 0.0f, 0.0f, 1.0f };
static const float k_tunnel_highlight[3] = { 0.05f, 0.24f, 0.99f };
static const float k_tunnel_cap[3] = { 0.09f, 0.28f, 1.0f };
/* Its light on the cockpit and the ship. */
#define TUNNEL_LIGHT_AMBIENT 0.7f
#define TUNNEL_LIGHT_ROUGHNESS 1.0f
#define TUNNEL_LIGHT_KEY 0.377f

/* The streaks. */
#define STREAK_COUNT 65536u
#define STREAK_BRIGHTNESS 0.4f
#define STREAK_WHITEOUT_BRIGHTNESS 24.0f
#define STREAK_BRIGHTNESS_RANGE 100.0f
#define STREAK_WIDTH_PX 0.9f
#define STREAK_WIDTH_FROM_BRIGHTNESS 0.0f
#define STREAK_WIDTH_VARIATION 1.3f
#define STREAK_HEAD_WIDENING 1.15f
#define STREAK_RADIAL_WIDENING 0.3f
#define STREAK_TAIL_TAPER 0.35f
#define STREAK_HEAD_TAPER 0.15f
#define STREAK_TAPER_VARIATION 0.5f
#define STREAK_GLOW_STRENGTH 0.25f
#define STREAK_GLOW_WIDTH 4.0f
#define STREAK_TAIL_BRIGHTNESS 0.35f
#define STREAK_STRETCH_SCALE 0.8f
#define STREAK_FADE_IN_SECONDS 0.4f
#define STREAK_FADE_OUT_SECONDS 0.3f
#define STREAK_NEAR 0.02f /* the near plane, in the units of the stars' distances (1 to 6) */
static const float k_streak_tail_color[3] = { 0.11f, 0.24f, 1.0f };
static const float k_streak_tint[3] = { 0.122f, 0.3544f, 1.0f };
#define STREAK_LIGHT_STRENGTH 0.5f
#define STREAK_LIGHT_START 0.1f
#define STREAK_LIGHT_CURVE 2.0f

/* The entry ends with a fade from white to the tunnel, and the exit starts with a fade from the tunnel to white. */
#define WHITE_FADE_SECONDS 0.15f
#define WHITE_PEAK_SECONDS (ENTRY_SECONDS - WHITE_FADE_SECONDS)

/* The scene that stretches. */
#define WARP_END_SECONDS 2.0f
#define WARP_CURVE 3.0f
#define WARP_DISTANCE_M 10000.0f
#define WARP_SKY_ZOOM 8.0f
#define WARP_SMEAR 1.0f
#define WARP_SKY_HIGHLIGHTS 2.0f
#define WARP_REVEAL_SOFTNESS 1.0f
#define WARP_TAPS 24.0f
#define WARP_SKY_TAPS 8
#define WARP_SKY_PASSES 3
/* The exit takes the sky from its cube while it is at half its size or smaller, and then more and more from the scene.
 * This is the logarithm of that size. */
#define WARP_CUBE_LOG_ZOOM 0.6931472f

/* The camera in the tunnel. */
#define SHAKE_DEGREES 0.05f
#define SHAKE_SPEED 0.3f
#define SHAKE_FULL_SECONDS 0.055f /* 1% of XWA's tunnel */
/* The jolt when the ship comes out: the camera swings like a struck spring. */
#define JOLT_DEGREES 0.3f
#define JOLT_DELAY 0.15f
#define JOLT_SECONDS 0.2f
#define JOLT_HZ 5.0f
#define JOLT_FADE_START 0.7f
#define JOLT_FADE_END 1.0f

/* The cube with the light of the tunnel's walls. Metal can't write to one face of a cube, so the faces are made side by
 * side in a flat texture, and copied. */
enum { WALLS_FACE = 32, WALLS_WIDTH = WALLS_FACE * 6 };

#define TWO_PI 6.28318531f

/* How the ship lies in the picture: its axes as the camera sees them (x right, y down, z forward), and the lens. */
typedef struct HyperspaceView {
	float right[3], up[3], forward[3];
	float lens[4]; /* the tangents of half the field of view, and the offsets of the centre */
} HyperspaceView;

/* Mirrors HyperspacePS (hyperspace_tunnel_field.hlsli). */
typedef struct TunnelUniform {
	float view[4];
	float projection[4];
	float motion[4];
	float appearance[4];
	float geometry[4];
	float tunnel_right[4];
	float tunnel_up[4];
	float tunnel_forward[4];
	float dark_color[4];
	float body_color[4];
	float highlight_color[4];
	float cap_color[4];
} TunnelUniform;
_Static_assert(sizeof(TunnelUniform) == 192, "must match the shader");

/* Mirrors HyperspaceEnvironmentCS (hyperspace_environment.comp.hlsl). */
typedef struct WallsUniform {
	float roughness;
	float _pad[3];
} WallsUniform;
_Static_assert(sizeof(WallsUniform) == 16, "must match the shader");

/* Mirrors HyperspaceStreakVS (hyperspace_streak.vert.hlsl). */
typedef struct StreakUniform {
	float view[4];
	float projection[4];
	float ship_right[4];
	float ship_up[4];
	float ship_forward[4];
	float motion[4];
	float appearance[4];
	float tint[4];
	float variation[4];
	float taper[4];
	float vanishing[4];
	float glow[4];
	uint32_t config[4];
} StreakUniform;
_Static_assert(sizeof(StreakUniform) == 208, "must match the shader");

/* Mirrors HyperspaceStreakPS (hyperspace_streak.frag.hlsl). */
typedef struct StreakPixelUniform {
	float glow[4];
	float vanishing[4];
	float tail_color[4];
} StreakPixelUniform;
_Static_assert(sizeof(StreakPixelUniform) == 48, "must match the shader");

/* Mirrors HyperspaceWarpSky (hyperspace_warp_sky.frag.hlsl). */
typedef struct WarpSkyUniform {
	float size[4];
	float vanishing[4];
	float reveal[4];
	float zoom[4];
	float sky[4];
	float projection[4];
	float cube[4];
	float cube_level[4];
	float sky_rows[3][4];
	float overlay_rows[3][4];
} WarpSkyUniform;
_Static_assert(sizeof(WarpSkyUniform) == 224, "must match the shader");

/* Mirrors HyperspaceWarp (hyperspace_warp.frag.hlsl). */
typedef struct WarpUniform {
	float size[4];
	float projection[4];
	float forward[4];
	float vanishing[4];
	float motion[4];
	float reveal[4];
	float config[4];
	float render[4];
	float screens[4];
} WarpUniform;
_Static_assert(sizeof(WarpUniform) == 144, "must match the shader");

struct TieFlightHyperspace {
	AeronTextureFormat rt_format;
	AeronShader* fullscreen_vs;
	AeronShader* tunnel_fs;
	AeronShader* streak_vs;
	AeronShader* streak_fs;
	AeronShader* warp_sky_fs;
	AeronShader* warp_fs;
	/* The tunnel in the scene's own pass, with its sample count. */
	AeronGraphicsPipeline* tunnel_pipeline;
	AeronSampleCount tunnel_samples;
	/* The entry and the exit: the streaks and the tunnel's fade go into a layer, the sky is stretched on its own, and the composite
	 * puts them together with the scene. */
	AeronGraphicsPipeline* layer_streak_pipeline;
	AeronGraphicsPipeline* layer_tunnel_pipeline;
	AeronGraphicsPipeline* warp_sky_pipeline;
	AeronGraphicsPipeline* warp_pipeline;
	AeronRenderTarget* layer_rt;  /* at the size the scene is drawn */
	AeronRenderTarget* sky_rt[2]; /* at half of the output size */
	AeronRenderTarget* warp_rt;	  /* at the output size */
	AeronComputePipeline* walls_pipeline;
	AeronTexture* walls_atlas;
	AeronTexture* walls_cube;
	AeronSampler* linear_sampler;
	AeronSampler* point_sampler;

	/* This frame, from Prepare. */
	TieHyperspaceJumpPhase phase;
	bool holds_exposure;
	bool draws_tunnel;
	bool draws_streaks;
	float warp_progress; /* 0 to 1 */
	bool arrives;		 /* the exit: the scene comes in from ahead */
	int render_w, render_h;
	HyperspaceView view;
	float eye[9]; /* the rows are the camera's right, down and forward */
	TunnelUniform tunnel;
	StreakUniform streak;
	StreakPixelUniform streak_pixel;
	TieFlightHyperspaceLight light;
};

/* ----- Resources ----- */

static AeronShader* Hyperspace_Shader(const char* name, AeronShaderStage stage, uint32_t samplers, uint32_t uniforms) {
	return Aeron_CreateShader(&(AeronShaderDesc) {
		.name = name, .stage = stage, .sampler_count = samplers, .uniform_buffer_count = uniforms });
}

static AeronSampler* Hyperspace_Sampler(AeronFilter filter) {
	return Aeron_CreateSampler(&(AeronSamplerDesc) {
		.min_filter = filter,
		.mag_filter = filter,
		.mip_filter = filter,
		.address_u = AERON_ADDRESS_CLAMP_TO_EDGE,
		.address_v = AERON_ADDRESS_CLAMP_TO_EDGE,
		.address_w = AERON_ADDRESS_CLAMP_TO_EDGE,
	});
}

static const AeronBlendStateDesc k_blend_add = {
	.enabled = 1,
	.src_color = AERON_BLEND_ONE,
	.dst_color = AERON_BLEND_ONE,
	.color_op = AERON_BLEND_OP_ADD,
	.src_alpha = AERON_BLEND_ZERO,
	.dst_alpha = AERON_BLEND_ONE,
	.alpha_op = AERON_BLEND_OP_ADD,
};
static const AeronBlendStateDesc k_blend_over = {
	.enabled = 1,
	.src_color = AERON_BLEND_ONE,
	.dst_color = AERON_BLEND_ONE_MINUS_SRC_ALPHA,
	.color_op = AERON_BLEND_OP_ADD,
	.src_alpha = AERON_BLEND_ONE,
	.dst_alpha = AERON_BLEND_ONE_MINUS_SRC_ALPHA,
	.alpha_op = AERON_BLEND_OP_ADD,
};

/* The shaders make their own vertices, and nothing tests the depth. `in_scene`: for the scene's pass, which has one. */
static AeronGraphicsPipeline* Hyperspace_Pipeline(AeronShader* vs, AeronShader* fs, const AeronBlendStateDesc* blend,
												  AeronTextureFormat format, bool in_scene, AeronSampleCount samples) {
	AeronColorTargetStateDesc target = { .format = format };
	if (blend)
		target.blend = *blend;
	return Aeron_CreateGraphicsPipeline(&(AeronGraphicsPipelineDesc) {
		.vertex_shader = vs,
		.fragment_shader = fs,
		.primitive_type = AERON_PRIMITIVE_TRIANGLES,
		.cull_mode = AERON_CULL_NONE,
		.depth_format = in_scene ? AERON_TEXTURE_FORMAT_D32_FLOAT : AERON_TEXTURE_FORMAT_UNKNOWN,
		.depth = { .depth_test = 0, .depth_write = 0, .compare = AERON_COMPARE_ALWAYS },
		.color_target_count = 1,
		.color_targets = &target,
		.sample_count = samples,
	});
}

TieFlightHyperspace* TieFlightHyperspace_Create(AeronTextureFormat rt_format) {
	TieFlightHyperspace* h = calloc(1, sizeof *h);
	if (!h)
		return NULL;
	const AeronTextureFormat hdr = AERON_TEXTURE_FORMAT_RGBA16_FLOAT; /* with alpha, which the scene's may not have */
	h->rt_format = rt_format;
	h->fullscreen_vs = Hyperspace_Shader("hyperspace_tunnel.vert", AERON_SHADER_STAGE_VERTEX, 0, 0);
	h->tunnel_fs = Hyperspace_Shader("hyperspace_tunnel.frag", AERON_SHADER_STAGE_FRAGMENT, 0, 1);
	h->streak_vs = Hyperspace_Shader("hyperspace_streak.vert", AERON_SHADER_STAGE_VERTEX, 0, 1);
	h->streak_fs = Hyperspace_Shader("hyperspace_streak.frag", AERON_SHADER_STAGE_FRAGMENT, 0, 1);
	h->warp_sky_fs = Hyperspace_Shader("hyperspace_warp_sky.frag", AERON_SHADER_STAGE_FRAGMENT, 4, 1);
	h->warp_fs = Hyperspace_Shader("hyperspace_warp.frag", AERON_SHADER_STAGE_FRAGMENT, 5, 1);
	if (h->fullscreen_vs && h->tunnel_fs && h->streak_vs && h->streak_fs && h->warp_sky_fs && h->warp_fs) {
		const AeronSampleCount one = AERON_SAMPLE_COUNT_1;
		h->layer_streak_pipeline = Hyperspace_Pipeline(h->streak_vs, h->streak_fs, &k_blend_add, hdr, false, one);
		h->layer_tunnel_pipeline = Hyperspace_Pipeline(h->fullscreen_vs, h->tunnel_fs, &k_blend_over, hdr, false, one);
		h->warp_sky_pipeline = Hyperspace_Pipeline(h->fullscreen_vs, h->warp_sky_fs, NULL, hdr, false, one);
		h->warp_pipeline = Hyperspace_Pipeline(h->fullscreen_vs, h->warp_fs, NULL, rt_format, false, one);
	}
	h->walls_pipeline = Aeron_CreateComputePipeline(&(AeronComputePipelineDesc) {
		.name = "hyperspace_environment.comp",
		.readwrite_storage_texture_count = 1,
		.uniform_buffer_count = 2,
		.thread_count_x = 8,
		.thread_count_y = 8,
		.thread_count_z = 1,
	});
	h->walls_atlas = Aeron_CreateTexture(&(AeronTextureDesc) {
		.width = WALLS_WIDTH,
		.height = WALLS_FACE,
		.format = hdr,
		.usage = AERON_TEXTURE_USAGE_COMPUTE_STORAGE_WRITE | AERON_TEXTURE_USAGE_TRANSFER_SRC,
		.debug_name = "flight.hyperspace.walls_atlas",
	});
	h->walls_cube = Aeron_CreateTexture(&(AeronTextureDesc) {
		.width = WALLS_FACE,
		.height = WALLS_FACE,
		.format = hdr,
		.usage = AERON_TEXTURE_USAGE_SAMPLED | AERON_TEXTURE_USAGE_TRANSFER_DST,
		.cube = 1,
		.debug_name = "flight.hyperspace.walls",
	});
	h->linear_sampler = Hyperspace_Sampler(AERON_FILTER_LINEAR);
	h->point_sampler = Hyperspace_Sampler(AERON_FILTER_NEAREST);
	if (!h->layer_streak_pipeline || !h->layer_tunnel_pipeline || !h->warp_sky_pipeline || !h->warp_pipeline ||
		!h->walls_pipeline || !h->walls_atlas || !h->walls_cube || !h->linear_sampler || !h->point_sampler) {
		Aeron_LogError("tie.flight", "hyperspace: GPU resource creation failed; the original jump plays");
		TieFlightHyperspace_Destroy(h);
		return NULL;
	}
	return h;
}

void TieFlightHyperspace_Destroy(TieFlightHyperspace* h) {
	if (!h)
		return;
	AeronGraphicsPipeline* const pipelines[] = { h->tunnel_pipeline, h->layer_streak_pipeline, h->layer_tunnel_pipeline,
												 h->warp_sky_pipeline, h->warp_pipeline };
	for (size_t i = 0; i < sizeof pipelines / sizeof *pipelines; ++i)
		if (pipelines[i])
			Aeron_DestroyGraphicsPipeline(pipelines[i]);
	AeronRenderTarget* const targets[] = { h->layer_rt, h->sky_rt[0], h->sky_rt[1], h->warp_rt };
	for (size_t i = 0; i < sizeof targets / sizeof *targets; ++i)
		if (targets[i])
			Aeron_DestroyRenderTarget(targets[i]);
	AeronShader* const shaders[] = { h->fullscreen_vs, h->tunnel_fs, h->streak_vs,
									 h->streak_fs, h->warp_sky_fs, h->warp_fs };
	for (size_t i = 0; i < sizeof shaders / sizeof *shaders; ++i)
		if (shaders[i])
			Aeron_DestroyShader(shaders[i]);
	if (h->walls_pipeline)
		Aeron_DestroyComputePipeline(h->walls_pipeline);
	if (h->walls_atlas)
		Aeron_DestroyTexture(h->walls_atlas);
	if (h->walls_cube)
		Aeron_DestroyTexture(h->walls_cube);
	if (h->linear_sampler)
		Aeron_DestroySampler(h->linear_sampler);
	if (h->point_sampler)
		Aeron_DestroySampler(h->point_sampler);
	free(h);
}

/* Makes the target, and makes it again when its size changes. */
static bool Hyperspace_Target(AeronRenderTarget** target, int width, int height, AeronTextureFormat format,
							  const char* name) {
	if (*target) {
		const AeronTexture* texture = Aeron_RenderTargetGetTexture(*target);
		if (texture && Aeron_TextureGetWidth(texture) == width && Aeron_TextureGetHeight(texture) == height)
			return true;
		Aeron_DestroyRenderTarget(*target);
	}
	*target = Aeron_CreateRenderTarget(
		&(AeronRenderTargetDesc) { .width = width, .height = height, .format = format, .debug_name = name });
	return *target != NULL;
}

/* ----- Curves ----- */

static float Hyperspace_Clamp01(float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); }

static float Hyperspace_Smoothstep(float from, float to, float x) {
	const float t = Hyperspace_Clamp01((x - from) / (to - from));
	return t * t * (3.0f - 2.0f * t);
}

/* From 0 at the start to 1 at the end, as a power of the time. */
static float Hyperspace_Ramp(float start, float end, float curve, float seconds) {
	return powf(Hyperspace_Clamp01((seconds - start) / (end - start)), curve);
}

/* ----- The camera ----- */

static uint32_t Hyperspace_Hash(uint32_t x) {
	x ^= x >> 16;
	x *= 0x7feb352du;
	x ^= x >> 15;
	x *= 0x846ca68bu;
	x ^= x >> 16;
	return x;
}

/* Each mission has its own stars and its own shake, and so has the exit. */
static uint32_t Hyperspace_Seed(const TieSnapshot* snap) {
	const uint32_t seed = (snap->mission_load_generation + 1u) * 0x9e3779b1u;
	return snap->hyperspace.jump_phase == TIE_HYPERSPACE_JUMP_EXIT ? seed ^ 0x85ebca6bu : seed;
}

/* A fast tremble, up to about 1 on each axis: pitch, yaw and roll. Each has two waves. */
static void Hyperspace_Tremble(float seconds, uint32_t seed, float out[3]) {
	static const float frequency[3][2] = { { 7.3f, 11.9f }, { 6.1f, 13.7f }, { 4.3f, 9.1f } };
	static const float weight[3] = { 1.0f, 1.0f, 0.5f };
	for (uint32_t axis = 0; axis < 3; ++axis) {
		float wave[2];
		for (uint32_t i = 0; i < 2; ++i) {
			const float phase = (float)(Hyperspace_Hash(seed + 2u * axis + i) >> 8) / 16777216.0f;
			wave[i] = sinf(TWO_PI * (frequency[axis][i] * seconds + phase));
		}
		out[axis] = weight[axis] * (0.6f * wave[0] + 0.4f * wave[1]);
	}
}

/* The angles of the jolt, in radians. The camera is kicked mostly down and swings until it settles, with a small tremble
 * that lasts longer. */
static void Hyperspace_Jolt(float seconds, uint32_t seed, float out[3]) {
	const float since = seconds - JOLT_DELAY;
	if (since <= 0.0f)
		return;
	const float amplitude =
		JOLT_DEGREES * TWO_PI / 360.0f * (1.0f - Hyperspace_Smoothstep(JOLT_FADE_START, JOLT_FADE_END, seconds));
	/* The swing's first peak, so that it reaches JOLT_DEGREES. */
	const float speed = TWO_PI * JOLT_HZ;
	const float peak_at = atanf(speed * JOLT_SECONDS) / speed;
	const float peak = expf(-peak_at / JOLT_SECONDS) * sinf(speed * peak_at);
	const float kick = amplitude * expf(-since / JOLT_SECONDS) / peak;
	const float swing = speed * since;
	const float yaw_side = (seed & 2u) ? 1.0f : -1.0f;
	const float roll_side = (seed & 1u) ? 1.0f : -1.0f;
	/* The tremble starts within 50 ms, so that the camera doesn't jump. */
	const float shiver = 0.3f * amplitude * Hyperspace_Clamp01(since / 0.05f) * expf(-since / (2.0f * JOLT_SECONDS));
	float tremble[3];
	Hyperspace_Tremble(seconds, seed, tremble);
	out[0] = kick * sinf(swing) + shiver * tremble[0];
	out[1] = kick * 0.2f * yaw_side * sinf(swing * 0.9f) + shiver * tremble[1];
	out[2] = kick * 0.35f * roll_side * sinf(swing * 1.1f) + shiver * tremble[2];
}

void TieFlightHyperspace_ShakeCamera(const TieSnapshot* snap, float ori[4]) {
	const float seconds = (float)snap->hyperspace.jump_ticks / TICKS_PER_SECOND;
	const uint32_t seed = Hyperspace_Seed(snap);
	float turn[3] = { 0.0f, 0.0f, 0.0f }; /* pitch, yaw and roll */
	if (snap->hyperspace.jump_phase == TIE_HYPERSPACE_JUMP_TUNNEL) {
		const float amplitude = SHAKE_DEGREES * TWO_PI / 360.0f * Hyperspace_Clamp01(seconds / SHAKE_FULL_SECONDS);
		Hyperspace_Tremble(seconds * SHAKE_SPEED, seed, turn);
		for (int axis = 0; axis < 3; ++axis)
			turn[axis] *= amplitude;
	} else if (snap->hyperspace.jump_phase == TIE_HYPERSPACE_JUMP_EXIT) {
		Hyperspace_Jolt(seconds, seed, turn);
	} else {
		return;
	}
	/* `ori` takes the world to the camera, so the turn goes on its left. The turn is so small (under 0.4 degrees) that
	 * the order of the three axes doesn't matter. A positive pitch looks down, a positive yaw to the right. */
	const float x = 0.5f * turn[0], y = -0.5f * turn[1], z = -0.5f * turn[2];
	const float a[4] = { ori[0], ori[1], ori[2], ori[3] };
	float q[4] = {
		a[0] - x * a[1] - y * a[2] - z * a[3],
		a[1] + x * a[0] + y * a[3] - z * a[2],
		a[2] - x * a[3] + y * a[0] + z * a[1],
		a[3] + x * a[2] - y * a[1] + z * a[0],
	};
	const float length = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
	for (int i = 0; i < 4; ++i)
		ori[i] = q[i] / length;
}

/* ----- What to draw ----- */

/* The player's craft. In the outside view the camera doesn't name it. */
static const TieFlightObjectState* Hyperspace_PlayerCraft(const TieSnapshot* snap) {
	const TieFlightObjectState* seen = NULL;
	for (uint16_t i = 0; i < snap->flight_count; ++i) {
		if (snap->flights[i].flags & TIE_FOBJ_HYPER)
			return &snap->flights[i];
		if (snap->flights[i].slot == snap->camera.target_obj_slot)
			seen = &snap->flights[i];
	}
	return seen;
}

static void Hyperspace_BuildView(HyperspaceView* view, const TieSnapshot* snap, const TieFlightCamera* camera,
								 const float eye[9]) {
	*view = (HyperspaceView) {
		.right = { 1.0f, 0.0f, 0.0f },
		.up = { 0.0f, -1.0f, 0.0f },
		.forward = { 0.0f, 0.0f, 1.0f },
		.lens = { tanf(camera->h_half_rad), tanf(camera->v_half_rad), camera->proj_x_offset, camera->proj_y_offset },
	};
	const TieFlightObjectState* craft = Hyperspace_PlayerCraft(snap);
	if (!craft)
		return;
	float axes[9]; /* the columns are right, forward and up */
	TieRenderMath_QuaternionToMat3(craft->ori, axes);
	for (int row = 0; row < 3; ++row) {
		const float* e = eye + row * 3;
		view->right[row] = e[0] * axes[0] + e[1] * axes[3] + e[2] * axes[6];
		view->forward[row] = e[0] * axes[1] + e[1] * axes[4] + e[2] * axes[7];
		view->up[row] = e[0] * axes[2] + e[1] * axes[5] + e[2] * axes[8];
	}
}

static void Hyperspace_SetTunnel(TieFlightHyperspace* h, float seconds, float opacity, float boost) {
	h->tunnel = (TunnelUniform) {
		.view = { (float)h->render_w, (float)h->render_h },
		.motion = { seconds, TUNNEL_TRAVEL_SPEED, TUNNEL_ROTATION_SPEED, TUNNEL_NOISE_SCALE },
		.appearance = { TUNNEL_BRIGHTNESS * boost, TUNNEL_HIGHLIGHT_STRENGTH, opacity },
		.geometry = { TUNNEL_FOCAL_LENGTH, TUNNEL_TWIST, TUNNEL_CAP_RADIUS, TUNNEL_CAP_FALLOFF },
	};
	TunnelUniform* u = &h->tunnel;
	memcpy(u->projection, h->view.lens, sizeof u->projection);
	memcpy(u->tunnel_right, h->view.right, sizeof h->view.right);
	memcpy(u->tunnel_up, h->view.up, sizeof h->view.up);
	memcpy(u->tunnel_forward, h->view.forward, sizeof h->view.forward);
	memcpy(u->dark_color, k_tunnel_dark, sizeof k_tunnel_dark);
	memcpy(u->body_color, k_tunnel_body, sizeof k_tunnel_body);
	memcpy(u->highlight_color, k_tunnel_highlight, sizeof k_tunnel_highlight);
	memcpy(u->cap_color, k_tunnel_cap, sizeof k_tunnel_cap);
}

/* The point that the streaks come from, in pixels (xy): where the ship's axis meets the picture. z is `widening`, which
 * fades out when the camera looks sideways, and w is 1 / half the height. */
static void Hyperspace_VanishingPoint(const HyperspaceView* view, float widening, int w, int h, float out[4]) {
	const float sign = view->forward[2] >= 0.0f ? 1.0f : -1.0f;
	const float z = fabsf(view->forward[2]);
	out[0] = 0.5f * (float)w;
	out[1] = 0.5f * (float)h;
	if (z > 1.0e-3f) {
		const float x = sign * view->forward[0] / (z * view->lens[0]) + view->lens[2];
		const float y = view->lens[3] - sign * view->forward[1] / (z * view->lens[1]);
		out[0] = (x * 0.5f + 0.5f) * (float)w;
		out[1] = (0.5f - y * 0.5f) * (float)h;
	}
	out[2] = widening * Hyperspace_Clamp01((z - 0.05f) / 0.25f);
	out[3] = 2.0f / (float)h;
}

/* `seconds` is the moment of the entry; the exit runs through them backward. */
static void Hyperspace_SetStreaks(TieFlightHyperspace* h, float seconds, float fade, uint32_t seed) {
	/* The heads rush off, gently at first and violently at the end. The tails stay on the stars until near the end. */
	const float head_travel = STREAK_STRETCH_SCALE * 0.025f * (expf(1.95f * seconds) - 1.0f);
	const float tail_share = 0.35f * Hyperspace_Smoothstep(1.6f, WHITE_PEAK_SECONDS, seconds);
	const float visible_share = 0.25f + 0.75f * Hyperspace_Smoothstep(0.8f, 2.0f, seconds);
	const float white = Hyperspace_Smoothstep(1.3f, WHITE_PEAK_SECONDS, seconds);
	const float whiteout = white * white;
	const float tint = Hyperspace_Smoothstep(1.0f, WHITE_PEAK_SECONDS, seconds);
	const float intensity = STREAK_BRIGHTNESS * (1.0f + (STREAK_WHITEOUT_BRIGHTNESS - 1.0f) * whiteout) * fade;

	h->streak = (StreakUniform) {
		.view = { (float)h->render_w, (float)h->render_h, (float)h->render_h / 1080.0f, STREAK_NEAR },
		.motion = { head_travel, tail_share, visible_share, 1.0f + whiteout },
		.appearance = { intensity, tint, STREAK_WIDTH_PX, STREAK_HEAD_WIDENING },
		.variation = { STREAK_BRIGHTNESS_RANGE, STREAK_WIDTH_FROM_BRIGHTNESS, STREAK_WIDTH_VARIATION,
					   STREAK_TAPER_VARIATION },
		.taper = { STREAK_TAIL_TAPER, STREAK_HEAD_TAPER },
		.glow = { STREAK_GLOW_STRENGTH, STREAK_GLOW_WIDTH },
		.config = { STREAK_COUNT, seed },
	};
	StreakUniform* u = &h->streak;
	memcpy(u->projection, h->view.lens, sizeof u->projection);
	memcpy(u->ship_right, h->view.right, sizeof h->view.right);
	memcpy(u->ship_up, h->view.up, sizeof h->view.up);
	memcpy(u->ship_forward, h->view.forward, sizeof h->view.forward);
	/* In the exit the heads stay on the stars, and the tails come in to them. */
	u->ship_forward[3] = h->arrives ? head_travel : 0.0f;
	memcpy(u->tint, k_streak_tint, sizeof k_streak_tint);
	Hyperspace_VanishingPoint(&h->view, STREAK_RADIAL_WIDENING, h->render_w, h->render_h, u->vanishing);

	h->streak_pixel = (StreakPixelUniform) {
		.glow = { STREAK_GLOW_STRENGTH, STREAK_GLOW_WIDTH, STREAK_TAIL_BRIGHTNESS, STREAK_HEAD_WIDENING },
	};
	memcpy(h->streak_pixel.vanishing, u->vanishing, sizeof u->vanishing);
	memcpy(h->streak_pixel.tail_color, k_streak_tail_color, sizeof k_streak_tail_color);
}

static void Hyperspace_AddAmbient(TieFlightHyperspace* h, const float color[3], float strength) {
	for (int c = 0; c < 3; ++c)
		h->light.ambient[c] += color[c] * strength;
}

/* `boost` is already in the cube, through the tunnel's uniform. */
static bool Hyperspace_LightTunnel(TieFlightHyperspace* h, AeronCommandBuffer* cmd, const float eye[9], float boost) {
	AeronComputePass* pass = Aeron_BeginComputePass(&(AeronComputePassDesc) {
		.command_buffer = cmd,
		.write_textures = &(AeronComputeTextureBinding) { .texture = h->walls_atlas },
		.write_texture_count = 1,
		.debug_label = "Hyperspace walls light",
	});
	if (!pass)
		return false;
	const WallsUniform walls = { .roughness = TUNNEL_LIGHT_ROUGHNESS };
	Aeron_BindComputePipeline(pass, h->walls_pipeline);
	Aeron_BindComputeUniformData(pass, 0, &h->tunnel, sizeof h->tunnel);
	Aeron_BindComputeUniformData(pass, 1, &walls, sizeof walls);
	Aeron_DispatchCompute(pass, WALLS_WIDTH / 8, WALLS_FACE / 8, 1);
	Aeron_EndComputePass(pass);
	for (uint32_t face = 0; face < 6; ++face)
		if (!Aeron_CopyTextureCmd(cmd, &(AeronTextureCopyDesc) {
										   .source = h->walls_atlas,
										   .source_x = face * WALLS_FACE,
										   .destination = h->walls_cube,
										   .destination_layer = face,
										   .width = WALLS_FACE,
										   .height = WALLS_FACE,
									   }))
			return false;

	/* The cube's axes are the ship's: right, up and forward. */
	const float* const axes[3] = { h->view.right, h->view.up, h->view.forward };
	float world[3][3];
	for (int axis = 0; axis < 3; ++axis)
		for (int c = 0; c < 3; ++c)
			world[axis][c] = eye[c] * axes[axis][0] + eye[3 + c] * axes[axis][1] + eye[6 + c] * axes[axis][2];
	h->light.in_tunnel = true;
	h->light.walls = (AeronScenePbrEnvironment) {
		.diffuse = h->walls_cube,
		.sampler = h->linear_sampler,
		.diffuse_strength = TUNNEL_LIGHT_AMBIENT,
	};
	memcpy(h->light.walls.world_to_local, world, sizeof world);
	memcpy(h->light.key_direction, world[2], sizeof world[2]);
	for (int c = 0; c < 3; ++c)
		h->light.key_color[c] =
			k_tunnel_cap[c] * TUNNEL_BRIGHTNESS * TUNNEL_HIGHLIGHT_STRENGTH * TUNNEL_LIGHT_KEY * boost;
	return true;
}

/* The stretched scene, the streaks and the fading tunnel. `seconds` is the moment of the entry. */
static void Hyperspace_PrepareWarp(TieFlightHyperspace* h, float seconds, float opacity, float tunnel_seconds, float fade,
								   uint32_t seed) {
	h->holds_exposure = true;
	h->warp_progress = Hyperspace_Ramp(0.0f, WARP_END_SECONDS, WARP_CURVE, seconds);
	if (opacity > 0.0f) {
		h->draws_tunnel = true;
		Hyperspace_SetTunnel(h, tunnel_seconds, opacity, TUNNEL_ENTRY_BRIGHTNESS);
		Hyperspace_AddAmbient(h, k_tunnel_cap,
							  TUNNEL_BRIGHTNESS * TUNNEL_HIGHLIGHT_STRENGTH * TUNNEL_LIGHT_AMBIENT * opacity *
								  TUNNEL_ENTRY_BRIGHTNESS);
	}
	if (fade > 0.0f) {
		h->draws_streaks = true;
		Hyperspace_SetStreaks(h, seconds, fade, seed);
		Hyperspace_AddAmbient(h, k_streak_tint,
							  STREAK_LIGHT_STRENGTH * fade *
								  Hyperspace_Ramp(STREAK_LIGHT_START, WHITE_PEAK_SECONDS, STREAK_LIGHT_CURVE, seconds));
	}
}

static void Hyperspace_PrepareEntry(TieFlightHyperspace* h, float seconds, uint32_t seed) {
	const float opacity = Hyperspace_Smoothstep(WHITE_PEAK_SECONDS, ENTRY_SECONDS, seconds);
	const float fade = (1.0f - opacity) * Hyperspace_Smoothstep(0.0f, STREAK_FADE_IN_SECONDS, seconds);
	/* The tunnel's clock starts before 0, so that it goes on through the change of phase. */
	Hyperspace_PrepareWarp(h, seconds, opacity, seconds - ENTRY_SECONDS, fade, seed);
}

/* The entry backward: it stays white while the tunnel fades, snaps back, and settles slowly into points. */
static void Hyperspace_PrepareExit(TieFlightHyperspace* h, float seconds, float tunnel_seconds, uint32_t seed) {
	h->arrives = true;
	const float opacity = 1.0f - Hyperspace_Smoothstep(0.0f, WHITE_FADE_SECONDS, seconds);
	const float fade =
		(1.0f - opacity) * (1.0f - Hyperspace_Smoothstep(EXIT_SECONDS - STREAK_FADE_OUT_SECONDS, EXIT_SECONDS, seconds));
	const float done = Hyperspace_Clamp01((seconds - WHITE_FADE_SECONDS) / (EXIT_SECONDS - WHITE_FADE_SECONDS));
	Hyperspace_PrepareWarp(h, WHITE_PEAK_SECONDS * (1.0f - done), opacity, tunnel_seconds, fade, seed);
}

bool TieFlightHyperspace_Prepare(TieFlightHyperspace* h, AeronCommandBuffer* cmd, AeronScene3D* scene,
								 const TieSnapshot* snap, const TieFlightCamera* camera,
								 TieHyperspaceJumpPhase phase) {
	if (!h)
		return true;
	h->phase = phase;
	h->holds_exposure = h->draws_tunnel = h->draws_streaks = false;
	h->warp_progress = 0.0f;
	h->arrives = false;
	memset(&h->light, 0, sizeof h->light);
	if (h->phase == TIE_HYPERSPACE_JUMP_NONE)
		return true;
	AeronScene_RenderDims(scene, &h->render_w, &h->render_h);
	TieRenderMath_QuaternionToMat3(camera->camera.ori, h->eye);
	Hyperspace_BuildView(&h->view, snap, camera, h->eye);

	const float seconds = (float)snap->hyperspace.jump_ticks / TICKS_PER_SECOND;
	if (h->phase == TIE_HYPERSPACE_JUMP_ENTRY) {
		Hyperspace_PrepareEntry(h, seconds, Hyperspace_Seed(snap));
		return true;
	}
	if (h->phase == TIE_HYPERSPACE_JUMP_EXIT) {
		Hyperspace_PrepareExit(h, seconds, (float)snap->hyperspace.jump_tunnel_ticks / TICKS_PER_SECOND,
							   Hyperspace_Seed(snap));
		return true;
	}
	const float left = ((float)TIE_HYPERSPACE_EXIT_AT - (float)snap->hyperspace.hyperticks) / TICKS_PER_SECOND;
	const float settling = 1.0f - Hyperspace_Smoothstep(0.0f, TUNNEL_SETTLE_SECONDS, seconds);
	const float ending = 1.0f - Hyperspace_Smoothstep(0.0f, TUNNEL_EXIT_SECONDS, left);
	const float boost = 1.0f + (TUNNEL_ENTRY_BRIGHTNESS - 1.0f) * fmaxf(settling, ending);
	h->draws_tunnel = true;
	h->holds_exposure = seconds < TUNNEL_SETTLE_SECONDS + 0.1f || left < TUNNEL_EXIT_SECONDS + 0.05f;
	Hyperspace_SetTunnel(h, seconds, 1.0f, boost);
	return Hyperspace_LightTunnel(h, cmd, h->eye, boost);
}

bool TieFlightHyperspace_Warps(const TieFlightHyperspace* h) {
	return h && (h->phase == TIE_HYPERSPACE_JUMP_ENTRY || h->phase == TIE_HYPERSPACE_JUMP_EXIT);
}

bool TieFlightHyperspace_HoldsExposure(const TieFlightHyperspace* h) { return h && h->holds_exposure; }

const TieFlightHyperspaceLight* TieFlightHyperspace_Light(const TieFlightHyperspace* h) {
	return h && h->phase != TIE_HYPERSPACE_JUMP_NONE ? &h->light : NULL;
}

/* ----- Drawing ----- */

void TieFlightHyperspace_DrawTunnel(TieFlightHyperspace* h, AeronCommandBuffer* cmd, AeronRenderPass* pass, int rt_w,
									int rt_h) {
	const AeronSampleCount samples = Aeron_RenderPassGetSampleCount(pass);
	if (!h->tunnel_pipeline || h->tunnel_samples != samples) {
		if (h->tunnel_pipeline)
			Aeron_DestroyGraphicsPipeline(h->tunnel_pipeline);
		h->tunnel_pipeline =
			Hyperspace_Pipeline(h->fullscreen_vs, h->tunnel_fs, &k_blend_over, h->rt_format, true, samples);
		h->tunnel_samples = samples;
		if (!h->tunnel_pipeline) {
			Aeron_CommandBufferSetFailure(cmd, "Hyperspace tunnel pipeline creation failed");
			return;
		}
	}
	Aeron_SetViewport(pass, &(AeronRectI) { 0, 0, rt_w, rt_h });
	Aeron_BindGraphicsPipeline(pass, h->tunnel_pipeline);
	Aeron_BindUniformData(pass, AERON_SHADER_STAGE_FRAGMENT, 0, &h->tunnel, sizeof h->tunnel);
	Aeron_Draw(pass, 3, 0);
}

/* The streaks and the tunnel's fade, over nothing. */
static bool Hyperspace_DrawLayer(TieFlightHyperspace* h, AeronCommandBuffer* cmd) {
	AeronRenderPass* pass = Aeron_BeginRenderPass(&(AeronRenderPassDesc) {
		.color_target = h->layer_rt,
		.clear_color = 1,
		.command_buffer = cmd,
		.debug_label = "Hyperspace streaks",
	});
	if (!pass)
		return false;
	Aeron_SetViewport(pass, &(AeronRectI) { 0, 0, h->render_w, h->render_h });
	if (h->draws_tunnel) {
		Aeron_BindGraphicsPipeline(pass, h->layer_tunnel_pipeline);
		Aeron_BindUniformData(pass, AERON_SHADER_STAGE_FRAGMENT, 0, &h->tunnel, sizeof h->tunnel);
		Aeron_Draw(pass, 3, 0);
	}
	if (h->draws_streaks) {
		Aeron_BindGraphicsPipeline(pass, h->layer_streak_pipeline);
		Aeron_BindUniformData(pass, AERON_SHADER_STAGE_VERTEX, 0, &h->streak, sizeof h->streak);
		Aeron_BindUniformData(pass, AERON_SHADER_STAGE_FRAGMENT, 0, &h->streak_pixel, sizeof h->streak_pixel);
		Aeron_Draw(pass, STREAK_COUNT * 6u, 0);
	}
	Aeron_EndRenderPass(pass);
	return true;
}

static bool Hyperspace_FullscreenPass(AeronCommandBuffer* cmd, AeronGraphicsPipeline* pipeline,
									  AeronRenderTarget* target, int w, int h, AeronTexture* const* textures,
									  AeronSampler* const* samplers, uint32_t count, const void* uniform, uint32_t size,
									  const char* label) {
	AeronRenderPass* pass = Aeron_BeginRenderPass(&(AeronRenderPassDesc) {
		.color_target = target,
		.discard_color = 1,
		.command_buffer = cmd,
		.debug_label = label,
	});
	if (!pass)
		return false;
	Aeron_SetViewport(pass, &(AeronRectI) { 0, 0, w, h });
	Aeron_BindGraphicsPipeline(pass, pipeline);
	for (uint32_t i = 0; i < count; ++i)
		Aeron_BindTextureSampler(pass, AERON_SHADER_STAGE_FRAGMENT, i, textures[i], samplers[i]);
	Aeron_BindUniformData(pass, AERON_SHADER_STAGE_FRAGMENT, 0, uniform, size);
	Aeron_Draw(pass, 3, 0);
	Aeron_EndRenderPass(pass);
	return true;
}

/* The vanishing point as the warp's shaders want it: z is how much the camera looks ahead, and w is 1 / the distance to
 * the farthest corner. */
static void Hyperspace_WarpVanishingPoint(const HyperspaceView* view, int w, int h, float out[4]) {
	Hyperspace_VanishingPoint(view, 1.0f, w, h, out);
	const float dx = fmaxf(fabsf(out[0]), fabsf((float)w - out[0]));
	const float dy = fmaxf(fabsf(out[1]), fabsf((float)h - out[1]));
	out[2] = Hyperspace_Clamp01((view->forward[2] - 0.05f) / 0.25f);
	out[3] = 1.0f / fmaxf(sqrtf(dx * dx + dy * dy), 1.0f);
}

static void Hyperspace_SetSize(float out[4], int w, int h) {
	out[0] = (float)w;
	out[1] = (float)h;
	out[2] = 1.0f / (float)w;
	out[3] = 1.0f / (float)h;
}

/* The rows of the matrix from the camera to a cube, whose own matrix is from the world to it. */
static void Hyperspace_CubeRows(const float world_to_cube[9], const float eye[9], float rows[3][4]) {
	for (int r = 0; r < 3; ++r)
		for (int c = 0; c < 3; ++c)
			rows[r][c] = world_to_cube[r * 3] * eye[c * 3] + world_to_cube[r * 3 + 1] * eye[c * 3 + 1] +
						 world_to_cube[r * 3 + 2] * eye[c * 3 + 2];
}

/* The sky's cubes, for the exit: a shrunk sky shows what is outside the screen, which the scene doesn't have. */
static void Hyperspace_SetSkyCubes(const TieFlightHyperspace* h, WarpSkyUniform* u, const AeronPreparedEnvironment* sky,
								   float log_zoom, int height) {
	u->cube[0] = sky->settings.intensity;
	u->cube[3] = 1.0f - Hyperspace_Smoothstep(0.0f, WARP_CUBE_LOG_ZOOM, -log_zoom);
	const float texels = h->view.lens[1] / (float)height; /* of the cube, for each pixel and each texel of its width */
	u->cube_level[0] = (float)Aeron_TextureGetWidth(sky->radiance) * texels;
	u->cube_level[1] = (float)(Aeron_TextureGetMipCount(sky->radiance) - 1);
	Hyperspace_CubeRows(sky->world_to_cube, h->eye, u->sky_rows);
	if (!sky->overlay)
		return;
	u->cube[1] = sky->settings.intensity;
	u->cube_level[2] = (float)Aeron_TextureGetWidth(sky->overlay) * texels;
	u->cube_level[3] = (float)(Aeron_TextureGetMipCount(sky->overlay) - 1);
	Hyperspace_CubeRows(sky->overlay_world_to_cube, h->eye, u->overlay_rows);
}

/* Stretches the sky toward the edges: three passes of 8 samples each make 512 samples along the way. In the exit the sky
 * starts small and grows back to its size; without its cube (`sky` is NULL) it keeps its size, and only its trails
 * show. */
static bool Hyperspace_WarpSky(TieFlightHyperspace* h, AeronCommandBuffer* cmd, AeronTexture* scene,
							   AeronTexture* depth, const AeronPreparedEnvironment* sky, int w, int height) {
	WarpSkyUniform u = {
		.reveal = { h->warp_progress, WARP_REVEAL_SOFTNESS },
		.sky = { WARP_SKY_HIGHLIGHTS, 1.0f },
		.cube = { 0.0f, 0.0f, 0.0f, 1.0f }, /* all of the sky comes from the scene */
	};
	Hyperspace_SetSize(u.size, w, height);
	Hyperspace_WarpVanishingPoint(&h->view, w, height, u.vanishing);
	memcpy(u.projection, h->view.lens, sizeof u.projection);
	const float zoom_change = h->warp_progress * u.vanishing[2] * logf(WARP_SKY_ZOOM);
	const float log_zoom = !h->arrives ? zoom_change : sky ? -zoom_change : 0.0f;
	const float span = WARP_SMEAR * zoom_change;
	float step = span / (float)(WARP_SKY_TAPS * WARP_SKY_TAPS * WARP_SKY_TAPS);
	AeronRenderTarget* const targets[WARP_SKY_PASSES] = { h->sky_rt[0], h->sky_rt[1], h->sky_rt[0] };
	/* The shader has two cubes for the exit. The tunnel's stands in for one that isn't there, and isn't read. */
	const bool cubes = h->arrives && sky;
	const bool overlay = cubes && sky->overlay;
	if (cubes)
		Hyperspace_SetSkyCubes(h, &u, sky, log_zoom, height);
	AeronTexture* textures[4] = { scene, depth, cubes ? sky->radiance : h->walls_cube,
								  overlay ? sky->overlay : h->walls_cube };
	AeronSampler* const samplers[4] = { h->linear_sampler, h->point_sampler, cubes ? sky->sampler : h->linear_sampler,
										overlay ? sky->sampler : h->linear_sampler };
	for (int pass = 0; pass < WARP_SKY_PASSES; ++pass) {
		u.zoom[0] = pass == 0 ? log_zoom - span + 0.5f * step : 0.0f;
		u.zoom[1] = step;
		u.zoom[2] = (float)WARP_SKY_TAPS;
		u.zoom[3] = (float)pass;
		if (!Hyperspace_FullscreenPass(cmd, h->warp_sky_pipeline, targets[pass], w, height, textures, samplers, 4, &u,
									   sizeof u, "Hyperspace sky"))
			return false;
		textures[0] = Aeron_RenderTargetGetTexture(targets[pass]);
		step *= (float)WARP_SKY_TAPS;
	}
	return true;
}

AeronRenderTarget* TieFlightHyperspace_RenderWarp(TieFlightHyperspace* h, AeronCommandBuffer* cmd, AeronScene3D* scene,
												  const AeronPreparedEnvironment* sky, float keep_distance) {
	if (sky && (!sky->radiance || !sky->sampler))
		sky = NULL;
	AeronTexture* picture = Aeron_RenderTargetGetTexture(AeronScene_SceneRt(scene));
	AeronTexture* depth = Aeron_DepthTargetGetTexture(AeronScene_DepthRt(scene));
	AeronTexture* screens = AeronScene_ScreenLayer(scene);
	const AeronTextureFormat hdr = AERON_TEXTURE_FORMAT_RGBA16_FLOAT;
	int w = 0, height = 0;
	AeronScene_RtDims(scene, &w, &height);
	const int sky_w = (w + 1) / 2, sky_h = (height + 1) / 2;
	if (!picture || !depth ||
		!Hyperspace_Target(&h->layer_rt, h->render_w, h->render_h, hdr, "flight.hyperspace.layer") ||
		!Hyperspace_Target(&h->sky_rt[0], sky_w, sky_h, hdr, "flight.hyperspace.sky_a") ||
		!Hyperspace_Target(&h->sky_rt[1], sky_w, sky_h, hdr, "flight.hyperspace.sky_b") ||
		!Hyperspace_Target(&h->warp_rt, w, height, h->rt_format, "flight.hyperspace.warp") ||
		!Hyperspace_DrawLayer(h, cmd)) {
		Aeron_CommandBufferSetFailure(cmd, "Hyperspace preparation failed");
		return NULL;
	}
	/* While the warp is complete, only the cockpit is left of the scene. */
	const bool warps = h->warp_progress > 0.0f;
	if (warps && h->warp_progress < 1.0f && !Hyperspace_WarpSky(h, cmd, picture, depth, sky, sky_w, sky_h)) {
		Aeron_CommandBufferSetFailure(cmd, "Hyperspace sky recording failed");
		return NULL;
	}
	/* In the exit the scene comes in from ahead, so its distance is negative. */
	const float distance = h->warp_progress * WARP_DISTANCE_M * AERON_OPT_UNITS_PER_METER;
	const float moved = !h->arrives ? distance : sky ? -distance : 0.0f;
	WarpUniform u = {
		.forward = { h->view.forward[0], h->view.forward[1], h->view.forward[2] },
		.motion = { moved, moved - WARP_SMEAR * distance, AeronScene_DepthAtDistance(scene, 1.0f),
					AeronScene_DepthAtDistance(scene, keep_distance) },
		.reveal = { h->warp_progress, WARP_REVEAL_SOFTNESS, warps ? 1.0f : 0.0f, WARP_SKY_HIGHLIGHTS },
		.config = { WARP_TAPS, 1.0f, 0.0f, h->arrives ? -1.0f : 1.0f },
		.screens = { screens ? 1.0f : 0.0f },
	};
	Hyperspace_SetSize(u.size, w, height);
	Hyperspace_SetSize(u.render, h->render_w, h->render_h);
	Hyperspace_WarpVanishingPoint(&h->view, w, height, u.vanishing);
	memcpy(u.projection, h->view.lens, sizeof u.projection);
	AeronTexture* const textures[5] = { picture, depth, Aeron_RenderTargetGetTexture(h->sky_rt[0]),
										Aeron_RenderTargetGetTexture(h->layer_rt), screens ? screens : picture };
	AeronSampler* const samplers[5] = { h->linear_sampler, h->point_sampler, h->linear_sampler, h->linear_sampler,
										h->linear_sampler };
	if (!Hyperspace_FullscreenPass(cmd, h->warp_pipeline, h->warp_rt, w, height, textures, samplers, 5, &u, sizeof u,
								   "Hyperspace warp")) {
		Aeron_CommandBufferSetFailure(cmd, "Hyperspace warp recording failed");
		return NULL;
	}
	return h->warp_rt;
}
