#include "tie_remaster/flight/cockpit/text_screens.h"

#include "tie_remaster/flight/cockpit/screen_text.h"
#include "tie_remaster/flight/cockpit/text.h"
#include "tie_runtime/snapshot/snapshot.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Layout ---------------------------------------------------------------------------------------------------
 *
 * OpenXWA draws a page in a pane of 255 x 173 pixels, at 1.44 pixels to the pixel of the HUD image, with its title in
 * a pane above it (hud.c, Hud_UpdateMfdPages). The panes are placed in the 256 x 256 image that the screen's source
 * rectangle cuts (dynamic_cockpit.c, "left_text_box" and "right_text_box"). A cell of the atlas holds just the source
 * rectangle. */

typedef struct ScreenLayout {
	float source[4]; /* the image's part that the screen shows: x0, y0, x1, y1 */
	float pane_x;    /* the panes' left edge in the image */
	int body_x;      /* where the page's lines start in the pane */
	int cell_x;      /* the cell's left edge in the atlas */
} ScreenLayout;

static const ScreenLayout kScreens[TIE_TEXT_SCREEN_COUNT] = {
	[TIE_TEXT_SCREEN_LEFT] = { { 28.0f, 64.0f, 218.0f, 200.0f }, 28.0f, 0, 0 },
	[TIE_TEXT_SCREEN_RIGHT] = { { 38.0f, 64.0f, 228.0f, 200.0f }, 51.0f, -4, 576 },
};

/* The panes' tops in the image. The image starts at line 278 of the HUD's 480, the page's pane is at the bottom of
 * the HUD, and the title is 12 + 7 pane pixels above it. */
#define BODY_TOP (480.0f - 120.0f - 278.0f)
#define TITLE_TOP (480.0f - (173.0f + 12.0f + 7.0f) / TIE_SCREEN_TEXT_PANE_SCALE - 278.0f)

enum {
	FONT_SIZE = 12,
	PANE_W = 255,
	TITLE_INSET = 4,
	LINE_STEP = 14,
	ROWS = 12,
	WRAP_X = PANE_W - 4, /* a word that reaches it goes to the next line */
	GOAL_ROWS = ROWS - 1, /* under the outcome */
};

/* The game's text colours. */
enum { COLOR_TIME = 0x42, COLOR_TITLE = 0x43, COLOR_FAILED = 0x4A, COLOR_PENDING = 0x4E, COLOR_COMPLETE = 0x52 };

struct TieTextScreens {
	TieScreenFont font;
	bool ready;
	int goals_scroll;     /* list rows above the first one that shows */
	uint16_t scroll_seen; /* TieHudState.goals.scroll_steps already applied to goals_scroll */
	uint32_t mission;     /* TieHudState.goals.mission that goals_scroll belongs to */
};

TieTextScreens* TieTextScreens_Create(void) { return (TieTextScreens*)calloc(1, sizeof(TieTextScreens)); }

void TieTextScreens_Destroy(TieTextScreens* screens) {
	if (!screens)
		return;
	TieScreenFont_Release(&screens->font);
	free(screens);
}

bool TieTextScreens_LoadFont(TieTextScreens* screens, const AeronFontFace* face, AeronCommandBuffer* cmd) {
	if (!screens)
		return false;
	screens->ready = TieScreenFont_Load(&screens->font, FONT_SIZE, face, cmd, "cockpit text screens");
	return screens->ready;
}

/* The output for a pane of a screen, from the pane's top in the image. */
static TieScreenTextOutput PaneOutput(TieTextScreenSide side, float top, AeronDrawList2D* list,
									  const TieSnapshot* snap) {
	const ScreenLayout* s = &kScreens[side];
	const float scale = TIE_SCREEN_TEXT_IMAGE_SCALE;
	return (TieScreenTextOutput) {
		.list = list,
		.snap = snap,
		.x = (float)s->cell_x + (s->pane_x - s->source[0]) * scale,
		.y = (float)TIE_TEXT_SCREENS_Y + (top - s->source[1]) * scale,
		.area = { s->cell_x, TIE_TEXT_SCREENS_Y, (int)((s->source[2] - s->source[0]) * scale), TIE_TEXT_SCREENS_H },
	};
}

/* ---- Lines ---------------------------------------------------------------------------------------------------- */

#define TEXT_CAPACITY 256

