#include "tie_remaster/flight/remastered_suns.h"

#include "aeron/log.h"
#include "aeron/scene/billboard.h"
#include "aeron/scene/lens_flare.h"
#include "aeron/vfs.h"
#include "tie_remaster/flight/remastered_sky.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SUNS_FILE "skyboxes/suns.tsv"
#define SUNS_FILE_MAX_BYTES ((size_t)256 * 1024)
#define SUNS_MAX 4

/* XWA draws a 256-pixel backdrop of size 1 this many radians to each side of its centre. */
#define SUNS_HALF_ANGLE 0.1875f
/* The sky has no depth: any distance far behind the ships will do. This is OpenXWA's. */
#define SUNS_DISTANCE 1048576.0f

/* OpenXWA's `suns` settings, with the flare as strong as TFTC-C sets it. */
#define SUNS_BRIGHTNESS 1.2f
#define SUNS_CORE_BRIGHTNESS 1.0f
#define SUNS_FLARE_INTENSITY 3.0f
#define SUNS_TIME_PER_SECOND 0.6
#define SUNS_TIME_OFFSET 37.0 /* so that two suns don't show the same rays */
/* The star's white disc is a fifth of its picture wide. */
#define SUNS_DISC 0.2f

/* OpenXWA's suns.flare_elements. */
#define HALO(at, r, g, b)                                                                                              \
	{ .shape = AERON_SCENE_LENS_FLARE_HALO, .position = at, .stretch = 1.0f, .size = 32.0f, .power = 1.0f,             \
	  .color = { r, g, b } }
#define DISC(at, stretched, radius, edge, r, g, b)                                                                     \
	{ .shape = AERON_SCENE_LENS_FLARE_DISC, .position = at, .stretch = stretched, .size = radius, .power = edge,       \
	  .color = { r, g, b } }
#define HEXAGON(at, r, g, b)                                                                                           \
	{ .shape = AERON_SCENE_LENS_FLARE_HEXAGON, .position = at, .offset = { -0.18f, -0.18f }, .size = 0.1f,             \
	  .power = 1.0f, .rotation = 0.7236f, .color = { r, g, b } }
static const AeronSceneLensFlareElement kFlareElements[] = {
	HALO(-0.80f, 0.25f, 0.0f, 0.0f),
	HALO(-0.85f, 0.0f, 0.23f, 0.0f),
	HALO(-0.90f, 0.0f, 0.0f, 0.21f),
	DISC(-0.40f, -0.5f, 0.147f, 2.4f, 0.06f, 0.0f, 0.0f),
	DISC(-0.45f, -0.5f, 0.147f, 2.4f, 0.0f, 0.05f, 0.0f),
	DISC(-0.50f, -0.5f, 0.147f, 2.4f, 0.0f, 0.0f, 0.03f),
	DISC(-0.2f, -0.4f, 0.433f, 5.5f, 0.02f, 0.0f, 0.0f),
	DISC(-0.4f, -0.4f, 0.433f, 5.5f, 0.0f, 0.02f, 0.0f),
	DISC(-0.6f, -0.4f, 0.433f, 5.5f, 0.0f, 0.0f, 0.02f),
	DISC(0.300f, -0.5f, 0.056f, 1.6f, 0.06f, 0.0f, 0.0f),
	DISC(0.325f, -0.5f, 0.056f, 1.6f, 0.0f, 0.03f, 0.0f),
	DISC(0.350f, -0.5f, 0.056f, 1.6f, 0.0f, 0.0f, 0.05f),
	DISC(-0.70f, -0.2f, 0.1f, 2.0f, 0.04f, 0.0f, 0.0f),
	DISC(-0.75f, -0.2f, 0.1f, 2.0f, 0.0f, 0.05f, 0.0f),
	DISC(-0.80f, -0.2f, 0.1f, 2.0f, 0.0f, 0.0f, 0.045f),
	HEXAGON(-0.2f, 0.0004f, 0.0033f, 0.0049f),
	HEXAGON(-3.036f, 0.0066f, 0.0097f, 0.0089f),
	HEXAGON(-0.539f, 0.0075f, 0.0006f, 0.0001f),
	HEXAGON(-0.768f, 0.0001f, 0.0061f, 0.0076f),
	HEXAGON(-0.534f, 0.0089f, 0.008f, 0.0066f),
	{ .shape = AERON_SCENE_LENS_FLARE_STREAK, .position = 1.0f, .size = 0.001f, .power = 16.0f,
	  .color = { 0.0375f, 0.0375f, 0.0375f }, .tinted = true },
};
#undef HALO
#undef DISC
#undef HEXAGON

typedef struct RemasteredSun {
	float direction[3]; /* unit length */
	float half_size;    /* of the picture, at distance 1 */
	float tint[3];
} RemasteredSun;

static struct {
	int count;
	RemasteredSun suns[SUNS_MAX];
} g_suns;

/* ---- Loading -------------------------------------------------------------- */

void TieRemasteredSuns_Clear(void) { memset(&g_suns, 0, sizeof g_suns); }

