#include "tie_remaster/flight/hull_marks.h"

#include "aeron/asset/opt_model.h"
#include "aeron/scene/mesh_overlay.h"
#include "tie_remaster/flight/hull_decal.h"
#include "tie_remaster/flight/remastered_effects.h"
#include "tie_remaster/flight/render_math.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* Each mark is an overlay, and a scene takes 64 of them, which the electric arcs share. */
#define MARK_MAX 32
/* A mark is never wider than this share of the ship's largest side. */
#define MARK_MAX_SHARE 0.20f
#define MARK_DEPTH_BIAS 0.05f /* OpenXWA's */
/* A mark that is narrower than this on the screen isn't drawn, so that a far ship keeps its levels of detail. */
#define MARK_MIN_PIXELS 4.0f
/* The hull is looked for from this far before the place of the hit, in metres, or from where the shot was a tick
 * earlier. */
#define MARK_BACK_M 10.0f

/* OpenXWA's sizes and pictures by the damage of the shot (GlowMark_AllocAnimatedPatch). The game's shot weights have
 * the same scale. The classic square is 500 / uv_scale OPT units wide and shows 0.35 of the picture's width, and
 * OpenXWA draws the rest of the picture around it. The pictures are blast_mark.<n>. */
typedef struct MarkSize {
	uint32_t weight_below;
	float uv_scale;
	int first; /* the picture is this one or one of the three after it */
} MarkSize;

static const MarkSize kMarkSizes[] = {
	{ 499, 4.0f, 1 },	   { 1000, 2.0f, 1 },	{ 2000, 1.75f, 4 },
	{ 9000, 1.5f, 4 }, { 15001, 1.25f, 8 }, { UINT32_MAX, 1.0f, 8 },
};
#define MARK_WIDTH_M (500.0f / (0.35f * AERON_OPT_UNITS_PER_METER))

typedef struct HullMark {
	bool active;
	uint16_t slot;
	uint32_t id;
	uint32_t serial; /* of its hit: the lowest is the oldest */
	uint32_t look;	 /* a random number that is the same when the mission is replayed */
	int picture;	 /* n of blast_mark.<n> */
	float width;	 /* in metres, before the limit of the ship's size */
	/* The shot, in the craft's own frame, in metres: a point near the hull and the way it goes in a tick. */
	float point[3], way[3];
	const AeronSceneMesh* mesh; /* that it was placed on, or NULL */
	float place[3];				/* where on that mesh */
	float placed_width;
	TieHullDecal decal;
} HullMark;

static struct {
	bool started; /* the hits of the first frame aren't taken: they may be of an earlier flight */
	uint32_t serial; /* of the last hit that was taken */
	HullMark marks[MARK_MAX];
} g_marks;

/* An integer hash (lowbias32), as OpenXWA's mark_hash. */
static uint32_t HullMarks_Hash(uint32_t x) {
	x ^= x >> 16;
	x *= 0x7FEB352Du;
	x ^= x >> 15;
	x *= 0x846CA68Bu;
	x ^= x >> 16;
	return x;
}

/* A number from 0 to 1 that depends on the mark and on `what` it is for. */
static float HullMarks_Random(const HullMark* mark, uint32_t what) {
	return (float)(HullMarks_Hash(mark->look + what * 0x9E3779B9u) >> 8) * (1.0f / 16777216.0f);
}

/* ---- Taking the hits ------------------------------------------------------ */

static const TieFlightObjectState* HullMarks_Craft(const TieSnapshot* snap, uint16_t slot, uint32_t id) {
	for (uint16_t i = 0; i < snap->flight_count; ++i) {
		const TieFlightObjectState* craft = &snap->flights[i];
		if (craft->slot == slot) /* an explosion keeps the slot and the id of the craft */
			return craft->id == id && craft->genus != TIE_GENUS_EXPLOSION ? craft : NULL;
	}
	return NULL;
}

/* A vector of the world, in native units, in the craft's own frame, in metres: right, backward and up, as the
 * vertices of its model. */
