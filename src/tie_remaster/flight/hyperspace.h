#ifndef TIE_REMASTER_FLIGHT_HYPERSPACE_H
#define TIE_REMASTER_FLIGHT_HYPERSPACE_H

/* Remastered mode's hyperspace jump, from OpenXWA (xwa_remaster/hyperspace.c): the stars and the scene stretch until
 * everything is white, then the tunnel, and then the stars and the scene shrink back to their places. The snapshot says which moment to show (TieHyperspaceState). */

#include "aeron/render.h"
#include "aeron/scene/scene3d.h"
#include "tie_runtime/hooks/hyperspace_jump.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct AeronPreparedEnvironment;
struct TieFlightCamera;
struct TieSnapshot;

typedef struct TieFlightHyperspace TieFlightHyperspace;

/* `rt_format` is the scene's. NULL when something can't be created: the original streaks play then. */
TieFlightHyperspace* TieFlightHyperspace_Create(AeronTextureFormat rt_format);
void TieFlightHyperspace_Destroy(TieFlightHyperspace* h);

/* Turns the camera a little: a tremble in the tunnel, and a jolt when the ship comes out of it. */
void TieFlightHyperspace_ShakeCamera(const struct TieSnapshot* snap, float ori[4]);

/* Works out this frame's jump. Call it after AeronScene_Begin, with no pass open. The camera is the one that the scene
 * is drawn with, and `phase` what to show now, or NONE. False when the command buffer failed. */
bool TieFlightHyperspace_Prepare(TieFlightHyperspace* h, AeronCommandBuffer* cmd, AeronScene3D* scene,
								 const struct TieSnapshot* snap, const struct TieFlightCamera* camera,
								 TieHyperspaceJumpPhase phase);

/* What the frame that Prepare worked out needs. All of them are false for a NULL `h` and without a jump. */

/* The entry and the exit: the scene is drawn as usual, and RenderWarp goes over it. */
bool TieFlightHyperspace_Warps(const TieFlightHyperspace* h);
/* The exposure meter has to wait, or it would darken the cockpit because of the white. */
bool TieFlightHyperspace_HoldsExposure(const TieFlightHyperspace* h);

/* The jump's light on the cockpit and the ship. */
typedef struct TieFlightHyperspaceLight {
	float ambient[3]; /* comes from every side */
	/* In the tunnel only: the light from its far end, which takes the sun's place, and the light of its walls. */
	bool in_tunnel;
	float key_direction[3];
	float key_color[3];
	AeronScenePbrEnvironment walls;
} TieFlightHyperspaceLight;
const TieFlightHyperspaceLight* TieFlightHyperspace_Light(const TieFlightHyperspace* h); /* NULL without a jump */

/* Draws the tunnel. Call it in the scene's BEFORE_OPAQUE hook. */
void TieFlightHyperspace_DrawTunnel(TieFlightHyperspace* h, AeronCommandBuffer* cmd, AeronRenderPass* pass, int rt_w,
									int rt_h);

/* Draws the entry or the exit from the finished scene, and returns the picture that takes its place, or NULL when the
 * command buffer failed. What is nearer than `keep_distance`, in scene units, stays as it is. `sky` is the scene's sky,
 * which the exit also reads outside the screen, or NULL. */
AeronRenderTarget* TieFlightHyperspace_RenderWarp(TieFlightHyperspace* h, AeronCommandBuffer* cmd, AeronScene3D* scene,
												  const struct AeronPreparedEnvironment* sky, float keep_distance);

#ifdef __cplusplus
}
#endif

#endif
