#ifndef TIE_REMASTER_FLIGHT_COCKPIT_SCREENS_H
#define TIE_REMASTER_FLIGHT_COCKPIT_SCREENS_H

/* The instruments that the Remastered 3D cockpit's screens show, drawn the way OpenXWA's dynamic cockpit shows the
 * HUD (dynamic_cockpit.c): the HUD pictures of TFTC (Hud_XWAU.dat, imported to <Remastered>/cockpits/hud) are drawn
 * into cells of an atlas at the positions that hud_fixed.c gives them, driven by the TIE craft's values, and each
 * screen source is the rectangle of dc_sources[] in its cell. The text is drawn with DejaVu Sans, the font that
 * OpenXWA's importer gives TFTC's flight text. */

#include <stdbool.h>
#include <stdint.h>

#include "aeron/scene/draw_list2d.h"
#include "aeron/scene/scene3d.h"

struct AeronCommandBuffer;
struct TieSnapshot;

#ifdef __cplusplus
extern "C" {
#endif

/* Both render targets are this size, because a source's rectangle applies to both of them. The radar slots take
 * the top left of the graphics target (renderer.c); below them are the instruments' cells, then the targeting
 * computer's (target_screen.h), then the side screens' (text_screens.h). An instrument's screen shows both targets,
 * so the text cells can't share the instruments' place. */
#define TIE_COCKPIT_SCREENS_ATLAS_W 1536
#define TIE_COCKPIT_SCREENS_ATLAS_H 1568

typedef struct TieCockpitScreens TieCockpitScreens;

TieCockpitScreens* TieCockpitScreens_Create(void);
void TieCockpitScreens_Destroy(TieCockpitScreens* screens);

/* Loads the pictures and the font on first use (outside any render pass). False when the instruments can't be
 * drawn: the screens then show the radars only. A failure is logged once and not retried. */
bool TieCockpitScreens_Prepare(TieCockpitScreens* screens, struct AeronCommandBuffer* cmd);

/* A picture of the HUD atlas: its texture and its rectangle (u0, v0, u1, v1, half a texel in from the edge, v=0
 * top). False when the pictures aren't loaded or the picture isn't in the atlas (an older import). */
bool TieCockpitScreens_GetPicture(const TieCockpitScreens* screens, int group, int id, AeronTexture** texture,
								  float uv[4]);

/* Draws a text of the HUD's small font next to the reticle, whose centre is at (cx, cy) in the target: (x, y) is the
 * text's top left corner from there, in the pixels of OpenXWA's text panes, and `unit` the target pixels to a pixel of
 * the HUD image. `color` is one of the game's text colours. */
void TieCockpitScreens_DrawReticleText(const TieCockpitScreens* screens, AeronDrawList2D* list,
									   const struct TieSnapshot* snap, float cx, float cy, float unit, int x, int y,
									   const char* text, uint8_t color);

/* Draws the graphics cells into `list` (a list for the graphics target, already begun) and fills `frame` with
 * their sources, bar level and flags. `want` is the set of sources that the loaded model uses. */
void TieCockpitScreens_RecordGraphics(TieCockpitScreens* screens, AeronDrawList2D* list,
									  const struct TieSnapshot* snap, uint64_t want, AeronSceneScreenFrame* frame);

/* The same for the text target. */
void TieCockpitScreens_RecordText(TieCockpitScreens* screens, AeronDrawList2D* list,
								  const struct TieSnapshot* snap, uint64_t want, AeronSceneScreenFrame* frame);

/* Draws the same instruments, without the radars, straight on the flight image, `rt_w` x `rt_h` pixels, for the view
 * without a cockpit: where OpenXWA's HUD has them (hud_fixed.c), on TFTC's panels. `unit` is the target pixels to a
 * pixel of the 640 x 480 HUD. The panels are left out when an older import doesn't have them. */
void TieCockpitScreens_RecordHud(TieCockpitScreens* screens, AeronDrawList2D* list, const struct TieSnapshot* snap,
								 int rt_w, int rt_h, float unit);

#ifdef __cplusplus
}
#endif

#endif
