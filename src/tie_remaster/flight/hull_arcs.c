#include "tie_remaster/flight/hull_arcs.h"

#include "aeron/config_file.h"
#include "aeron/log.h"
#include "aeron/render.h"
#include "aeron/scene/image_cache.h"
#include "aeron/scene/ktx2_reader.h"
#include "aeron/scene/mesh_overlay.h"
#include "aeron/vfs.h"
#include "tie_remaster/flight/hull_decal.h"
#include "tie_remaster/flight/remastered_mode.h"
#include "tie_remaster/flight/remastered_sky.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define ARC_YAML "explosions/group_3005.yaml"
#define ARC_COLOUR "explosions/group_3005_colour.ktx2"
#define ARC_MAX_BYTES ((size_t)64 * 1024 * 1024)
#define ARC_MAX_FRAMES 64

/* A scene takes 64 overlays: these arcs and the 32 blast marks. A craft beyond these keeps the flat picture. */
#define ARC_MAX_CRAFT 8
#define ARCS_PER_CRAFT 4
/* An arc's width, as a share of the largest side of what is left of the craft. OpenXWA picks it between 0 and 0.75;
 * the smallest ones hardly show. */
#define ARC_WIDTH_MIN 0.25f
#define ARC_WIDTH_MAX 0.75f
#define ARC_DEPTH_BIAS 0.05f /* OpenXWA's */
/* Twice an explosion's (TIE_EXPLOSION_EMISSIVE), as OpenXWA's glow marks. */
#define ARC_BRIGHTNESS 4.0f
/* A craft whose arcs weren't shown for this long starts again. */
#define ARC_FORGET_US 2000000u

typedef struct ArcFrame {
	float time;
	uint32_t page;
	float uv_xform[4]; /* from the picture, -0.5 to 0.5, to the page */
	float uv_rect[4];
} ArcFrame;

typedef struct HullArc {
	bool placed;
	uint64_t cycle; /* the play of the clip that it was placed for */
	TieHullDecal decal;
} HullArc;

typedef struct ArcCraft {
	bool active;
	uint16_t slot;
	uint32_t id;
	uint64_t start_us, seen_us;
	const AeronSceneMesh* mesh; /* that the arcs were placed on */
	HullArc arcs[ARCS_PER_CRAFT];
} ArcCraft;

static struct {
	bool tried;
	AeronTexture* texture; /* NULL when not loaded */
	uint32_t max_lod;
	uint64_t duration_us;
	uint32_t frame_count;
	ArcFrame frames[ARC_MAX_FRAMES];
	ArcCraft craft[ARC_MAX_CRAFT];
	uint32_t rng;
} g_arcs;

/* The arcs' own generator: the engine's must not be used, or the game would change. */
static float HullArcs_Random(void) {
	uint32_t x = g_arcs.rng ? g_arcs.rng : 0x9E3779B9u;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	g_arcs.rng = x;
	return (float)(x >> 8) * (1.0f / 16777216.0f);
}

/* ---- Loading -------------------------------------------------------------- */

static bool HullArcs_ReadInts(const AeronConfigNode* node, int count, int* out) {
	if (!node || AeronConfigNode_SequenceCount(node) != (size_t)count)
		return false;
	for (int i = 0; i < count; ++i)
		out[i] = (int)AeronConfigNode_Int(AeronConfigNode_SequenceGet(node, (size_t)i), INT32_MIN);
	return true;
}

