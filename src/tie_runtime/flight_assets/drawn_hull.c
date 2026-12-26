#include "tie_runtime/flight_assets/drawn_hull.h"

#include "aeron/collision/face_bvh.h"
#include "aeron/log.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define HULL_SPECIES_COUNT 161
#define HULL_MAX_PARTS 40
/* As in the original test: a point this close to a face touches it. */
#define HULL_TOUCH 10.0f
/* Closes the seams between faces. */
#define HULL_SEAM 0.5f
/* A part that can be shot off also gets the hits this near to it, up to 4 m and 1/150 of the ship: on a drawn hull that
 * lies a little over it, it couldn't be hit otherwise. */
#define HULL_MAX_MARGIN 164.0f
#define HULL_MARGIN_PER_EXTENT (1.0f / 150.0f)

/* Shots tried at each part from all around, and how many of them must count for it: 1 in 8 is about 1 in 4 from the side
 * where the part is. */
#define HULL_AIMED_SHOTS 96
#define HULL_AIMED_HITS 12
/* The reach grows by 1/4 a step, so up to 6 times. */
#define HULL_WIDEN_STEPS 8

/* What a part of the original looks like from outside: its drawn counterpart, or else its own faces. */
typedef struct HullPart {
	bool drawn;       /* has a drawn counterpart */
	bool destroyable; /* can be shot off: explosion type 2 */
	uint32_t first, count; /* its faces in TieDrawnHull.surfaces */
	TieModelBounds box;
	uint32_t main_count; /* the first faces: the piece nearest to the original's place, when there are several */
	TieModelBounds main_box;
	float reach; /* the hits within this distance are for this part */
} HullPart;

/* A gun that turns. Its faces come after those of the tree, at rest: the shot is turned back instead. */
typedef struct HullTurn {
	TieTurningPart part;
	uint32_t first, count;
	float radius; /* of the sphere around the pivot that holds it however it is turned */
} HullTurn;

struct TieDrawnHull {
	TieFlightModelView view;
	TieModelMeshView meshes[HULL_MAX_PARTS];
	uint32_t face_count;
	TieDrawnFace* faces;
	TieModelVec3f* normals; /* one per face, to the drawn side */
	uint32_t still_count;   /* the first faces: those that don't turn */
	AeronFaceBvh* bvh;      /* of the faces that don't turn */
	uint32_t turn_count;
	HullTurn* turns;
	HullPart parts[HULL_MAX_PARTS];
	TieModelVec3f* surfaces; /* three corners per face */
};

static struct {
	TieDrawnHullLoader loader;
	bool tried[HULL_SPECIES_COUNT];
	TieDrawnHull* hulls[HULL_SPECIES_COUNT];
	AeronFaceBvhScratch scratch;
} g_hulls;

/* ---- Geometry -------------------------------------------------------------- */

static TieModelVec3f Hull_Sub(TieModelVec3f a, TieModelVec3f b) {
	return (TieModelVec3f) { a.x - b.x, a.y - b.y, a.z - b.z };
}