static bool ParseSun(const char* line, const char* key, RemasteredSun* out) {
	char line_key[16];
	float d[3], size, tint[3];
	if (sscanf(line, "%15s %f %f %f %f %f %f %f", line_key, &d[0], &d[1], &d[2], &size, &tint[0], &tint[1],
			   &tint[2]) != 8 ||
		strcmp(line_key, key) != 0)
		return false;
	const float length = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
	if (!(length > 0.0f) || !(size > 0.0f) || size > 4.0f)
		return false;
	for (int a = 0; a < 3; ++a) {
		out->direction[a] = d[a] / length;
		out->tint[a] = tint[a];
	}
	out->half_size = tanf(SUNS_HALF_ANGLE * size);
	return true;
}

void TieRemasteredSuns_Load(const char* key) {
	TieRemasteredSuns_Clear();
	AeronVfs* vfs = TieRemasteredSky_Vfs();
	uint8_t* bytes = NULL;
	size_t size = 0;
	if (!vfs || !AeronVfs_ReadAll(vfs, AERON_VFS_ROOT_ASSET, SUNS_FILE, SUNS_FILE_MAX_BYTES, &bytes, &size)) {
		Aeron_LogInfo("tie.remastered", "Remastered suns: no %s in the cache folder; import again to get them",
					  SUNS_FILE);
		return;
	}
	size_t pos = 0;
	while (pos < size && g_suns.count < SUNS_MAX) {
		char line[256];
		size_t n = 0;
		for (; pos < size && bytes[pos] != '\n'; ++pos)
			if (n + 1 < sizeof line)
				line[n++] = (char)bytes[pos];
		++pos;
		line[n] = '\0';
		if (ParseSun(line, key, &g_suns.suns[g_suns.count]))
			++g_suns.count;
	}
	free(bytes);
	Aeron_LogInfo("tie.remastered", "Remastered suns: %d for the sky of %s", g_suns.count, key);
}

const float* TieRemasteredSuns_LightDirection(void) { return g_suns.count > 0 ? g_suns.suns[0].direction : NULL; }

/* ---- Drawing -------------------------------------------------------------- */

/* A square that faces the camera, with its sides along the horizon of the world (Z is up), as XWA's backdrops. */
static void SubmitStar(AeronScene3D* scene, const RemasteredSun* sun, const float camera_pos[3], double time) {
	const float* n = sun->direction;
	float right[3] = { n[1], -n[0], 0.0f }; /* n x up */
	const float length = sqrtf(right[0] * right[0] + right[1] * right[1]);
	if (length > 1e-3f) {
		right[0] /= length;
		right[1] /= length;
	} else { /* straight above or below */
		right[0] = 1.0f;
		right[1] = 0.0f;
	}
	const float up[3] = { right[1] * n[2] - right[2] * n[1], right[2] * n[0] - right[0] * n[2],
						  right[0] * n[1] - right[1] * n[0] };

	AeronSceneBillboardDesc desc;
	memset(&desc, 0, sizeof desc);
	desc.blend = AERON_SCENE_BILLBOARD_BLEND_PMA;
	desc.stage = AERON_SCENE_BILLBOARD_STAGE_SKY;
	desc.shader = AERON_SCENE_BILLBOARD_SHADER_STAR;
	memcpy(desc.star.tint, sun->tint, sizeof desc.star.tint);
	desc.star.time = (float)time;
	desc.star.core_radiance = SUNS_BRIGHTNESS * SUNS_CORE_BRIGHTNESS;
	static const float kUv[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
	for (int v = 0; v < 4; ++v) {
		const float across = (kUv[v][0] * 2.0f - 1.0f) * sun->half_size;
		const float above = (1.0f - kUv[v][1] * 2.0f) * sun->half_size;
		for (int a = 0; a < 3; ++a) {
			desc.corners[v][a] = camera_pos[a] + (n[a] + right[a] * across + up[a] * above) * SUNS_DISTANCE;
			desc.colors[v][a] = SUNS_BRIGHTNESS; /* white is 1 in this renderer */
		}
		desc.colors[v][3] = 1.0f;
		desc.uv[v][0] = kUv[v][0];
		desc.uv[v][1] = kUv[v][1];
	}
	AeronScene_AddBillboard(scene, &desc);
}

void TieRemasteredSuns_Submit(AeronScene3D* scene, const float camera_pos[3], double seconds) {
	if (!scene || g_suns.count == 0)
		return;
	for (int i = 0; i < g_suns.count; ++i)
		SubmitStar(scene, &g_suns.suns[i], camera_pos, seconds * SUNS_TIME_PER_SECOND + i * SUNS_TIME_OFFSET);

	const RemasteredSun* sun = &g_suns.suns[0];
	AeronSceneLensFlareDesc flare;
	memset(&flare, 0, sizeof flare);
	for (int a = 0; a < 3; ++a)
		flare.anchor_world[a] = camera_pos[a] + sun->direction[a] * SUNS_DISTANCE;
	flare.radius_world = SUNS_DISC * sun->half_size * SUNS_DISTANCE;
	memcpy(flare.tint, sun->tint, sizeof flare.tint);
	flare.intensity = SUNS_FLARE_INTENSITY;
	AeronScene_SetLensFlareElements(scene, kFlareElements, sizeof kFlareElements / sizeof kFlareElements[0]);
	AeronScene_SetLensFlare(scene, &flare);
}