/* Reads the frames of the flat flipbook: which rectangle of which page each one is, and its place in the picture. */
static bool HullArcs_ReadFrames(const AeronConfigNode* root, int page_size, int pages) {
	int picture[2];
	const AeronConfigNode* list = AeronConfigNode_MapGet(root, "frames");
	const size_t count = list ? AeronConfigNode_SequenceCount(list) : 0;
	const double duration = AeronConfigNode_Float(AeronConfigNode_MapGet(root, "duration_s"), 0.0);
	if (!HullArcs_ReadInts(AeronConfigNode_MapGet(root, "pixels"), 2, picture) || picture[0] <= 0 || picture[1] <= 0 ||
		count == 0 || count > ARC_MAX_FRAMES || !(duration > 0.01 && duration < 60.0))
		return false;
	const float page = (float)page_size;
	for (size_t f = 0; f < count; ++f) {
		const AeronConfigNode* node = AeronConfigNode_SequenceGet(list, f);
		int rect[4], at[2];
		const int layer = (int)AeronConfigNode_Int(AeronConfigNode_MapGet(node, "page"), -1);
		if (!HullArcs_ReadInts(AeronConfigNode_MapGet(node, "rect"), 4, rect) ||
			!HullArcs_ReadInts(AeronConfigNode_MapGet(node, "at"), 2, at) || layer < 0 || layer >= pages)
			return false;
		ArcFrame* frame = &g_arcs.frames[f];
		frame->time = (float)AeronConfigNode_Float(AeronConfigNode_MapGet(node, "time"), 0.0);
		frame->page = (uint32_t)layer;
		for (int axis = 0; axis < 2; ++axis) {
			if (rect[axis] < 0 || rect[2 + axis] < 2 || rect[2 + axis] > page_size - rect[axis])
				return false;
			frame->uv_xform[axis] = (0.5f * (float)picture[axis] - (float)at[axis] + (float)rect[axis]) / page;
			frame->uv_xform[2 + axis] = (float)picture[axis] / page;
			/* half a texel in, so that nothing of the pictures beside it shows */
			frame->uv_rect[axis] = ((float)rect[axis] + 0.5f) / page;
			frame->uv_rect[2 + axis] = ((float)(rect[axis] + rect[2 + axis]) - 0.5f) / page;
		}
	}
	g_arcs.frame_count = (uint32_t)count;
	g_arcs.duration_us = (uint64_t)(duration * 1e6);
	return true;
}