/* A page being drawn: its rows fill the pane from `top_row` on, and those outside [first, end) only count. */
typedef struct Page {
	TieScreenTextOutput out;
	const TieScreenFont* font;
	int x; /* the page's left edge in the pane */
	int top_row, first, end;
} Page;

static void DrawRow(const Page* page, int row, int x, const char* text, uint8_t color) {
	if (row >= page->first && row < page->end)
		TieScreenText_Draw(&page->out, page->font, page->x + x, (page->top_row + row - page->first) * LINE_STEP, text,
						   color);
}

static void DrawCentered(const Page* page, int row, const char* text, uint8_t color) {
	DrawRow(page, row, (PANE_W - TieScreenText_Width(page->font, text)) / 2, text, color);
}

/* Draws a text from `row` on, breaking it at the spaces so that no row reaches WRAP_X; every row starts at x. The
 * text's 0xFE escapes carry over to the next row. Returns the row after the last. */
static int DrawWrapped(const Page* page, int row, int x, const char* text, uint8_t color) {
	char line[TEXT_CAPACITY];
	while (*text) {
		int width = x;
		const char* end = NULL; /* the last space that fits */
		const char* c = text;
		for (; *c; ++c) {
			if ((unsigned char)*c == 0xFEu) {
				if (c[1])
					++c;
				continue;
			}
			if (*c == ' ')
				end = c;
			width += TieScreenText_Advance(page->font, *c);
			if (*c != ' ' && width >= WRAP_X && end)
				break;
		}
		if (!*c || !end)
			end = c;
		const size_t length = (size_t)(end - text) < sizeof line ? (size_t)(end - text) : sizeof line - 1;
		memcpy(line, text, length);
		line[length] = '\0';
		DrawRow(page, row++, x, line, color);
		for (size_t i = 0; i + 1 < length; ++i)
			if ((unsigned char)line[i] == 0xFEu)
				color = (uint8_t)line[++i];
		text = *end == ' ' ? end + 1 : end;
	}
	return row;
}

/* ---- Pages ---------------------------------------------------------------------------------------------------- */

/* The newest message is at the top. The rows of a message start after its time. */
static void DrawRadioMessages(Page* page) {
	const TieHudState* hud = &page->out.snap->hud;
	if (!hud->radio_log.count) {
		DrawCentered(page, 0, "No radio messages.", TieCockpitText_RemapColor(COLOR_TITLE));
		return;
	}
	int row = 0;
	for (int i = 0; i < hud->radio_log.count && row < page->end; ++i) {
		const TieHudRadioMessage* message = &hud->radio_log.messages[i];
		char time[16], text[TEXT_CAPACITY];
		if (message->hours)
			snprintf(time, sizeof time, "%2u:%02u:%02u", (unsigned)message->hours, (unsigned)message->minutes,
					 (unsigned)message->seconds);
		else
			snprintf(time, sizeof time, "%2u:%02u", (unsigned)message->minutes, (unsigned)message->seconds);
		DrawRow(page, row, 0, time, TieCockpitText_RemapColor(COLOR_TIME));

		int start = 0;
		const uint8_t color = TieCockpitText_RemapColor(
			TieCockpitText_PickMsgBaseColor(message->body, message->msg_type, message->side, &start));
		const int length =
			TieCockpitText_BuildMsgBodyWithColors(message->body, start, color, text, (int)sizeof text);
		/* The game ends a message with a full stop; OpenXWA doesn't after another one. */
		if (length > 1 && text[length - 1] == '.' && text[length - 2] == '.')
			text[length - 1] = '\0';
		const int next = DrawWrapped(
			page, row, TieScreenText_Width(page->font, message->hours ? "00:00:00 " : "00:00 "), text, color);
		row = next > row ? next : row + 1;
	}
}

/* Draws the goals' list, or only counts its rows when the page shows none. */
static int DrawGoalList(const Page* page) {
	const TieHudState* hud = &page->out.snap->hud;
	int row = 0;
	for (int i = 0; i < hud->goals.count; ++i) {
		const TieHudGoalLine* line = &hud->goals.lines[i];
		if (line->centered)
			DrawCentered(page, row++, line->text, line->color);
		else
			row = DrawWrapped(page, row, 0, line->text, line->color);
	}
	return row;
}

