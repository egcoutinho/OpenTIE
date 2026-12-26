#ifndef TIE_REMASTER_FLIGHT_HULL_ARCS_H
#define TIE_REMASTER_FLIGHT_HULL_ARCS_H

/* The blue electric arcs of a dying craft, painted on its hull as OpenXWA does
 * (GlowMark_QueueCraftDamageSurfaceEffects).
 *
 * The original draws one flat picture at the craft's centre. Here several arcs play at the same time, each at a point
 * of the parts that the craft still has, on the triangles around that point that face the same way. So they turn with
 * the craft and never float beside it. The pictures are TFTC-C's group 3005, which the explosions import already
 * wrote. A craft that is drawn with its original model keeps the flat picture (billboards.c). The targeting computer
 * needs none of this: it is empty while its target is dying. */

#include <stdbool.h>
#include <stdint.h>

#include "aeron/scene/scene3d.h"
#include "tie_remaster/flight/remastered_ships.h"
#include "tie_runtime/snapshot/snapshot_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Loads the pictures when Remastered mode is on and they weren't tried yet. No render pass may be open. Returns
 * whether they are loaded. */
bool TieHullArcs_Prepare(void);

/* Destroys the pictures and forgets the arcs, so that the next Prepare loads them again. */
void TieHullArcs_Release(void);

/* Forgets the arcs that are playing. */
void TieHullArcs_Reset(void);

/* The engine shows arcs on `craft` in the frame of `clock_us`. Returns false when they can't be painted on its hull:
 * then the flat picture is drawn. In the tick in which a craft blows up the engine still shows its arcs, but there is
 * no hull any more: if they were on the hull until then, this returns true and nothing is drawn. */
bool TieHullArcs_Touch(const TieFlightObjectState* craft, uint64_t clock_us);

/* Adds the arcs of `craft`, if it has any in the frame of `clock_us`, to a scene in which `instance` draws it with
 * `ship`. Returns whether it has: then the instance must be drawn at full detail, because the arcs are on the
 * triangles of that level. The instance's mesh table must stay as it is until the scene is rendered. */
bool TieHullArcs_Submit(AeronScene3D* scene, const TieFlightObjectState* craft, const TieRemasteredShip* ship,
						const AeronSceneMeshInstance* instance, uint64_t clock_us);

#ifdef __cplusplus
}
#endif

#endif