static void HullMarks_ToCraft(const TieFlightObjectState* craft, const int32_t world[3], float out[3]) {
	float basis[9];
	TieRenderMath_QuaternionToRenderBasis(craft->ori, basis);
	for (int c = 0; c < 3; ++c)
		out[c] = (basis[c] * (float)world[0] + basis[3 + c] * (float)world[1] + basis[6 + c] * (float)world[2]) /
				 AERON_OPT_UNITS_PER_METER;
}

static void HullMarks_Add(const TieFlightObjectState* craft, const TieHullHit* hit) {
	HullMark* mark = &g_marks.marks[0];
	for (int m = 0; m < MARK_MAX && mark->active; ++m) {
		HullMark* other = &g_marks.marks[m];
		if (!other->active || other->serial < mark->serial)
			mark = other;
	}
	const MarkSize* size = kMarkSizes;
	while (hit->weight >= size->weight_below)
		++size;
	uint32_t n = hit->look & 3;
	if (size->first == 1 && n == 3) /* the light shots have three pictures, and now and then a warhead's */
		n = 3 + (hit->look >> 2 & 3);
	const TieHullDecal decal = mark->decal; /* its memory is used again */
	*mark = (HullMark) {
		.active = true,
		.slot = craft->slot,
		.id = craft->id,
		.serial = hit->serial,
		.look = HullMarks_Hash(hit->look),
		.picture = size->first + (int)n,
		.width = MARK_WIDTH_M / size->uv_scale,
		.decal = decal,
	};
	HullMarks_ToCraft(craft, hit->point, mark->point);
	HullMarks_ToCraft(craft, hit->way, mark->way);
}

void TieHullMarks_Update(const TieSnapshot* snap) {
	for (int m = 0; m < MARK_MAX; ++m) {
		HullMark* mark = &g_marks.marks[m];
		if (mark->active &&
			(mark->serial <= snap->hull_hit_void || !HullMarks_Craft(snap, mark->slot, mark->id)))
			mark->active = false;
	}
	for (uint16_t h = 0; h < snap->hull_hit_count; ++h) {
		const TieHullHit* hit = &snap->hull_hits[h];
		if (hit->serial <= g_marks.serial || hit->serial <= snap->hull_hit_void)
			continue;
		g_marks.serial = hit->serial;
		const TieFlightObjectState* craft =
			g_marks.started ? HullMarks_Craft(snap, hit->craft_slot, hit->craft_id) : NULL;
		if (craft && TieRemasteredEffects_Data() && TieRemasteredShips_Get(craft->ship_idx))
			HullMarks_Add(craft, hit);
	}
	g_marks.started = true;
}

void TieHullMarks_Reset(void) {
	for (int m = 0; m < MARK_MAX; ++m)
		TieHullDecal_Free(&g_marks.marks[m].decal);
	memset(&g_marks, 0, sizeof g_marks);
}

/* ---- Placing a mark ------------------------------------------------------- */

/* The point of the triangle that is nearest to `p` (Ericson, Real-Time Collision Detection, 5.1.5). */
static void HullMarks_NearestPoint(const TieHullTriangle* triangle, const float p[3], float out[3]) {
	const float *a = triangle->pos[0], *b = triangle->pos[1], *c = triangle->pos[2];
	float ab[3], ac[3], ap[3], bp[3], cp[3];
	for (int j = 0; j < 3; ++j) {
		ab[j] = b[j] - a[j];
		ac[j] = c[j] - a[j];
		ap[j] = p[j] - a[j];
		bp[j] = p[j] - b[j];
		cp[j] = p[j] - c[j];
	}
	const float d1 = TieHull_Dot(ab, ap), d2 = TieHull_Dot(ac, ap);
	const float d3 = TieHull_Dot(ab, bp), d4 = TieHull_Dot(ac, bp);
	const float d5 = TieHull_Dot(ab, cp), d6 = TieHull_Dot(ac, cp);
	const float va = d3 * d6 - d5 * d4, vb = d5 * d2 - d1 * d6, vc = d1 * d4 - d3 * d2;
	float v = 0.0f, w = 0.0f; /* the point is a + v * ab + w * ac */
	if (d1 <= 0.0f && d2 <= 0.0f) {
		/* the corner a */
	} else if (d3 >= 0.0f && d4 <= d3) {
		v = 1.0f;
	} else if (d6 >= 0.0f && d5 <= d6) {
		w = 1.0f;
	} else if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) {
		v = d1 / (d1 - d3);
	} else if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) {
		w = d2 / (d2 - d6);
	} else if (va <= 0.0f && d4 - d3 >= 0.0f && d5 - d6 >= 0.0f) {
		w = (d4 - d3) / (d4 - d3 + d5 - d6);
		v = 1.0f - w;
	} else {
		v = vb / (va + vb + vc);
		w = vc / (va + vb + vc);
	}
	for (int j = 0; j < 3; ++j)
		out[j] = a[j] + v * ab[j] + w * ac[j];
}

