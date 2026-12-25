#ifndef TIE_REMASTER_FLIGHT_COCKPIT_SCREEN_TEXT_H
#define TIE_REMASTER_FLIGHT_COCKPIT_SCREEN_TEXT_H

/* The text of the 3D cockpit's screens, drawn into the atlas of the screens (screens.h). OpenXWA writes it in panes
 * whose pixel is smaller than the HUD image's: 1.44 of them make one. The functions work in pane pixels. */

#include <stdbool.h>
#include <stdint.h>

#include "aeron/render.h"
#include "aeron/scene/draw_list2d.h"
#include "aeron/scene/font_atlas.h"
#include "aeron/scene/font_face.h"

struct TieSnapshot;

#ifdef __cplusplus
extern "C" {
#endif

#define TIE_SCREEN_TEXT_IMAGE_SCALE 3.0f /* atlas pixels to a pixel of the HUD image */
#define TIE_SCREEN_TEXT_PANE_SCALE 1.44f /* pane pixels to a pixel of the HUD image */

#define TIE_SCREEN_TEXT_CHARS 95 /* the printable ASCII characters */

/* A text size: the glyphs, and each character's advance in whole pane pixels, as the game's fonts have them. */
typedef struct TieScreenFont {
	int size; /* the em in pane pixels */
	AeronFontAtlas atlas;
	uint8_t advance[TIE_SCREEN_TEXT_CHARS];
} TieScreenFont;

/* Where a text goes: the pane's top left corner in the atlas, and the part of the atlas that it may draw to. */
typedef struct TieScreenTextOutput {
	AeronDrawList2D* list;
	const struct TieSnapshot* snap;
	float x, y;
	AeronRectI area;
	float zoom; /* how much larger than in the atlas the text is drawn, 0 for the same size */
} TieScreenTextOutput;

/* Makes the glyphs of a size. Call it outside any render pass. */
bool TieScreenFont_Load(TieScreenFont* font, int size, const AeronFontFace* face, AeronCommandBuffer* cmd,
						const char* debug_name);
void TieScreenFont_Release(TieScreenFont* font);

/* The room that a character takes. */
int TieScreenText_Advance(const TieScreenFont* font, char c);

/* The width of a text. 0xFE and the byte after it are a colour, not characters. */
int TieScreenText_Width(const TieScreenFont* font, const char* text);

/* Draws a text whose first character starts at (x, y), y being the top of the line. `color` is a palette index, and
 * so are the colours of the text's 0xFE escapes. Returns the x after the last character. */
int TieScreenText_Draw(const TieScreenTextOutput* out, const TieScreenFont* font, int x, int y, const char* text,
					   uint8_t color);

#ifdef __cplusplus
}
#endif

#endif
