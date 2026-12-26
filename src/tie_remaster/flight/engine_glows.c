#include "tie_remaster/flight/engine_glows.h"

#include "aeron/asset/opt_model.h"
#include "aeron/log.h"
#include "aeron/render.h"
#include "aeron/scene/billboard.h"
#include "aeron/scene/image_cache.h"
#include "aeron/scene/ktx2_reader.h"
#include "aeron/scene/mesh.h"
#include "aeron/scene/present.h"
#include "aeron/vfs.h"
#include "tie_remaster/flight/point_lights.h"
#include "tie_remaster/flight/remastered_mode.h"
#include "tie_remaster/flight/remastered_sky.h"
#include "tie_remaster/scene2d/srgb_math.h"
#include "tie_runtime/species_id.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define GLOW_PICTURE "explosions/group_1000_colour.ktx2"
#define GLOW_MAX_BYTES ((size_t)16 * 1024 * 1024)
#define GLOW_BRIGHTNESS 10.0f /* OpenXWA's engine_emissive_strength */
#define GLOW_MIN_SCALE 0.35f
#define GLOW_MAX_WIDTH_SCALE 0.8f /* a glow gets no wider than this, only longer */
#define GLOW_HYPERSPACE_SPEED 3600.0f

/* Only glows wider or higher than this light the hull, as in XWA: those of the largest ships. In OPT units. */
#define GLOW_LIGHT_MIN_SIZE 2000.0f
#define GLOW_LIGHT_PER_LENGTH 300.0f
/* A classic light in this renderer's units, as those of the explosions (billboards.c). */
#define GLOW_LIGHT_MATCH_M 27.5f
#define GLOW_LIGHT_ILLUMINANCE 300.0f
#define GLOW_LIGHT_EV100 15.0f
#define GLOW_LIGHT_SOURCE_RADIUS_M 0.25f

/* The glows that only show from some speed on, in percent of the top speed: [EngineGlows] of TFTC-C's
 * FlightModels/<model>.ini. The Star Destroyer has its four small engines in 6 to 13, two glows each. TFTC-C's list
 * ends at 10 and leaves the others always on; here all four are alike. */
typedef struct EngineGlowRule {
	uint16_t species;
	uint8_t first, last;
	uint8_t min_percent;
} EngineGlowRule;

static const EngineGlowRule kEngineGlowRules[] = {
	{ TIE_SPECIES_ASSAULT_TRANSPORT, 0, 5, 1 },
	{ TIE_SPECIES_VICTORY_STAR_DESTROYER, 0, 7, 1 },
	{ TIE_SPECIES_IMPERIAL_STAR_DESTROYER, 0, 5, 1 },
	{ TIE_SPECIES_IMPERIAL_STAR_DESTROYER, 6, 13, 100 },
};

static struct {
	bool tried;
	AeronTexture* picture; /* NULL when not loaded */
} g_glows;

/* ---- Loading -------------------------------------------------------------- */

/* The importer writes the picture as an array of one page, for the flipbooks. A billboard needs a plain picture. The
 * data of both is the same, so only the count of layers in the file's header changes (KTX 2.0, layerCount). */
static void EngineGlows_MakePlain(uint8_t* bytes, size_t size) {
	static const uint8_t one_layer[4] = { 1, 0, 0, 0 };
	const size_t layer_count = 32;
	if (size >= layer_count + sizeof one_layer && memcmp(bytes + layer_count, one_layer, sizeof one_layer) == 0)
		bytes[layer_count] = 0;
}

static AeronTexture* EngineGlows_Upload(const Ktx2* ktx) {
	AeronCommandBuffer* cmd = Aeron_AcquireCommandBuffer();
	if (!cmd)
		return NULL;
	AeronTexture* texture = Aeron_ImageUploadKtx2(cmd, ktx, GLOW_PICTURE);
	if (!texture) {
		Aeron_CancelCommandBuffer(cmd);
		return NULL;
	}
	if (!Aeron_SubmitCommandBuffer(cmd)) {
		Aeron_DestroyTexture(texture);
		return NULL;
	}
	return texture;
}

