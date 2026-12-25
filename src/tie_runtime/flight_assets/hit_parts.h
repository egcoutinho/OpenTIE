#ifndef TIE_RUNTIME_FLIGHT_ASSETS_HIT_PARTS_H
#define TIE_RUNTIME_FLIGHT_ASSETS_HIT_PARTS_H

#include "tie_runtime/flight_assets/model_types.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Where shots count on the few big-ship parts that Remastered mode draws far from the original, such as the shield
 * domes of the Star Destroyers.
 *
 * A second view of the flight model, with those parts moved and sized to the place where they are drawn. Everything
 * else is shared with the original view, which must outlive this one. TieFlightTiming_RemasteredHits() tells which
 * of the two a flight uses. */
typedef struct TieHitParts {
	TieFlightModelView view;
	TieModelMeshView* meshes;
	TieModelVec3f* positions;
	TieModelCollisionFace* faces;
	TieModelCollisionVertexSet* vertex_sets;
} TieHitParts;

/* Whether some part of `species` counts somewhere else. */
bool TieHitParts_Has(uint16_t species);
/* Builds the view. False, with nothing to free, when no part moves, the model isn't the known one or memory runs out. */
bool TieHitParts_Build(const TieFlightModelView* original, TieHitParts* out);
void TieHitParts_Free(TieHitParts* parts);

#ifdef __cplusplus
}
#endif

#endif
