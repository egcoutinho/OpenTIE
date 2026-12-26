#ifndef TIE_REMASTER_FLIGHT_COCKPIT_TEXT_SCREENS_H
#define TIE_REMASTER_FLIGHT_COCKPIT_TEXT_SCREENS_H

/* The two side screens of the Remastered 3D cockpit: the radio messages on the left and the mission's goals on the
 * right, laid out as the pages that OpenXWA opens on them (hud.c, Mfd_DrawMessageLogPage and the goals page;
 * dynamic_cockpit.c for the part of them that the screen shows). Each has a cell of its own in the text target of the
 * cockpit's screens (screens.h). The Up and Down keys scroll the goals. */

#include <stdbool.h>

#include "aeron/render.h"
#include "aeron/scene/draw_list2d.h"
#include "aeron/scene/font_face.h"

struct TieSnapshot;

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TieTextScreenSide {
	TIE_TEXT_SCREEN_LEFT,
	TIE_TEXT_SCREEN_RIGHT,
	TIE_TEXT_SCREEN_COUNT
} TieTextScreenSide;

/* The top of the cells and the height that they take, in the pixels of the atlas. */
#define TIE_TEXT_SCREENS_Y 1160
#define TIE_TEXT_SCREENS_H 408

typedef struct TieTextScreens TieTextScreens;

TieTextScreens* TieTextScreens_Create(void);
void TieTextScreens_Destroy(TieTextScreens* screens);

/* Makes the text's glyphs from the font. Call it outside any render pass. */
bool TieTextScreens_LoadFont(TieTextScreens* screens, const AeronFontFace* face, AeronCommandBuffer* cmd);

/* Draws a screen's cell in the text target. */
void TieTextScreens_Record(TieTextScreens* screens, TieTextScreenSide side, AeronDrawList2D* list,
						   const struct TieSnapshot* snap);

/* Darkens a screen's cell in the graphics target. Only a hologram shows it: the light of the cabin behind it would make
 * the text hard to read. The other screens show just their text. */
void TieTextScreens_RecordBackground(const TieTextScreens* screens, TieTextScreenSide side, AeronDrawList2D* list);

/* The part of the atlas that the screen shows, in pixels: x0, y0, x1, y1. */
void TieTextScreens_SourceRect(TieTextScreenSide side, float out[4]);

#ifdef __cplusplus
}
#endif

#endif
