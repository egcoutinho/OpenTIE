#ifndef TIE_REMASTER_FLIGHT_ENGINE_GLOWS_H
#define TIE_REMASTER_FLIGHT_ENGINE_GLOWS_H

/* The glow of the engines of the TFTC-C ships, drawn as OpenXWA does (XwaRemasterShip_SubmitEngineGlows).
 *
 * The places, sizes and colours come with the ship models, which TieRemasteredShips_Prepare fits together with the
 * hull. The glow grows with the throttle and with the power that the engines get. The picture is the first of TFTC-C's
 * group 1000, which the explosions import already wrote for the fire jets. */

#include <stdbool.h>
#include <stdint.h>

#include "aeron/scene/scene3d.h"
#include "tie_runtime/snapshot/snapshot_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Loads the picture when Remastered mode is on and it wasn't tried yet. No render pass may be open. */
void TieEngineGlows_Prepare(void);

/* Destroys the picture, so that the next Prepare loads it again. */
void TieEngineGlows_Release(void);

/* Adds the glows of `craft`, and the light of the very large ones, to a scene in which `instance` draws it with its
 * Remastered model. `flight_frame` is the snapshot's: the glows flicker with it, and stand still while the game is
 * paused. */
void TieEngineGlows_Submit(AeronScene3D* scene, const TieFlightObjectState* craft,
						   const AeronSceneMeshInstance* instance, const float view_proj[16], const float cam_pos[3],
						   uint32_t flight_frame);

#ifdef __cplusplus
}
#endif

#endif
