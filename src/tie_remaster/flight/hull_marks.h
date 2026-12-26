#ifndef TIE_REMASTER_FLIGHT_HULL_MARKS_H
#define TIE_REMASTER_FLIGHT_HULL_MARKS_H

/* TFTC-C's blast marks: the burnt holes that shots leave on a hull, as OpenXWA draws them (glow_marks.c).
 *
 * The game says which shots leave one (TieHullHit). A mark goes where the shot meets the Remastered ship, turns with
 * the craft and stays until the craft is gone or until newer marks take its place. The scene's lights shade it like
 * the hull, and the sparks inside it move. A craft that is drawn with its original model has none. */

#include <stdbool.h>
#include <stdint.h>

#include "aeron/scene/scene3d.h"
#include "tie_remaster/flight/remastered_ships.h"
#include "tie_runtime/snapshot/snapshot_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Takes the new hits of `snap`, and forgets the marks of the craft that are gone. Call it once per frame. */
void TieHullMarks_Update(const TieSnapshot* snap);

/* Adds the marks of `craft` to a scene in which `instance` draws it with `ship`. `view_proj` and `target_h` are the
 * view's, to leave out the marks that are too small to see. Returns whether it has added any: then the instance must
 * be drawn at full detail, because the marks are on the triangles of that level. The instance's mesh table must stay
 * as it is until the scene is rendered. */
bool TieHullMarks_Submit(AeronScene3D* scene, const TieFlightObjectState* craft, const TieRemasteredShip* ship,
						 const AeronSceneMeshInstance* instance, const float view_proj[16], int target_h,
						 uint64_t clock_us);

/* Forgets all marks. */
void TieHullMarks_Reset(void);

#ifdef __cplusplus
}
#endif

#endif