/* Finds where the shot meets the hull: the first face on its way that looks at it. The game hits the small craft in a
 * box and the large ones in their own hull, so the drawn hull is a little before or after `point`. When the shot
 * passes beside it, or the hull is farther than `reach`, the nearest point of the hull is taken. */
static bool HullMarks_FindPlace(const TieHull* hull, const float point[3], const float way[3], float reach,
								float place[3], float normal[3]) {
	const float length = sqrtf(TieHull_Dot(way, way));
	const float back = fminf(reach, fmaxf(length, MARK_BACK_M));
	float from[3], direction[3];
	for (int j = 0; j < 3; ++j) {
		direction[j] = length > 0.0f ? way[j] / length : 0.0f;
		from[j] = point[j] - back * direction[j];
	}
	float first = back + reach, nearest = FLT_MAX;
	bool found = false;
	const uint32_t count = TieHull_TriangleCount(hull);
	for (uint32_t t = 0; t < count; ++t) {
		TieHullTriangle triangle;
		if (!TieHull_Triangle(hull, t, &triangle))
			continue;
		if (length > 0.0f && TieHull_Dot(triangle.normal, direction) < 0.0f) {
			const float along = TieHull_LineHit(&triangle, from, direction);
			if (along >= 0.0f && along <= first) {
				found = true;
				first = along;
				for (int j = 0; j < 3; ++j)
					place[j] = from[j] + along * direction[j];
				memcpy(normal, triangle.normal, sizeof triangle.normal);
			}
		}
		if (found)
			continue;
		float at[3], away[3];
		HullMarks_NearestPoint(&triangle, point, at);
		for (int j = 0; j < 3; ++j)
			away[j] = at[j] - point[j];
		const float distance = TieHull_Dot(away, away);
		if (distance < nearest) {
			nearest = distance;
			memcpy(place, at, sizeof at);
			memcpy(normal, triangle.normal, sizeof triangle.normal);
		}
	}
	return found || nearest < FLT_MAX;
}

/* Takes a vector from the craft's frame to the mesh's. `local` turns by quarter turns and moves. */
static void HullMarks_ToMesh(const float local[16], const float craft[3], bool is_point, float out[3]) {
	for (int j = 0; j < 3; ++j) {
		out[j] = 0.0f;
		for (int i = 0; i < 3; ++i)
			out[j] += local[4 * i + j] * (craft[i] - (is_point ? local[4 * i + 3] : 0.0f));
	}
}

static void HullMarks_Place(HullMark* mark, const TieRemasteredShip* ship, const AeronSceneMeshTable* table) {
	const TieHull hull = { ship->mesh, table };
	float size = 0.0f, point[3], way[3], normal[3];
	for (int j = 0; j < 3; ++j)
		size = fmaxf(size, ship->mesh->bound_max[j] - ship->mesh->bound_min[j]);
	mark->mesh = ship->mesh;
	mark->placed_width = fminf(mark->width, MARK_MAX_SHARE * size);
	mark->decal.count = 0;
	HullMarks_ToMesh(ship->local, mark->point, true, point);
	HullMarks_ToMesh(ship->local, mark->way, false, way);
	if (HullMarks_FindPlace(&hull, point, way, 0.5f * size, mark->place, normal))
		TieHullDecal_Paint(&mark->decal, &hull, mark->place, normal, mark->placed_width,
						   6.2831853f * HullMarks_Random(mark, 1));
}

/* ---- Drawing -------------------------------------------------------------- */

