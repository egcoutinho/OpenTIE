#ifndef TIE_REMASTER_FLIGHT_MAP_ART_H
#define TIE_REMASTER_FLIGHT_MAP_ART_H

/* What the maps of Remastered mode are drawn with, the in-flight one and the one of the briefing: TFTC's icons, which the
 * import leaves in map/, the letters of the options window, and lines with smooth edges. Sizes and positions are in the
 * target's pixels, and colors are linear. */

#include <stdbool.h>
#include <stdint.h>

#include "aeron/render.h"
#include "aeron/scene/draw_list2d.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TieMapArt TieMapArt;

/* A capital letter in the font's picture, in its pixels. */
#define TIE_MAP_FONT_CAPITALS 55.0f

TieMapArt* TieMapArt_Create(void);
void TieMapArt_Destroy(TieMapArt* art);

/* False in Classic mode, without the imported icons, or after Load failed: the original maps show then. */
bool TieMapArt_Available(TieMapArt* art);

/* Loads what isn't loaded yet. `cmd` must have no active pass. When it returns false, the caller must cancel `cmd`. */
bool TieMapArt_Load(TieMapArt* art, AeronCommandBuffer* cmd);

/* An icon's size in its picture. A species without one gets the generic icon. Returns false when there is nothing to
 * draw. */
bool TieMapArt_IconSize(const TieMapArt* art, uint8_t side, uint8_t species, float* width, float* height);

/* Draws an icon, all of it in one color when `color` isn't NULL. `scissor` can be NULL. */
void TieMapArt_DrawIcon(const TieMapArt* art, AeronDrawList2D* list, uint8_t side, uint8_t species, float x, float y,
						float width, float height, const float color[4], const AeronRectI* scissor);

/* Draws a line. `scissor` can be NULL. */
void TieMapArt_DrawLine(const TieMapArt* art, AeronDrawList2D* list, const float from[2], const float to[2],
						float thickness, const float color[4], const AeronRectI* scissor);

/* Draws a letter with its left edge on `x`, enlarged `scale_x` and `scale_y` times from the font's picture, or only
 * measures it without a `list`. Returns how far the next letter is. `scissor` can be NULL. */
float TieMapArt_DrawLetter(const TieMapArt* art, AeronDrawList2D* list, char letter, float x, float baseline,
						   float scale_x, float scale_y, const float color[4], const AeronRectI* scissor);

/* Draws a dot that fades from its middle out. */
void TieMapArt_DrawDot(const TieMapArt* art, AeronDrawList2D* list, float x, float y, float radius, const float color[4]);

#ifdef __cplusplus
}
#endif

#endif