static void DrawMissionGoals(TieTextScreens* screens, Page* page) {
	static const struct {
		const char* text;
		uint8_t color;
	} kOutcomes[3] = {
		{ "Outcome: Unresolved", COLOR_PENDING },
		{ "Outcome: Victory", COLOR_COMPLETE },
		{ "Outcome: Loss", COLOR_FAILED },
	};
	const TieHudState* hud = &page->out.snap->hud;
	if (hud->training.active)
		return; /* a training course has no goals */
	const int outcome = hud->goals.outcome < 3 ? hud->goals.outcome : 0;
	DrawCentered(page, 0, kOutcomes[outcome].text, TieCockpitText_RemapColor(kOutcomes[outcome].color));

	/* The list under it, from the row that the player scrolled to. */
	page->top_row = 1;
	page->end = 0;
	const int last_scroll = DrawGoalList(page) - GOAL_ROWS;
	if (screens->mission != hud->goals.mission)
		screens->goals_scroll = 0;
	else
		screens->goals_scroll += (int16_t)(uint16_t)(hud->goals.scroll_steps - screens->scroll_seen);
	screens->mission = hud->goals.mission;
	screens->scroll_seen = hud->goals.scroll_steps;
	if (screens->goals_scroll > last_scroll)
		screens->goals_scroll = last_scroll;
	if (screens->goals_scroll < 0)
		screens->goals_scroll = 0;
	page->first = screens->goals_scroll;
	page->end = page->first + GOAL_ROWS;
	DrawGoalList(page);
}

void TieTextScreens_Record(TieTextScreens* screens, TieTextScreenSide side, AeronDrawList2D* list,
						   const TieSnapshot* snap) {
	if (!screens || !screens->ready || !list || !snap)
		return;
	const TieScreenFont* font = &screens->font;
	const bool left = side == TIE_TEXT_SCREEN_LEFT;
	const char* title = left ? "Radio Messages" : "Mission Goals";
	const int title_x = left ? TITLE_INSET : PANE_W - TITLE_INSET - TieScreenText_Width(font, title);
	const TieScreenTextOutput title_out = PaneOutput(side, TITLE_TOP, list, snap);
	TieScreenText_Draw(&title_out, font, title_x, 0, title, TieCockpitText_RemapColor(COLOR_TITLE));

	Page page = {
		.out = PaneOutput(side, BODY_TOP, list, snap),
		.font = font,
		.x = kScreens[side].body_x,
		.end = ROWS,
	};
	if (left)
		DrawRadioMessages(&page);
	else
		DrawMissionGoals(screens, &page);
}

/* The hologram's own panel hides 0.81 of what is behind it. The shader mixes it with the background by the background's
 * alpha a, and so are their alphas: 0.81 (1 - a) + a * a, 0.99 here. The colour is the panel's, 0.0023, less the 1.7 by
 * which the shader brightens an opaque part. */
#define BACKGROUND_ALPHA 0.9915f
#define BACKGROUND_LINEAR 0.00135f

void TieTextScreens_RecordBackground(const TieTextScreens* screens, TieTextScreenSide side, AeronDrawList2D* list) {
	if (!screens || !screens->ready || !list)
		return;
	static const float color[4] = { BACKGROUND_LINEAR * BACKGROUND_ALPHA, BACKGROUND_LINEAR * BACKGROUND_ALPHA,
									BACKGROUND_LINEAR * BACKGROUND_ALPHA, BACKGROUND_ALPHA };
	float cell[4];
	TieTextScreens_SourceRect(side, cell);
	/* One pixel more on each side, for the filter at the cell's edge. */
	AeronDrawList_AddFill(list, cell[0] - 1.0f, cell[1] - 1.0f, cell[2] - cell[0] + 2.0f, cell[3] - cell[1] + 2.0f, color,
						  AERON_BLIT2D_BLEND_PMA, NULL);
}

void TieTextScreens_SourceRect(TieTextScreenSide side, float out[4]) {
	const ScreenLayout* s = &kScreens[side];
	out[0] = (float)s->cell_x;
	out[1] = (float)TIE_TEXT_SCREENS_Y;
	out[2] = out[0] + (s->source[2] - s->source[0]) * TIE_SCREEN_TEXT_IMAGE_SCALE;
	out[3] = out[1] + (s->source[3] - s->source[1]) * TIE_SCREEN_TEXT_IMAGE_SCALE;
}