/* Uploads the pages. They are loaded a second time because the explosions' pool doesn't give its texture. */
static AeronTexture* HullArcs_Upload(const Ktx2* ktx) {
	AeronCommandBuffer* cmd = Aeron_AcquireCommandBuffer();
	if (!cmd)
		return NULL;
	AeronTexture* texture = Aeron_ImageUploadKtx2Array(cmd, ktx, ARC_COLOUR);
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

bool TieHullArcs_Prepare(void) {
	AeronVfs* vfs = TieRemasteredMode_Active() ? TieRemasteredSky_Vfs() : NULL;
	if (g_arcs.tried || !vfs)
		return g_arcs.texture != NULL;
	g_arcs.tried = true;
	uint8_t* bytes = NULL;
	size_t size = 0;
	/* An import from before the arcs doesn't have them. */
	if (!AeronVfs_ReadAll(vfs, AERON_VFS_ROOT_ASSET, ARC_COLOUR, ARC_MAX_BYTES, &bytes, &size)) {
		Aeron_LogInfo("tie.remastered", "no %s in the Remastered folder; using the original electric arcs", ARC_COLOUR);
		return false;
	}
	AeronConfigFile* yaml = NULL;
	Ktx2* ktx = ktx2_open_mem(bytes, size, ARC_COLOUR);
	const int layers = ktx ? ktx2_layer_count(ktx) : 0; /* 0 when it isn't an array: one page */
	if (ktx && ktx2_face_count(ktx) == 1 && ktx2_width(ktx) == ktx2_height(ktx) &&
		AeronConfigFile_LoadYaml(vfs, AERON_VFS_ROOT_ASSET, ARC_YAML, &yaml) &&
		HullArcs_ReadFrames(AeronConfigFile_Root(yaml), ktx2_width(ktx), layers > 0 ? layers : 1)) {
		g_arcs.max_lod = (uint32_t)(ktx2_level_count(ktx) - 1);
		g_arcs.texture = HullArcs_Upload(ktx);
	}
	AeronConfigFile_Destroy(yaml);
	ktx2_close(ktx);
	free(bytes);
	if (!g_arcs.texture)
		Aeron_LogWarn("tie.remastered", "cannot load %s; the electric arcs stay flat", ARC_COLOUR);
	return g_arcs.texture != NULL;
}

void TieHullArcs_Reset(void) {
	for (int c = 0; c < ARC_MAX_CRAFT; ++c)
		for (int a = 0; a < ARCS_PER_CRAFT; ++a)
			TieHullDecal_Free(&g_arcs.craft[c].arcs[a].decal);
	memset(g_arcs.craft, 0, sizeof g_arcs.craft);
}

void TieHullArcs_Release(void) {
	TieHullArcs_Reset();
	if (g_arcs.texture)
		Aeron_DestroyTexture(g_arcs.texture);
	memset(&g_arcs, 0, sizeof g_arcs);
}

/* ---- Placing an arc ------------------------------------------------------- */

/* Picks a point of the hull that is left, any part of its surface with the same chance, and moves it out to the
 * outermost surface there, so that no arc is lost inside the craft. `size` is the largest side of what is left. */
static bool HullArcs_PickPoint(const TieHull* hull, float point[3], float normal[3], float* size) {
	const uint32_t count = TieHull_TriangleCount(hull);
	float low[3] = { FLT_MAX, FLT_MAX, FLT_MAX }, high[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
	double total = 0.0;
	TieHullTriangle triangle;
	for (uint32_t t = 0; t < count; ++t) {
		if (!TieHull_Triangle(hull, t, &triangle))
			continue;
		total += triangle.area;
		for (int c = 0; c < 3; ++c)
			for (int j = 0; j < 3; ++j) {
				low[j] = fminf(low[j], triangle.pos[c][j]);
				high[j] = fmaxf(high[j], triangle.pos[c][j]);
			}
	}
	if (!(total > 0.0))
		return false;
	*size = fmaxf(high[0] - low[0], fmaxf(high[1] - low[1], high[2] - low[2]));

	double left = total * (double)HullArcs_Random();
	float a = HullArcs_Random(), b = HullArcs_Random();
	if (a + b > 1.0f) {
		a = 1.0f - a;
		b = 1.0f - b;
	}
	for (uint32_t t = 0; t < count; ++t) {
		if (!TieHull_Triangle(hull, t, &triangle))
			continue;
		/* rounding may leave a little past the last triangle: then that one stays */
		for (int j = 0; j < 3; ++j) {
			const float corner = triangle.pos[0][j];
			point[j] = corner + a * (triangle.pos[1][j] - corner) + b * (triangle.pos[2][j] - corner);
			normal[j] = triangle.normal[j];
		}
		left -= triangle.area;
		if (left <= 0.0)
			break;
	}

	float outermost = 0.0f, out_normal[3] = { normal[0], normal[1], normal[2] };
	for (uint32_t t = 0; t < count; ++t) {
		if (!TieHull_Triangle(hull, t, &triangle) || TieHull_Dot(triangle.normal, normal) <= TIE_HULL_MIN_FACING)
			continue;
		const float along = TieHull_LineHit(&triangle, point, normal);
		if (along > outermost) {
			outermost = along;
			memcpy(out_normal, triangle.normal, sizeof out_normal);
		}
	}
	for (int j = 0; j < 3; ++j)
		point[j] += outermost * normal[j];
	memcpy(normal, out_normal, sizeof out_normal);
	return true;
}

/* Gives an arc a new place, size and roll. Its picture is projected on the hull along the direction that the hull
 * faces at its point. */
static void HullArcs_Place(HullArc* arc, const TieHull* hull) {
	float point[3], normal[3], size;
	arc->decal.count = 0;
	if (!HullArcs_PickPoint(hull, point, normal, &size))
		return;
	const float width = size * (ARC_WIDTH_MIN + (ARC_WIDTH_MAX - ARC_WIDTH_MIN) * HullArcs_Random());
	TieHullDecal_Paint(&arc->decal, hull, point, normal, width, 6.2831853f * HullArcs_Random());
}

/* ---- The craft that have arcs --------------------------------------------- */

static ArcCraft* HullArcs_Find(const TieFlightObjectState* craft) {
	for (int c = 0; c < ARC_MAX_CRAFT; ++c) {
		ArcCraft* s = &g_arcs.craft[c];
		if (s->active && s->slot == craft->slot && s->id == craft->id)
			return s;
	}
	return NULL;
}

bool TieHullArcs_Touch(const TieFlightObjectState* craft, uint64_t clock_us) {
	ArcCraft* const found = HullArcs_Find(craft);
	if (craft->genus == TIE_GENUS_EXPLOSION) /* it keeps the slot and the id of the craft */
		return found != NULL;
	const TieRemasteredShip* ship = TieRemasteredShips_Get(craft->ship_idx);
	if (!ship || !g_arcs.texture || !ship->mesh->cpu_vertices || !ship->mesh->cpu_indices)
		return false;
	ArcCraft* s = found;
	for (int c = 0; c < ARC_MAX_CRAFT && !s; ++c) {
		ArcCraft* old = &g_arcs.craft[c];
		if (!old->active || clock_us < old->seen_us || clock_us - old->seen_us > ARC_FORGET_US)
			s = old;
	}
	if (!s)
		return false;
	if (!found || s->mesh != ship->mesh || clock_us < s->seen_us || clock_us - s->seen_us > ARC_FORGET_US) {
		for (int a = 0; a < ARCS_PER_CRAFT; ++a)
			s->arcs[a].placed = false; /* the memory of its triangles is used again */
		s->active = true;
		s->slot = craft->slot;
		s->id = craft->id;
		s->mesh = ship->mesh;
		s->start_us = clock_us;
	}
	s->seen_us = clock_us;
	return true;
}

bool TieHullArcs_Submit(AeronScene3D* scene, const TieFlightObjectState* craft, const TieRemasteredShip* ship,
						const AeronSceneMeshInstance* instance, uint64_t clock_us) {
	ArcCraft* s = HullArcs_Find(craft);
	if (!s || s->seen_us != clock_us || s->mesh != ship->mesh)
		return false;
	for (int a = 0; a < ARCS_PER_CRAFT; ++a) {
		/* The arcs start one after another, and each plays its clip again and again, every time in a new place. */
		const uint64_t start = s->start_us + (uint64_t)a * g_arcs.duration_us / ARCS_PER_CRAFT;
		if (clock_us < start)
			continue;
		HullArc* arc = &s->arcs[a];
		const uint64_t cycle = (clock_us - start) / g_arcs.duration_us;
		if (!arc->placed || arc->cycle != cycle) {
			arc->placed = true;
			arc->cycle = cycle;
			HullArcs_Place(arc, &(TieHull) { ship->mesh, instance->mesh_table });
		}
		if (arc->decal.count == 0)
			continue;
		const float t = (float)((clock_us - start) % g_arcs.duration_us) * 1e-6f;
		uint32_t f = 0;
		while (f + 1 < g_arcs.frame_count && g_arcs.frames[f + 1].time <= t)
			++f;
		const ArcFrame* frame = &g_arcs.frames[f];
		AeronSceneMeshOverlayDesc d;
		memset(&d, 0, sizeof d);
		d.vertices = arc->decal.vertices;
		d.vertex_count = arc->decal.count;
		d.texture_array = g_arcs.texture;
		d.texture_layer = frame->page;
		d.texture_max_lod = g_arcs.max_lod;
		memcpy(d.transform, instance->transform, sizeof d.transform);
		d.mesh_table = instance->mesh_table;
		memcpy(d.uv_xform, frame->uv_xform, sizeof d.uv_xform);
		memcpy(d.uv_rect, frame->uv_rect, sizeof d.uv_rect);
		d.color[0] = d.color[1] = d.color[2] = ARC_BRIGHTNESS;
		d.color[3] = 1.0f;
		d.depth_bias_view = ARC_DEPTH_BIAS;
		d.blend = AERON_SCENE_MESH_OVERLAY_BLEND_PMA;
		d.cull_mode = (uint8_t)instance->cull_mode;
		AeronScene_AddMeshOverlay(scene, &d);
	}
	return true;
}