void TieEngineGlows_Prepare(void) {
	AeronVfs* vfs = TieRemasteredMode_Active() ? TieRemasteredSky_Vfs() : NULL;
	if (g_glows.tried || !vfs)
		return;
	g_glows.tried = true;
	uint8_t* bytes = NULL;
	size_t size = 0;
	if (!AeronVfs_ReadAll(vfs, AERON_VFS_ROOT_ASSET, GLOW_PICTURE, GLOW_MAX_BYTES, &bytes, &size)) {
		Aeron_LogInfo("tie.remastered", "no %s in the Remastered folder; the engines don't glow", GLOW_PICTURE);
		return;
	}
	EngineGlows_MakePlain(bytes, size);
	Ktx2* ktx = ktx2_open_mem(bytes, size, GLOW_PICTURE);
	if (ktx && ktx2_face_count(ktx) == 1)
		g_glows.picture = EngineGlows_Upload(ktx);
	ktx2_close(ktx);
	free(bytes);
	if (!g_glows.picture)
		Aeron_LogWarn("tie.remastered", "cannot load %s; the engines don't glow", GLOW_PICTURE);
}

void TieEngineGlows_Release(void) {
	if (g_glows.picture)
		Aeron_DestroyTexture(g_glows.picture);
	memset(&g_glows, 0, sizeof g_glows);
}

/* ---- How large and whether ------------------------------------------------ */

/* A number that changes with every frame of the flight. The engine's random numbers must not be used, or the game would
 * change. */
static uint32_t EngineGlows_Noise(uint32_t slot, uint32_t flight_frame) {
	uint32_t x = slot * 0x9E3779B9u ^ flight_frame * 0x85EBCA6Bu;
	x ^= x >> 16;
	x *= 0x7FEB352Du;
	x ^= x >> 15;
	x *= 0x846CA68Bu;
	x ^= x >> 16;
	return x;
}

/* How large the glows of a craft are: 0.35 to 1 in normal flight, and more with the SLAM or in hyperspace. */
static float EngineGlows_Scale(const TieFlightObjectState* craft, uint32_t flight_frame) {
	if (craft->engine_state == TIE_ENGINES_BOOST) {
		const float window = 4.0f * (GLOW_HYPERSPACE_SPEED - (float)craft->max_speed);
		const float over = (float)craft->current_speed - (float)craft->max_speed;
		return window > 0.0f && over <= window ? 1.0f + 11.0f * over / window : 12.0f;
	}
	const float flicker = 1.0f - 0.004f * (float)(EngineGlows_Noise(craft->slot, flight_frame) & 15u);
	return fmaxf((float)craft->throttle / 65535.0f * flicker * (float)craft->engine_power / 16.0f, GLOW_MIN_SCALE);
}

static bool EngineGlows_TooSlow(const TieFlightObjectState* craft, uint32_t glow) {
	if (craft->max_speed == 0)
		return false;
	const int percent = craft->current_speed * 100 / craft->max_speed;
	for (size_t i = 0; i < sizeof kEngineGlowRules / sizeof kEngineGlowRules[0]; ++i) {
		const EngineGlowRule* rule = &kEngineGlowRules[i];
		if (rule->species == craft->ship_idx && glow >= rule->first && glow <= rule->last)
			return percent < rule->min_percent;
	}
	return false;
}

/* ---- Drawing -------------------------------------------------------------- */

