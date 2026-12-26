#include "tie_remaster/flight/hull_decal.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* A picture covers what is up to this far above and below its point, as a share of its width. */
#define DECAL_DEPTH 0.25f

float TieHull_Dot(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static void Cross(const float a[3], const float b[3], float out[3]) {
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

static float Normalize(float v[3]) {
	const float length = sqrtf(TieHull_Dot(v, v));
	for (int j = 0; j < 3 && length > 0.0f; ++j)
		v[j] /= length;
	return length;
}

uint32_t TieHull_TriangleCount(const TieHull* hull) {
	return hull->mesh->cpu_vertices && hull->mesh->cpu_indices ? hull->mesh->index_count / 3 : 0;
}

bool TieHull_Triangle(const TieHull* hull, uint32_t t, TieHullTriangle* out) {
	const AeronSceneMesh* mesh = hull->mesh;
	const AeronSceneMeshTable* table = hull->table;
	for (int c = 0; c < 3; ++c)
		out->v[c] = &mesh->cpu_vertices[mesh->cpu_indices[3 * t + (uint32_t)c]];
	const uint32_t part = (uint32_t)out->v[0]->component;
	if (part >= mesh->component_count || (table && table->visibility_packed[part >> 2][part & 3] < 0.5f))
		return false;
	float e1[3], e2[3], smooth[3] = { 0.0f, 0.0f, 0.0f };
	for (int c = 0; c < 3; ++c) {
		const float *pos = out->v[c]->pos, *normal = out->v[c]->normal;
		for (int j = 0; j < 3; ++j) {
			const float* row = table ? table->rows[part][j] : NULL;
			out->pos[c][j] = row ? TieHull_Dot(row, pos) + row[3] : pos[j];
			smooth[j] += row ? TieHull_Dot(row, normal) : normal[j];
		}
	}
	for (int j = 0; j < 3; ++j) {
		e1[j] = out->pos[1][j] - out->pos[0][j];
		e2[j] = out->pos[2][j] - out->pos[0][j];
	}
	Cross(e1, e2, out->normal);
	out->area = Normalize(out->normal);
	if (!(out->area > 1e-8f))
		return false;
	/* The vertices' normals say which of its two sides is the outer one. */
	const bool inward = TieHull_Dot(out->normal, smooth) < 0.0f;
	for (int j = 0; j < 3 && inward; ++j)
		out->normal[j] = -out->normal[j];
	return true;
}

float TieHull_LineHit(const TieHullTriangle* triangle, const float from[3], const float direction[3]) {
	float e1[3], e2[3], p[3], s[3], q[3];
	for (int j = 0; j < 3; ++j) {
		e1[j] = triangle->pos[1][j] - triangle->pos[0][j];
		e2[j] = triangle->pos[2][j] - triangle->pos[0][j];
		s[j] = from[j] - triangle->pos[0][j];
	}
	Cross(direction, e2, p);
	const float det = TieHull_Dot(e1, p);
	if (fabsf(det) < 1e-12f)
		return -FLT_MAX;
	const float u = TieHull_Dot(s, p) / det;
	Cross(s, e1, q);
	const float v = TieHull_Dot(direction, q) / det;
	return u < 0.0f || v < 0.0f || u + v > 1.0f ? -FLT_MAX : TieHull_Dot(e2, q) / det;
}

/* Room for one more triangle. */
static bool Reserve(TieHullDecal* decal) {
	if (decal->count + 3 <= decal->capacity)
		return true;
	const uint32_t capacity = decal->capacity ? 2 * decal->capacity : 192;
	AeronSceneMeshOverlayVertex* grown = realloc(decal->vertices, capacity * sizeof *grown);
	if (!grown)
		return false;
	decal->vertices = grown;
	decal->capacity = capacity;
	return true;
}

void TieHullDecal_Paint(TieHullDecal* decal, const TieHull* hull, const float point[3], const float normal[3],
						float width, float roll) {
	decal->count = 0;
	if (!(width > 0.0f))
		return;
	const float helper[3] = { fabsf(normal[0]) < 0.9f ? 1.0f : 0.0f, fabsf(normal[0]) < 0.9f ? 0.0f : 1.0f, 0.0f };
	float side[3], up[3], axis[2][3];
	Cross(normal, helper, side);
	Normalize(side);
	Cross(normal, side, up);
	for (int j = 0; j < 3; ++j) {
		axis[0][j] = (cosf(roll) * side[j] + sinf(roll) * up[j]) / width;
		axis[1][j] = (cosf(roll) * up[j] - sinf(roll) * side[j]) / width;
	}
	const uint32_t count = TieHull_TriangleCount(hull);
	for (uint32_t t = 0; t < count; ++t) {
		TieHullTriangle triangle;
		if (!TieHull_Triangle(hull, t, &triangle) || TieHull_Dot(triangle.normal, normal) <= TIE_HULL_MIN_FACING)
			continue;
		/* across, down and out, in widths from the point; the triangle is left out when it is all past one side */
		static const float limit[3] = { 0.5f, 0.5f, DECAL_DEPTH };
		float at[3][3];
		bool outside = false;
		for (int k = 0; k < 3; ++k) {
			float lowest = FLT_MAX, highest = -FLT_MAX;
			for (int c = 0; c < 3; ++c) {
				float d[3];
				for (int j = 0; j < 3; ++j)
					d[j] = triangle.pos[c][j] - point[j];
				at[c][k] = k < 2 ? TieHull_Dot(d, axis[k]) : TieHull_Dot(d, normal) / width;
				lowest = fminf(lowest, at[c][k]);
				highest = fmaxf(highest, at[c][k]);
			}
			outside |= lowest > limit[k] || highest < -limit[k];
		}
		if (outside)
			continue;
		if (!Reserve(decal))
			return;
		for (int c = 0; c < 3; ++c) {
			AeronSceneMeshOverlayVertex* v = &decal->vertices[decal->count++];
			/* As they are in the mesh: the scene turns the parts itself. */
			memcpy(v->pos, triangle.v[c]->pos, sizeof v->pos);
			memcpy(v->normal, triangle.v[c]->normal, sizeof v->normal);
			v->uv[0] = at[c][0];
			v->uv[1] = at[c][1];
			v->component = triangle.v[c]->component;
		}
	}
}

void TieHullDecal_Free(TieHullDecal* decal) {
	free(decal->vertices);
	memset(decal, 0, sizeof *decal);
}
