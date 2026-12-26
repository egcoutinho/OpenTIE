#ifndef TIE_REMASTER_FLIGHT_HULL_DECAL_H
#define TIE_REMASTER_FLIGHT_HULL_DECAL_H

/* Pictures painted on the hull of a Remastered ship: the electric arcs (hull_arcs.c) and the blast marks
 * (hull_marks.c). A picture is projected on the triangles around a point that face the same way, and becomes a mesh
 * overlay that is drawn with the craft. */

#include <stdbool.h>
#include <stdint.h>

#include "aeron/scene/mesh.h"
#include "aeron/scene/mesh_overlay.h"
#include "aeron/scene/scene3d.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Only triangles within 70 degrees of the picture's direction: it would stretch over steeper ones. */
#define TIE_HULL_MIN_FACING 0.35f

/* The hull as it is drawn: the parts that `table` hides are left out, and those that it turns are where they are
 * drawn. `table` may be NULL. */
typedef struct TieHull {
	const AeronSceneMesh* mesh;
	const AeronSceneMeshTable* table;
} TieHull;

typedef struct TieHullTriangle {
	const AeronSceneMeshCpuVertex* v[3]; /* as they are in the mesh */
	float pos[3][3];					 /* where they are drawn, in the mesh's frame, in metres */
	float normal[3];					 /* the direction that the triangle faces */
	float area;							 /* twice the area */
} TieHullTriangle;

/* The overlay's triangles. Its picture goes from -0.5 to 0.5. */
typedef struct TieHullDecal {
	AeronSceneMeshOverlayVertex* vertices;
	uint32_t count, capacity;
} TieHullDecal;

float TieHull_Dot(const float a[3], const float b[3]);

uint32_t TieHull_TriangleCount(const TieHull* hull);

/* Reads triangle `t`. False when the craft doesn't show its part, or it has no area. */
bool TieHull_Triangle(const TieHull* hull, uint32_t t, TieHullTriangle* out);

/* How far along `direction` from `from` the line meets the triangle, in lengths of `direction`, or -FLT_MAX when it
 * doesn't. */
float TieHull_LineHit(const TieHullTriangle* triangle, const float from[3], const float direction[3]);

/* Paints a picture `width` metres wide at `point`, along the direction `normal`, turned by `roll`. It covers what is
 * up to a quarter of its width above and below the point. The triangles that were there are replaced. */
void TieHullDecal_Paint(TieHullDecal* decal, const TieHull* hull, const float point[3], const float normal[3],
						float width, float roll);

void TieHullDecal_Free(TieHullDecal* decal);

#ifdef __cplusplus
}
#endif

#endif