static float Hull_Dot(TieModelVec3f a, TieModelVec3f b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

static TieModelVec3f Hull_Cross(TieModelVec3f a, TieModelVec3f b) {
	return (TieModelVec3f) { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}

/* a + b * t */
static TieModelVec3f Hull_Along(TieModelVec3f a, TieModelVec3f b, float t) {
	return (TieModelVec3f) { a.x + b.x * t, a.y + b.y * t, a.z + b.z * t };
}

static const TieModelBounds kHullEmptyBox = { { FLT_MAX, FLT_MAX, FLT_MAX }, { -FLT_MAX, -FLT_MAX, -FLT_MAX } };

static void Hull_GrowBox(TieModelBounds* box, TieModelVec3f p) {
	box->min = (TieModelVec3f) { fminf(box->min.x, p.x), fminf(box->min.y, p.y), fminf(box->min.z, p.z) };
	box->max = (TieModelVec3f) { fmaxf(box->max.x, p.x), fmaxf(box->max.y, p.y), fmaxf(box->max.z, p.z) };
}

static float Hull_BoxDistance(const TieModelBounds* box, TieModelVec3f p) {
	const TieModelVec3f out = { fmaxf(fmaxf(box->min.x - p.x, p.x - box->max.x), 0.0f),
								fmaxf(fmaxf(box->min.y - p.y, p.y - box->max.y), 0.0f),
								fmaxf(fmaxf(box->min.z - p.z, p.z - box->max.z), 0.0f) };
	return sqrtf(Hull_Dot(out, out));
}

/* The distance to the segment a, a + edge. */
static float Hull_EdgeDistance(TieModelVec3f a, TieModelVec3f edge, TieModelVec3f p) {
	const float length_sq = Hull_Dot(edge, edge);
	const TieModelVec3f to = Hull_Sub(p, a);
	const float t = length_sq > 0.0f ? fminf(fmaxf(Hull_Dot(to, edge) / length_sq, 0.0f), 1.0f) : 0.0f;
	const TieModelVec3f away = Hull_Sub(to, Hull_Along((TieModelVec3f) { 0 }, edge, t));
	return sqrtf(Hull_Dot(away, away));
}

/* The distance from a point to a triangle. */
static float Hull_FaceDistance(const TieModelVec3f v[3], TieModelVec3f p) {
	const TieModelVec3f edges[3] = { Hull_Sub(v[1], v[0]), Hull_Sub(v[2], v[1]), Hull_Sub(v[0], v[2]) };
	const TieModelVec3f normal = Hull_Cross(edges[0], edges[1]);
	const float normal_sq = Hull_Dot(normal, normal);
	bool above = normal_sq > 0.0f;
	for (int i = 0; above && i < 3; ++i)
		above = Hull_Dot(Hull_Cross(edges[i], Hull_Sub(p, v[i])), normal) >= 0.0f;
	if (above)
		return fabsf(Hull_Dot(Hull_Sub(p, v[0]), normal)) / sqrtf(normal_sq);
	return fminf(fminf(Hull_EdgeDistance(v[0], edges[0], p), Hull_EdgeDistance(v[1], edges[1], p)),
				 Hull_EdgeDistance(v[2], edges[2], p));
}

static float Hull_PartDistance(const TieDrawnHull* hull, const HullPart* part, TieModelVec3f p) {
	float distance = FLT_MAX;
	for (uint32_t f = 0; f < part->count; ++f)
		distance = fminf(distance, Hull_FaceDistance(&hull->surfaces[(part->first + f) * 3u], p));
	return distance;
}

/* ---- Hits ------------------------------------------------------------------ */

/* Whether the segment passes the drawn side of a face, and where. The segment starts in front of the face, or no more
 * than `behind` behind it, and goes towards it. */
static bool Hull_SweepFace(const TieDrawnHull* hull, uint32_t face, TieModelVec3f start, TieModelVec3f way,
						   float behind, float* fraction) {
	const TieModelVec3f* v = hull->faces[face].corners;
	const TieModelVec3f normal = hull->normals[face];
	const float height = Hull_Dot(Hull_Sub(start, v[0]), normal);
	const float drop = -Hull_Dot(way, normal);
	if (drop <= 0.0f || height < -behind || height - drop > HULL_TOUCH)
		return false;
	*fraction = fminf(fmaxf(height / drop, 0.0f), 1.0f);
	const TieModelVec3f point = Hull_Along(start, way, *fraction);
	for (int i = 0; i < 3; ++i) {
		const TieModelVec3f edge = Hull_Sub(v[(i + 1) % 3], v[i]);
		const TieModelVec3f inward = Hull_Cross(normal, edge);
		if (Hull_Dot(inward, Hull_Sub(point, v[i])) < -HULL_SEAM * sqrtf(Hull_Dot(edge, edge)))
			return false;
	}
	return true;
}

static bool Hull_PartHasHitPoints(const CraftData* craft, uint32_t part) {
	return !craft || craft->mesh_component_hp[part] != 0;
}

/* A part that was shot off isn't drawn. */
static bool Hull_FaceIsThere(const CraftData* craft, uint8_t part) {
	return part == TIE_DRAWN_HULL_NO_PART ||
		   (Hull_PartHasHitPoints(craft, part) && (!craft || craft->mesh_state[part] == MESH_STATE_VISIBLE));
}

/* The original part that a hit on the plain hull counts for, from 1, or 0 when all of them are gone. The parts that can
 * be shot off come first, each within its reach; the rest of the hull belongs to the nearest part. */
static int Hull_NearestPart(const TieDrawnHull* hull, const CraftData* craft, TieModelVec3f point) {
	float reached = 1.0f; /* the distance as a share of the reach */
	float nearest = FLT_MAX;
	int found_reached = 0;
	int found_nearest = 0;
	for (uint32_t i = 0; i < hull->view.mesh_count; ++i) {
		const HullPart* part = &hull->parts[i];
		if (part->count == 0 || !Hull_PartHasHitPoints(craft, i))
			continue;
		/* The faces of a drawn part were tested already: the hits next to it count only within its reach. */
		if (part->drawn && (part->reach == 0.0f || !Hull_FaceIsThere(craft, (uint8_t)i)))
			continue;
		const float limit = fmaxf(part->reach * reached, part->drawn || found_reached ? 0.0f : nearest);
		if (Hull_BoxDistance(&part->box, point) >= limit)
			continue;
		const float distance = Hull_PartDistance(hull, part, point);
		if (distance < part->reach * reached) {
			reached = distance / part->reach;
			found_reached = (int)i + 1;
		}
		if (!part->drawn && distance < nearest) {
			nearest = distance;
			found_nearest = (int)i + 1;
		}
	}
	return found_reached ? found_reached : found_nearest;
}

/* Looks for a face of the guns that the segment meets before *fraction. */
static uint32_t Hull_FirstTurningFace(const TieDrawnHull* hull, const FlightObject* ship, TieModelVec3f start,
									  TieModelVec3f end, float behind, float* fraction) {
	const CraftData* craft = ship ? ship->craft_ptr : NULL;
	const TieModelVec3f way = Hull_Sub(end, start);
	uint32_t hit = UINT32_MAX;
	for (uint32_t t = 0; t < hull->turn_count; ++t) {
		const HullTurn* turn = &hull->turns[t];
		const uint8_t original = turn->part.original;
		if (!Hull_FaceIsThere(craft, original) ||
			Hull_EdgeDistance(start, way, turn->part.pivot) > turn->radius + behind)
			continue;
		TieModelVec3f from = start;
		TieModelVec3f to = end;
		if (craft) {
			TieModelVec3f target;
			const bool aims = TieTurningPart_Target(ship, original, &target);
			const float angle = TieTurningPart_Angle(&turn->part, craft->mesh_rotation[original], aims ? &target : NULL);
			from = TieTurningPart_Turn(&turn->part, start, -angle);
			to = TieTurningPart_Turn(&turn->part, end, -angle);
		}
		for (uint32_t face = turn->first; face < turn->first + turn->count; ++face) {
			float at;
			if (Hull_SweepFace(hull, face, from, Hull_Sub(to, from), behind, &at) && at < *fraction) {
				*fraction = at;
				hit = face;
			}
		}
	}
	return hit;
}

/* The first face that the segment meets, or UINT32_MAX. */
static uint32_t Hull_FirstFace(const TieDrawnHull* hull, const FlightObject* ship, TieModelVec3f start,
							   TieModelVec3f end, float behind, float* fraction) {
	const CraftData* craft = ship ? ship->craft_ptr : NULL;
	const TieModelVec3f way = Hull_Sub(end, start);
	const uint32_t candidates = AeronFaceBvh_Collect(hull->bvh, (const float[3]) { start.x, start.y, start.z },
													 (const float[3]) { end.x, end.y, end.z }, behind,
													 &g_hulls.scratch);
	const bool all = candidates == UINT32_MAX; /* out of memory: test every face */
	const uint32_t count = all ? hull->still_count : candidates;
	uint32_t hit = UINT32_MAX;
	*fraction = 2.0f;
	for (uint32_t i = 0; i < count; ++i) {
		const uint32_t face = all ? i : g_hulls.scratch.indices[i];
		float at;
		if (Hull_FaceIsThere(craft, hull->faces[face].part) && Hull_SweepFace(hull, face, start, way, behind, &at) &&
			at < *fraction) {
			*fraction = at;
			hit = face;
		}
	}
	const uint32_t turning = Hull_FirstTurningFace(hull, ship, start, end, behind, fraction);
	return turning != UINT32_MAX ? turning : hit;
}

int TieDrawnHull_Sweep(const TieDrawnHull* hull, const FlightObject* ship, const TieModelVec3f* start,
					   const TieModelVec3f* end, float turned, float* fraction) {
	const uint32_t hit = Hull_FirstFace(hull, ship, *start, *end, fmaxf(turned, HULL_TOUCH), fraction);
	if (hit == UINT32_MAX)
		return 0;
	const uint8_t part = hull->faces[hit].part;
	if (part != TIE_DRAWN_HULL_NO_PART)
		return part + 1;
	return Hull_NearestPart(hull, ship ? ship->craft_ptr : NULL, Hull_Along(*start, Hull_Sub(*end, *start), *fraction));
}

/* ---- Building -------------------------------------------------------------- */

static void Hull_Free(TieDrawnHull* hull) {
	if (!hull)
		return;
	AeronFaceBvh_Free(hull->bvh);
	free(hull->faces);
	free(hull->normals);
	free(hull->turns);
	free(hull->surfaces);
	free(hull);
}

/* Puts the faces of the pieces that turn after the others, each piece together. */
static bool Hull_SortFaces(TieDrawnHull* hull, const TieDrawnModel* model) {
	hull->faces = malloc((model->face_count + 1u) * sizeof *hull->faces);
	hull->turns = calloc(model->turn_count + 1u, sizeof *hull->turns);
	if (!hull->faces || !hull->turns)
		return false;
	uint8_t turn_of[256] = { 0 }; /* by piece, from 1 */
	for (uint32_t t = 0; t < model->turn_count; ++t) {
		hull->turns[t].part = model->turns[t];
		turn_of[model->turns[t].part] = (uint8_t)(t + 1u);
	}
	hull->turn_count = model->turn_count;
	for (uint32_t t = 0; t <= model->turn_count; ++t)
		for (uint32_t f = 0; f < model->face_count; ++f)
			if (turn_of[model->faces[f].piece] == t)
				hull->faces[hull->face_count++] = model->faces[f];
	return true;
}

/* Finds the faces of the pieces that turn. */
static void Hull_BuildTurns(TieDrawnHull* hull) {
	hull->still_count = hull->face_count;
	for (uint32_t t = 0; t < hull->turn_count; ++t) {
		HullTurn* turn = &hull->turns[t];
		float radius_sq = 0.0f;
		for (uint32_t f = 0; f < hull->face_count; ++f) {
			if (hull->faces[f].piece != turn->part.part)
				continue;
			if (turn->count++ == 0)
				turn->first = f;
			for (int corner = 0; corner < 3; ++corner) {
				const TieModelVec3f away = Hull_Sub(hull->faces[f].corners[corner], turn->part.pivot);
				radius_sq = fmaxf(radius_sq, Hull_Dot(away, away));
			}
		}
		turn->radius = sqrtf(radius_sq);
		hull->still_count -= turn->count;
	}
}

/* The normals, without the faces that are too thin to have one or name a part that the original hasn't, and the tree
 * that finds the faces near a segment. */
static bool Hull_BuildFaces(TieDrawnHull* hull) {
	hull->normals = malloc((hull->face_count + 1u) * sizeof *hull->normals);
	if (!hull->normals)
		return false;
	uint32_t kept = 0;
	for (uint32_t f = 0; f < hull->face_count; ++f) {
		const TieDrawnFace face = hull->faces[f];
		const TieModelVec3f normal = Hull_Cross(Hull_Sub(face.corners[1], face.corners[0]),
												Hull_Sub(face.corners[2], face.corners[0]));
		const float length = sqrtf(Hull_Dot(normal, normal));
		if (!(length > 1e-3f) || (face.part != TIE_DRAWN_HULL_NO_PART && face.part >= hull->view.mesh_count))
			continue;
		hull->faces[kept] = face;
		hull->normals[kept++] = Hull_Along((TieModelVec3f) { 0 }, normal, 1.0f / length);
	}
	hull->face_count = kept;
	Hull_BuildTurns(hull);

	const uint32_t still = hull->still_count;
	TieModelVec3f* corners = malloc((still * 3u + 1u) * sizeof *corners);
	uint32_t* indices = malloc((still * 3u + 1u) * sizeof *indices);
	if (corners && indices) {
		for (uint32_t i = 0; i < still * 3u; ++i) {
			corners[i] = hull->faces[i / 3u].corners[i % 3u];
			indices[i] = i;
		}
		hull->bvh = AeronFaceBvh_Build(&(AeronFaceBvhGeometry) {
			.positions = &corners[0].x,
			.position_stride = sizeof *corners,
			.position_count = still * 3u,
			.triangles = indices,
			.triangle_stride = 3u * sizeof *indices,
			.triangle_count = still,
			.normals = &hull->normals[0].x,
			.normal_stride = sizeof *hull->normals,
		});
	}
	free(corners);
	free(indices);
	return hull->bvh != NULL;
}

/* The original's own faces of part `i`, from its collision model. */
static const TieModelCollisionNode* Hull_OriginalFaces(const TieFlightModelView* original, uint32_t i) {
	for (uint32_t n = 0; n < original->collision_node_count; ++n) {
		const TieModelCollisionNode* node = &original->collision_nodes[n];
		if (node->kind == 1 && node->vertex_set == (int32_t)i)
			return node;
	}
	return NULL;
}

/* The piece of the drawn model that lies nearest to the place of the original part `i`, or -1. */
static int Hull_MainPiece(const TieDrawnHull* hull, const TieFlightModelView* original, uint32_t i) {
	const TieModelBounds* place = &original->meshes[i].bounds;
	const TieModelVec3f center = Hull_Along(place->min, Hull_Sub(place->max, place->min), 0.5f);
	float nearest = FLT_MAX;
	int main_piece = -1;
	/* The faces of a piece follow each other. */
	for (uint32_t f = 0; f < hull->face_count;) {
		const TieDrawnFace* first = &hull->faces[f];
		TieModelBounds box = kHullEmptyBox;
		for (; f < hull->face_count && hull->faces[f].piece == first->piece; ++f)
			for (int corner = 0; corner < 3; ++corner)
				Hull_GrowBox(&box, hull->faces[f].corners[corner]);
		const TieModelVec3f away = Hull_Sub(Hull_Along(box.min, Hull_Sub(box.max, box.min), 0.5f), center);
		if (first->part == i && Hull_Dot(away, away) < nearest) {
			nearest = Hull_Dot(away, away);
			main_piece = first->piece;
		}
	}
	return main_piece;
}

static uint32_t Hull_AddDrawnFaces(TieDrawnHull* hull, uint32_t part, int main_piece, bool main, uint32_t written) {
	for (uint32_t f = 0; f < hull->face_count; ++f)
		if (hull->faces[f].part == part && (hull->faces[f].piece == main_piece) == main)
			memcpy(&hull->surfaces[3u * written++], hull->faces[f].corners, sizeof hull->faces[f].corners);
	return written;
}

static uint32_t Hull_AddOriginalFaces(TieDrawnHull* hull, const TieFlightModelView* original, uint32_t part,
									  uint32_t written) {
	const TieModelCollisionNode* node = Hull_OriginalFaces(original, part);
	/* The original test passes over the parts without a descriptor. */
	if (!node || !original->meshes[part].has_descriptor)
		return written;
	const TieModelVec3f* vertices = original->collision_vertex_sets[part].vertices;
	for (uint32_t f = node->first_face; f < node->first_face + node->face_count; ++f, ++written)
		for (int corner = 0; corner < 3; ++corner)
			hull->surfaces[3u * written + corner] = vertices[original->collision_faces[f].vertex_indices[corner]];
	return written;
}

/* Collects what each part looks like from outside. */
static bool Hull_BuildParts(TieDrawnHull* hull, const TieFlightModelView* original) {
	hull->surfaces = malloc(((size_t)hull->face_count + original->collision_face_count + 1u) * 3u *
							sizeof *hull->surfaces);
	if (!hull->surfaces)
		return false;
	uint32_t written = 0;
	for (uint32_t i = 0; i < original->mesh_count; ++i) {
		HullPart* part = &hull->parts[i];
		const int main_piece = Hull_MainPiece(hull, original, i);
		*part = (HullPart) { .drawn = main_piece >= 0,
							 .destroyable = (original->meshes[i].explosion_type & 2) != 0,
							 .first = written,
							 .box = kHullEmptyBox };
		written = part->drawn ? Hull_AddDrawnFaces(hull, i, main_piece, true, written)
							  : Hull_AddOriginalFaces(hull, original, i, written);
		part->main_count = written - part->first;
		for (uint32_t c = part->first * 3u; c < written * 3u; ++c)
			Hull_GrowBox(&part->box, hull->surfaces[c]);
		part->main_box = part->box;
		if (part->drawn)
			written = Hull_AddDrawnFaces(hull, i, main_piece, false, written);
		part->count = written - part->first;
		for (uint32_t c = (part->first + part->main_count) * 3u; c < written * 3u; ++c)
			Hull_GrowBox(&part->box, hull->surfaces[c]);
	}
	return true;
}

static int Hull_CompareFloats(const void* a, const void* b) {
	const float x = *(const float*)a;
	const float y = *(const float*)b;
	return (x > y) - (x < y);
}

/* Fires the shot `i` of HULL_AIMED_SHOTS, from all around, at the middle of a part. Returns the face that it meets, or
 * UINT32_MAX. */
static uint32_t Hull_AimedShot(const TieDrawnHull* hull, const HullPart* part, int i, TieModelVec3f* point) {
	const TieModelVec3f center = Hull_Along(part->main_box.min, Hull_Sub(part->main_box.max, part->main_box.min), 0.5f);
	const float range = 2.0f * hull->view.max_extent;
	/* A spiral from pole to pole spreads the directions evenly. */
	const float z = 1.0f - (2.0f * i + 1.0f) / HULL_AIMED_SHOTS;
	const float across = sqrtf(1.0f - z * z);
	const float turn = 2.39996323f * i; /* the golden angle */
	const TieModelVec3f from = { across * cosf(turn), across * sinf(turn), z };
	const TieModelVec3f start = Hull_Along(center, from, range);
	const TieModelVec3f end = Hull_Along(center, from, -range);
	float at;
	const uint32_t face = Hull_FirstFace(hull, NULL, start, end, HULL_TOUCH, &at);
	*point = Hull_Along(start, Hull_Sub(end, start), at);
	return face;
}

/* A part can lie well inside the drawn hull, mostly one of the original that isn't drawn. Shoots at it from all around
 * and returns the distance from the part within which HULL_AIMED_HITS of the shots land. */
static float Hull_PartReach(const TieDrawnHull* hull, const HullPart* part) {
	float distances[HULL_AIMED_SHOTS];
	int hits = 0;
	for (int i = 0; i < HULL_AIMED_SHOTS; ++i) {
		TieModelVec3f point;
		if (Hull_AimedShot(hull, part, i, &point) != UINT32_MAX)
			distances[hits++] = Hull_PartDistance(hull, part, point);
	}
	if (hits == 0)
		return 0.0f;
	qsort(distances, hits, sizeof *distances, Hull_CompareFloats);
	return distances[hits > HULL_AIMED_HITS ? HULL_AIMED_HITS - 1 : hits - 1];
}

/* A small part on top of a big one can lose the hits within its reach to that one. Widens the reach until at least half
 * of HULL_AIMED_HITS count for the part. */
static void Hull_WidenReach(TieDrawnHull* hull, uint32_t index) {
	HullPart* part = &hull->parts[index];
	for (int step = 0; step < HULL_WIDEN_STEPS; ++step) {
		int counted = 0;
		for (int i = 0; i < HULL_AIMED_SHOTS; ++i) {
			TieModelVec3f point;
			const uint32_t face = Hull_AimedShot(hull, part, i, &point);
			if (face == UINT32_MAX)
				continue;
			const uint8_t drawn = hull->faces[face].part;
			const int hit = drawn != TIE_DRAWN_HULL_NO_PART ? drawn + 1 : Hull_NearestPart(hull, NULL, point);
			counted += hit == (int)index + 1;
		}
		if (counted * 2 >= HULL_AIMED_HITS)
			return;
		part->reach *= 1.25f;
	}
}

static TieDrawnHull* Hull_Build(const TieFlightModelView* original, const TieDrawnModel* model) {
	TieDrawnHull* hull = calloc(1, sizeof *hull);
	if (!hull)
		return NULL;
	hull->view = *original;
	if (!Hull_SortFaces(hull, model) || !Hull_BuildFaces(hull) || !Hull_BuildParts(hull, original)) {
		Hull_Free(hull);
		return NULL;
	}
	const float margin = fminf(original->max_extent * HULL_MARGIN_PER_EXTENT, HULL_MAX_MARGIN);
	memcpy(hull->meshes, original->meshes, original->mesh_count * sizeof *hull->meshes);
	for (uint32_t i = 0; i < original->mesh_count; ++i) {
		HullPart* part = &hull->parts[i];
		if (part->destroyable && part->count)
			part->reach = fmaxf(margin, Hull_PartReach(hull, part));
		if (!part->drawn)
			continue;
		TieModelMeshView* mesh = &hull->meshes[i];
		mesh->bounds = part->main_box;
		mesh->span = Hull_Sub(mesh->bounds.max, mesh->bounds.min);
		mesh->center = Hull_Along(mesh->bounds.min, mesh->span, 0.5f);
		mesh->vertices = &hull->surfaces[part->first * 3u];
		mesh->vertex_count = part->main_count * 3u;
	}
	for (uint32_t i = 0; i < original->mesh_count; ++i)
		if (hull->parts[i].reach > 0.0f)
			Hull_WidenReach(hull, i);
	hull->meshes[0].bounds = kHullEmptyBox;
	for (uint32_t f = 0; f < hull->face_count; ++f)
		for (int corner = 0; corner < 3; ++corner)
			Hull_GrowBox(&hull->meshes[0].bounds, hull->faces[f].corners[corner]);
	hull->view.meshes = hull->meshes;
	return hull;
}

/* ---- Hulls ----------------------------------------------------------------- */

void TieDrawnHull_SetLoader(TieDrawnHullLoader loader) { g_hulls.loader = loader; }

const TieDrawnHull* TieDrawnHull_Get(const TieFlightModelView* original) {
	const uint16_t species = original->model_type;
	if (species >= HULL_SPECIES_COUNT || !g_hulls.loader || original->mesh_count == 0 ||
		original->mesh_count > HULL_MAX_PARTS || original->max_extent <= TIE_DRAWN_HULL_MIN_EXTENT)
		return NULL;
	if (!g_hulls.tried[species]) {
		TieDrawnModel model = { 0 };
		g_hulls.tried[species] = true;
		if (g_hulls.loader(original, &model)) {
			g_hulls.hulls[species] = Hull_Build(original, &model);
			free(model.faces);
			free(model.turns);
			if (!g_hulls.hulls[species])
				Aeron_LogWarn("tie.assets", "species %u: no hull from its drawn model; shots hit the original one",
							  (unsigned)species);
		}
	}
	return g_hulls.hulls[species];
}

void TieDrawnHull_ReleaseAll(void) {
	for (uint32_t i = 0; i < HULL_SPECIES_COUNT; ++i) {
		Hull_Free(g_hulls.hulls[i]);
		g_hulls.hulls[i] = NULL;
		g_hulls.tried[i] = false;
	}
	AeronFaceBvhScratch_Free(&g_hulls.scratch);
}

const TieFlightModelView* TieDrawnHull_View(const TieDrawnHull* hull) { return &hull->view; }
