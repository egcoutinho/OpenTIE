#ifndef TIE_REMASTER_FLIGHT_TARGET_DISPLAY_H
#define TIE_REMASTER_FLIGHT_TARGET_DISPLAY_H

/* The picture of the target on the targeting computer of the Remastered 3D cockpit.
 *
 * It is OpenXWA's targeting computer with TFTC's `edges` style (hud_cmd.c, target_display_edges.frag): the target,
 * the shots of the target and of the player, and the explosions, drawn by a scene of their own from the classic
 * targeting computer's camera, lit from the camera, and then reduced to the edges of that image in the colour of
 * the target's side. */

#include <stdbool.h>

#include "aeron/render.h"

struct TieFlightObjectState;
struct TieFlightRenderer;
struct TieSnapshot;

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TieTargetPicture {
	AeronTexture* texture; /* premultiplied alpha */
	bool has_marker;       /* the selected component is in front of the camera */
	float marker_x, marker_y; /* where it is, 0..1 across and down the picture */
} TieTargetPicture;

/* Whether the targeting computer works and has a target to show: in flight, with the player alive. */
bool TieFlightTargetDisplay_Visible(const struct TieSnapshot* snap);

/* Draws this frame's picture. `target` is the target's record, or NULL. Call it every frame while the 3D cockpit is
 * drawn, outside any render pass and after TieFlightBillboards_Submit. A failure leaves the picture empty. */
void TieFlightTargetDisplay_Prepare(struct TieFlightRenderer* g, AeronCommandBuffer* cmd,
									const struct TieSnapshot* snap, const struct TieFlightObjectState* target);

/* This frame's picture. False when there is none. */
bool TieFlightTargetDisplay_Picture(TieTargetPicture* out);

/* Forgets this frame's picture: for the frames without a 3D cockpit. */
void TieFlightTargetDisplay_Clear(void);

/* Frees everything. Called when the flight renderer shuts down. */
void TieFlightTargetDisplay_Release(void);

#ifdef __cplusplus
}
#endif

#endif