/* About how wide the mark is on the screen, in pixels, when it is seen from the front. */
static float HullMarks_Pixels(const HullMark* mark, const float transform[16], const float view_proj[16],
							  int target_h) {
	float world[3];
	for (int i = 0; i < 3; ++i)
		world[i] = TieHull_Dot(&transform[4 * i], mark->place) + transform[4 * i + 3];
	const float width = mark->placed_width * AERON_OPT_UNITS_PER_METER;
	const float depth = TieHull_Dot(&view_proj[12], world) + view_proj[15];
	if (depth < -width)
		return 0.0f;
	const float focal = sqrtf(TieHull_Dot(&view_proj[4], &view_proj[4]));
	return 0.5f * (float)target_h * focal * width / fmaxf(depth, width);
}

/* The mark's picture now: each mark is at a moment of its own of the clip. */
static bool HullMarks_Picture(const HullMark* mark, uint64_t clock_us, AeronSceneMeshOverlayDesc* d) {
	const AeronEffectAtlas* atlas = TieRemasteredEffects_Atlas();
	const AeronEffectData* data = TieRemasteredEffects_Data();
	char name[32];
	AeronEffectImage image;
	snprintf(name, sizeof name, "blast_mark.%d", mark->picture);
	const int clip = data ? AeronEffectData_FindImage(data, name) : -1;
	const float page = (float)AeronEffectAtlas_PageSize(atlas);
	if (clip < 0 || !(page > 0.0f))
		return false;
	const double start = HullMarks_Random(mark, 2) * AeronEffectData_ImageDuration(data, clip);
	if (!AeronEffectData_ImageFrame(data, clip, start + (double)clock_us * 1e-6, &image) ||
		!image.present[AERON_EFFECT_LAYER])
		return false;
	d->texture_array = AeronEffectAtlas_Texture(atlas, AERON_EFFECT_LAYER);
	d->texture_layer = image.layer[AERON_EFFECT_LAYER];
	d->texture_max_lod = image.lod[AERON_EFFECT_LAYER];
	const uint32_t* rect = image.rect[AERON_EFFECT_LAYER];
	for (int axis = 0; axis < 2; ++axis) {
		const float start_px = (float)rect[axis], size_px = (float)rect[2 + axis];
		d->uv_xform[axis] = (start_px + 0.5f * size_px) / page;
		d->uv_xform[2 + axis] = size_px / page;
		/* half a texel in, so that nothing of the pictures beside it shows */
		d->uv_rect[axis] = (start_px + 0.5f) / page;
		d->uv_rect[2 + axis] = (start_px + size_px - 0.5f) / page;
	}
	return d->texture_array != NULL;
}

bool TieHullMarks_Submit(AeronScene3D* scene, const TieFlightObjectState* craft, const TieRemasteredShip* ship,
						 const AeronSceneMeshInstance* instance, const float view_proj[16], int target_h,
						 uint64_t clock_us) {
	bool any = false;
	for (int m = 0; m < MARK_MAX; ++m) {
		HullMark* mark = &g_marks.marks[m];
		if (!mark->active || mark->slot != craft->slot || mark->id != craft->id)
			continue;
		if (mark->mesh != ship->mesh)
			HullMarks_Place(mark, ship, instance->mesh_table);
		AeronSceneMeshOverlayDesc d;
		memset(&d, 0, sizeof d);
		if (mark->decal.count == 0 ||
			HullMarks_Pixels(mark, instance->transform, view_proj, target_h) < MARK_MIN_PIXELS ||
			!HullMarks_Picture(mark, clock_us, &d))
			continue;
		d.vertices = mark->decal.vertices;
		d.vertex_count = mark->decal.count;
		memcpy(d.transform, instance->transform, sizeof d.transform);
		d.mesh_table = instance->mesh_table;
		d.color[0] = d.color[1] = d.color[2] = d.color[3] = 1.0f;
		d.depth_bias_view = MARK_DEPTH_BIAS;
		d.blend = AERON_SCENE_MESH_OVERLAY_BLEND_PMA;
		d.cull_mode = (uint8_t)instance->cull_mode;
		d.lit = 1;
		AeronScene_AddMeshOverlay(scene, &d);
		any = true;
	}
	return any;
}