static float Dot(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

/* A glow in the scene. */
typedef struct PlacedGlow {
	float position[3];
	float right[3], up[3], look[3]; /* 1 long */
	float width, height;
	float reach; /* how far it is drawn out along `look`: a ratio, not a length */
} PlacedGlow;

/* Takes a point (`w` 1) or a direction (`w` 0) of a part to the scene: first the part turns, then the ship. */
static void EngineGlows_ToScene(const AeronSceneMeshInstance* in, uint32_t part, AeronFlightVec3 v, float w,
								float out[3]) {
	float p[3] = { v.x, v.y, v.z };
	if (in->mesh_table) {
		const float (*row)[4] = in->mesh_table->rows[part];
		for (int r = 0; r < 3; ++r)
			p[r] = row[r][0] * v.x + row[r][1] * v.y + row[r][2] * v.z + row[r][3] * w;
	}
	for (int r = 0; r < 3; ++r)
		out[r] = Dot(&in->transform[r * 4], p) + in->transform[r * 4 + 3] * w;
}

static void EngineGlows_Place(const AeronSceneMeshInstance* in, const AeronFlightEngineGlow* glow, PlacedGlow* out) {
	const AeronFlightVec3 axes[3] = { glow->right, glow->up, glow->look };
	float* placed[3] = { out->right, out->up, out->look };
	EngineGlows_ToScene(in, glow->component_index, glow->position, 1.0f, out->position);
	for (int axis = 0; axis < 3; ++axis) {
		EngineGlows_ToScene(in, glow->component_index, axes[axis], 0.0f, placed[axis]);
		for (int r = 0; r < 3; ++r)
			placed[axis][r] /= AERON_OPT_UNITS_PER_METER; /* the transform's scale */
	}
	out->width = glow->dimensions.x * AERON_OPT_UNITS_PER_METER;
	out->height = glow->dimensions.y * AERON_OPT_UNITS_PER_METER;
	out->reach = glow->dimensions.z * AERON_OPT_UNITS_PER_METER;
}

/* The corners of a glow, relative to its centre, in the order of the picture's. `eye` goes from the camera to the
 * centre. A long glow is a rectangle on its nozzle; a round one is a square that stands on a corner, which always points
 * to the camera. */
static void EngineGlows_Corners(const PlacedGlow* glow, const float eye[3], float scale, float out[4][3]) {
	const float size = fminf(scale, GLOW_MAX_WIDTH_SCALE);
	const float ratio = glow->height != 0.0f ? glow->width / glow->height : 1.0f;
	if (ratio <= 0.85f || ratio >= 1.2f) {
		for (int r = 0; r < 3; ++r) {
			const float a = glow->right[r] * glow->width * size * 0.5f;
			const float b = glow->up[r] * glow->height * size * 0.5f;
			out[0][r] = b - a;
			out[1][r] = a + b;
			out[2][r] = a - b;
			out[3][r] = -a - b;
		}
		return;
	}
	const float radius = size * glow->width * 1.415f * 0.5f;
	float along_right = Dot(glow->right, eye), along_up = Dot(glow->up, eye);
	const float length = sqrtf(along_right * along_right + along_up * along_up);
	along_right = length > 0.0f ? along_right / length : 1.0f;
	along_up = length > 0.0f ? along_up / length : 0.0f;
	for (int r = 0; r < 3; ++r) {
		const float away = (glow->right[r] * along_right + glow->up[r] * along_up) * radius;
		const float across = (glow->right[r] * along_up - glow->up[r] * along_right) * radius;
		out[0][r] = across;
		out[1][r] = away;
		out[2][r] = -across;
		out[3][r] = -away;
	}
}

/* Draws the glow out along its engine: seen from the side it becomes a flame, and from behind it stays a disc. */
static void EngineGlows_DrawOut(const PlacedGlow* glow, const float eye[3], const float forward[3], float scale,
								float corners[4][3]) {
	const float side = Dot(glow->look, eye) < 0.0f ? 1.0f : -1.0f;
	for (int c = 0; c < 4; ++c) {
		const float depth = side * Dot(forward, corners[c]);
		const float push = depth * (depth < 0.0f ? 10000.0f / 32768.0f : scale * glow->reach);
		for (int r = 0; r < 3; ++r)
			corners[c][r] += glow->look[r] * push;
	}
}

/* The model's colours are sRGB, and the picture is premultiplied. */
static void EngineGlows_Colour(const float rgba[4], float out[4]) {
	for (int c = 0; c < 3; ++c)
		out[c] = TieScene2dSrgb_ToLinear(rgba[c]) * rgba[3] * GLOW_BRIGHTNESS;
	out[3] = rgba[3];
}

static void EngineGlows_AddLight(AeronScene3D* scene, const TieFlightPointLightParams* params,
								 const PlacedGlow* placed, const float core_rgba[4], uint8_t engine_power) {
	const float unit = 0.5f * GLOW_LIGHT_MATCH_M * AERON_OPT_UNITS_PER_METER * GLOW_LIGHT_ILLUMINANCE *
					   AeronScenePresent_ExposureFromEv100(GLOW_LIGHT_EV100) * params->scale;
	const float intensity = placed->reach * GLOW_LIGHT_PER_LENGTH * (float)engine_power / 16.0f * unit;
	AeronSceneLight light;
	memset(&light, 0, sizeof light);
	float peak = 0.0f;
	for (int c = 0; c < 3; ++c) {
		light.pos[c] = placed->position[c];
		light.color[c] = TieScene2dSrgb_ToLinear(core_rgba[c]) * intensity;
		peak = fmaxf(peak, light.color[c]);
	}
	light.source_radius = GLOW_LIGHT_SOURCE_RADIUS_M * AERON_OPT_UNITS_PER_METER;
	light.radius = sqrtf(peak / AERON_SCENE_LIGHT_CUTOFF) * params->range_scale;
	if (light.radius > light.source_radius)
		(void)AeronScene_AddLight(scene, &light);
}

void TieEngineGlows_Submit(AeronScene3D* scene, const TieFlightObjectState* craft,
						   const AeronSceneMeshInstance* instance, const float view_proj[16], const float cam_pos[3],
						   uint32_t flight_frame) {
	static const float uv[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
	const AeronSceneMesh* mesh = instance->mesh;
	const AeronSceneMeshTable* table = instance->mesh_table;
	if (!g_glows.picture || craft->engine_state == TIE_ENGINES_OFF)
		return;
	const float scale = EngineGlows_Scale(craft, flight_frame);
	const float* forward = &view_proj[12]; /* the row that gives the depth in front of the camera */
	TieFlightPointLightParams lights;
	TieFlightPointLights_GetParams(&lights);

	for (uint32_t g = 0; g < mesh->engine_glow_count; ++g) {
		const AeronFlightEngineGlow* glow = &mesh->engine_glows[g];
		const uint32_t part = glow->component_index;
		if (!glow->enabled || part >= mesh->component_count || EngineGlows_TooSlow(craft, g))
			continue;
		if (table && table->visibility_packed[part >> 2][part & 3] == 0.0f)
			continue; /* its part is gone, or TFTC-C hides it */

		PlacedGlow placed;
		EngineGlows_Place(instance, glow, &placed);
		if (lights.enabled && fmaxf(placed.width, placed.height) > GLOW_LIGHT_MIN_SIZE)
			EngineGlows_AddLight(scene, &lights, &placed, glow->core_rgba, craft->engine_power);

		float eye[3], corners[4][3];
		for (int r = 0; r < 3; ++r)
			eye[r] = placed.position[r] - cam_pos[r];
		const float depth = Dot(forward, eye);
		/* Behind the camera, or smaller than a pixel of the classic screen. */
		if (depth < 1.0f || fmaxf(placed.width, placed.height) * 256.0f < depth)
			continue;
		EngineGlows_Corners(&placed, eye, scale, corners);
		EngineGlows_DrawOut(&placed, eye, forward, scale, corners);

		float core[4], outer[4];
		EngineGlows_Colour(glow->core_rgba, core);
		EngineGlows_Colour(glow->outer_rgba, outer);
		AeronSceneBillboardDesc d;
		memset(&d, 0, sizeof d);
		d.texture = g_glows.picture;
		d.blend = AERON_SCENE_BILLBOARD_BLEND_PMA;
		d.stage = AERON_SCENE_BILLBOARD_STAGE_OVERLAY;
		d.center_color = core;
		for (int c = 0; c < 4; ++c) {
			for (int r = 0; r < 3; ++r)
				d.corners[c][r] = placed.position[r] + corners[c][r];
			memcpy(d.uv[c], uv[c], sizeof d.uv[c]);
			memcpy(d.colors[c], outer, sizeof d.colors[c]);
		}
		AeronScene_AddBillboard(scene, &d);
	}
}
