#ifndef TIE_REMASTER_FLIGHT_COCKPIT_TARGET_SCREEN_H
#define TIE_REMASTER_FLIGHT_COCKPIT_TARGET_SCREEN_H

/* The targeting computer's screen in the Remastered 3D cockpit: the picture of the target (target_display.h) and
 * the text around it, laid out as OpenXWA's targeting computer shows TFTC's (hud.c, Hud_Update3DCrt and the lines it
 * draws; dynamic_cockpit.c for the part of it that the screen shows). It has a cell of its own in the atlas of the
 * cockpit's screens (screens.h). */

#include <stdbool.h>

#include "aeron/render.h"
#include "aeron/scene/draw_list2d.h"
#include "aeron/scene/font_face.h"

struct TieSnapshot;

#ifdef __cplusplus
extern "C" {
#endif

/* The cell, in the pixels of the atlas. */
#define TIE_TARGET_SCREEN_X 0
#define TIE_TARGET_SCREEN_Y 768
#define TIE_TARGET_SCREEN_W 768
#define TIE_TARGET_SCREEN_H 384

typedef struct TieTargetScreen TieTargetScreen;

/* Where the 256 x 128 image of the target display goes: its top left corner, the pixels that one of its pixels takes,
 * and the part of the target that the text may draw to (0 wide for all of it). */
typedef struct TieTargetScreenPlace {
	float x, y, scale;
	AeronRectI area;
} TieTargetScreenPlace;

/* The cell of the atlas. */
extern const TieTargetScreenPlace kTieTargetScreenCell;

TieTargetScreen* TieTargetScreen_Create(void);
void TieTargetScreen_Destroy(TieTargetScreen* screen);

/* Makes the text's two sizes from the font. Call it outside any render pass. */
bool TieTargetScreen_LoadFont(TieTargetScreen* screen, const AeronFontFace* face, AeronCommandBuffer* cmd);

/* Draw the picture and the component's marker, and the text, at `place`. With no target, or a targeting computer that
 * doesn't work, they draw nothing. */
void TieTargetScreen_RecordGraphics(const TieTargetScreen* screen, AeronDrawList2D* list,
									const struct TieSnapshot* snap, const TieTargetScreenPlace* place);
void TieTargetScreen_RecordText(const TieTargetScreen* screen, AeronDrawList2D* list,
								const struct TieSnapshot* snap, const TieTargetScreenPlace* place);

/* The part of the atlas that the screen shows, in pixels: x0, y0, x1, y1. */
void TieTargetScreen_SourceRect(float out[4]);

#ifdef __cplusplus
}
#endif

#endif
