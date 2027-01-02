#include "tie_remaster/briefing_map.h"

#include "tie_remaster/scene2d/srgb_math.h"
#include "tie_remaster/scene2d/viewport.h"
#include "tie_runtime/snapshot/snapshot_types.h"

#include <math.h>
#include <string.h>

/* All sizes here are in the original's pixels, except where they say something else. */
#define CELL 256.0f			 /* of the grid, on the map */
#define THICKNESS 0.5555556f /* of the lines, in height: 3 pixels in 1080 */
#define FAR_SCALE 32		 /* below this size of a cell the original has smaller icons and a third of the thin lines */
#define FARTHEST_SCALE 16	 /* and below this one no thin lines */
#define ICON_SCALE 1.25f	 /* the HD icons to the original ones */
#define MINOR_COLOR 232		 /* the thin lines and the frame */
#define MAJOR_COLOR 234		 /* every fourth line */

#define FONT_SCALE 0.1004f /* the original's pixels in one of the font's */
#define LETTER_SPACING 0.35f
#define BASELINE 5.0f /* below the text's position */
#define CURSOR_SIZE 6.0f
#define CURSOR_GAP 2.0f

typedef struct MapView {
	const TieMapArt* art;
	AeronDrawList2D* list;
	const TieSnapshot* snap;
	const TieBriefMapState* state;
	AeronRectI area;		  /* of the map, in the target's pixels */
	float middle_x, middle_y; /* of the area, in the target's pixels */
	float pixel_x, pixel_y;	  /* the size of one of the original's pixels in the target */
	float center_x, center_y; /* the map's point in the middle of the area */
	float scale_x, scale_y;	  /* the size of a cell */
	float thickness;		  /* of the lines, in the target's pixels */
} MapView;

static float Blend(float from, float to, float part) { return from + (to - from) * part; }

/* The palette color `index`, premultiplied by `opacity`. */
static void PaletteColor(const MapView* view, int index, float opacity, float out[4]) {
	const uint32_t argb = view->snap->screen_palette[index & 0xFF];
	for (int i = 0; i < 3; ++i)
		out[i] = TieScene2dSrgb_ByteToLinear((uint8_t)(argb >> (16 - 8 * i) & 0xFFu)) * opacity;
	out[3] = opacity;
}

/* A place on the map in the target. The original draws in whole pixels: what is on one is in its middle. */
static void ToTarget(const MapView* view, float x, float y, float out[2]) {
	out[0] = view->middle_x + ((x - view->center_x) * view->scale_x / CELL + 0.5f) * view->pixel_x;
	out[1] = view->middle_y + ((y - view->center_y) * view->scale_y / CELL + 0.5f) * view->pixel_y;
}

/* ---- Grid ------------------------------------------------------------------------------------------------------ */

/* Whether a thin line shows at a size of the cells: all do, or only the middle one of every four, or none. */
static float ThinLine(int scale, bool middle) { return scale >= (middle ? FARTHEST_SCALE : FAR_SCALE) ? 1.0f : 0.0f; }

/* The lines of one direction, `across` for the vertical ones. */
static void DrawLines(const MapView* view, bool across, bool major) {
	const TieBriefMapState* state = view->state;
	const float left = (float)view->area.x, top = (float)view->area.y;
	const float right = left + (float)view->area.width, bottom = top + (float)view->area.height;
	const float start = across ? left : top, end = across ? right : bottom;
	const float cell = across ? view->scale_x * view->pixel_x : view->scale_y * view->pixel_y;
	if (cell < 1.0f)
		return;
	float zero[2];
	ToTarget(view, 0.0f, 0.0f, zero);
	const float origin = zero[across ? 0 : 1];
	const int last = (int)floorf((end + view->thickness - origin) / cell);
	for (int i = (int)ceilf((start - view->thickness - origin) / cell); i <= last; ++i) {
		if (((i & 3) == 0) != major)
			continue;
		const bool middle = (i & 3) == 2;
		const float opacity = major ? 1.0f
									: Blend(ThinLine(state->before.scale_x, middle), ThinLine(state->now.scale_x, middle),
											state->progress);
		if (opacity <= 0.0f)
			continue;
		const float at = origin + cell * (float)i;
		const float from[2] = { across ? at : left, across ? top : at };
		const float to[2] = { across ? at : right, across ? bottom : at };
		float color[4];
		PaletteColor(view, major ? MAJOR_COLOR : MINOR_COLOR, opacity, color);
		TieMapArt_DrawLine(view->art, view->list, from, to, view->thickness, color, &view->area);
	}
}

static void DrawGrid(const MapView* view) {
	float color[4];
	PaletteColor(view, MINOR_COLOR, 1.0f, color);
	AeronDrawList_AddFrame(view->list, (float)view->area.x, (float)view->area.y, (float)view->area.width,
						   (float)view->area.height, view->thickness, color, AERON_BLIT2D_BLEND_PMA, &view->area);
	for (int major = 0; major < 2; ++major) {
		DrawLines(view, true, major != 0);
		DrawLines(view, false, major != 0);
	}
}

/* ---- Ships ----------------------------------------------------------------------------------------------------- */

/* Draws a ship's icon, `dx` and `dy` away from its place. */
static void DrawShip(const MapView* view, const TieBriefMapShip* ship, float dx, float dy, const float color[4]) {
	const TieBriefMapState* state = view->state;
	const int before = state->before.scale_x < FAR_SCALE, now = state->now.scale_x < FAR_SCALE;
	float w, h, at[2];
	if (!ship->species || !TieMapArt_IconSize(view->art, ship->icon_side, ship->species, &w, &h))
		return;
	const float icon_w = Blend(ship->icon_w[before], ship->icon_w[now], state->progress) * view->pixel_x;
	const float icon_h = Blend(ship->icon_h[before], ship->icon_h[now], state->progress) * view->pixel_y;
	const float zoom = fmaxf(icon_w, icon_h) * ICON_SCALE / fmaxf(w, h);
	ToTarget(view, ship->x, ship->y, at);
	w *= zoom;
	h *= zoom;
	TieMapArt_DrawIcon(view->art, view->list, ship->icon_side, ship->species, at[0] + dx * view->pixel_x - w * 0.5f,
					   at[1] + dy * view->pixel_y - h * 0.5f, w, h, color, &view->area);
}

/* What marks a ship: copies of its icon come to it from four corners, and then a box opens behind it. It is as in the
 * original, player_Draw_Map_Zoom, with what is between its steps. */
static void DrawHighlight(const MapView* view, int slot) {
	enum { BOX_OPENS = 8, BOX_OPEN = 12, COPIES = 4, FIRST_DISTANCE = 16 };
	static const uint8_t kColors[] = { 224, 232, 248, 240 }; /* green, red, blue and purple */
	const TieBriefMapState* state = view->state;
	const int now = state->now.targets[slot].state, before = state->before.targets[slot].state;
	const int index = state->now.targets[slot].ship;
	if (now < 0 || index >= state->ship_count || !state->ships[index].species)
		return;
	const TieBriefMapShip* ship = &state->ships[index];
	const bool goes_on = before >= 0 && before == now - 1 && state->before.targets[slot].ship == index;
	const float time = fminf(goes_on ? Blend((float)before, (float)now, state->progress) : (float)now, BOX_OPEN);
	const int first_color = kColors[ship->icon_side < 4 ? ship->icon_side : 0];
	float color[4];

	if (time >= BOX_OPENS) {
		/* 3, 5, 7 and 9 pixels wide, and then 13. */
		const float width = time <= 11.0f ? 2.0f * time - 13.0f : 9.0f + 4.0f * (time - 11.0f);
		const float w = width * view->pixel_x, h = width * view->pixel_y;
		float at[2];
		ToTarget(view, ship->x, ship->y, at);
		at[0] -= w * 0.5f;
		at[1] -= h * 0.5f;
		PaletteColor(view, first_color + 2, 1.0f, color);
		AeronDrawList_AddFill(view->list, at[0], at[1], w, h, color, AERON_BLIT2D_BLEND_PMA, &view->area);
		PaletteColor(view, first_color + (int)time - 6, 1.0f, color);
		AeronDrawList_AddFrame(view->list, at[0], at[1], w, h, view->thickness, color, AERON_BLIT2D_BLEND_PMA,
							   &view->area);
	}
	if (time >= BOX_OPEN)
		return;
	for (int copy = COPIES - 1; copy >= 0; --copy) {
		const float distance = FIRST_DISTANCE - 2.0f * time + 2.0f * (float)copy;
		if (distance < 0.0f || distance > FIRST_DISTANCE)
			continue;
		PaletteColor(view, first_color + 7 - 2 * copy, 1.0f, color);
		for (int corner = 0; corner < 4; ++corner)
			DrawShip(view, ship, corner & 1 ? distance : -distance, corner & 2 ? distance : -distance, color);
	}
}

/* ---- Texts ----------------------------------------------------------------------------------------------------- */

/* The width of the first `count` letters. */
static float TextWidth(const MapView* view, const char* text, int count) {
	float width = 0.0f;
	for (int i = 0; i < count; ++i)
		width += TieMapArt_DrawLetter(view->art, NULL, text[i], 0.0f, 0.0f, FONT_SCALE, FONT_SCALE, NULL, NULL) +
				 LETTER_SPACING;
	return count ? width - LETTER_SPACING : 0.0f;
}

/* A letter's color in the text's eight, as in the original, player_Draw_Readout_Text: two letters appear per step, the
 * last ones still dark, and at the end the whole text lights up and settles. */
static int LetterColor(int typed, int length, int count, int letter) {
	if (typed >= length + 5)
		return 4;
	if (typed >= length + 2)
		return 9 - (typed - length);
	const int color = 6 - 2 * (typed < 3 ? typed : 3) + (count - 1 - letter);
	return color < 6 ? color : 6;
}

static void DrawLabel(const MapView* view, int slot) {
	const TieBriefMapStep* step = &view->state->now;
	const char* text = step->labels[slot].text;
	const int length = (int)strlen(text), typed = step->labels[slot].state * 2;
	const int count = typed < length ? typed : length;
	if (step->labels[slot].state < 0)
		return;
	/* Never wider than in the original, where the texts fit between the icons. */
	const float natural = TextWidth(view, text, length);
	const float fit = natural > (float)step->labels[slot].width ? (float)step->labels[slot].width / natural : 1.0f;
	float at[2], color[4];
	ToTarget(view, step->labels[slot].x, step->labels[slot].y, at);
	at[0] -= 0.5f * view->pixel_x; /* a text begins at the corner of its pixel */
	at[1] -= 0.5f * view->pixel_y;
	if (typed < length) {
		PaletteColor(view, step->labels[slot].color + 7, 1.0f, color);
		AeronDrawList_AddFill(view->list, at[0] + (TextWidth(view, text, count) * fit + CURSOR_GAP) * view->pixel_x,
							  at[1], CURSOR_SIZE * view->pixel_x, CURSOR_SIZE * view->pixel_y, color,
							  AERON_BLIT2D_BLEND_PMA, &view->area);
	}
	float x = at[0];
	for (int i = 0; i < count; ++i) {
		PaletteColor(view, step->labels[slot].color + LetterColor(typed, length, count, i), 1.0f, color);
		x += TieMapArt_DrawLetter(view->art, view->list, text[i], x, at[1] + BASELINE * view->pixel_y,
								  FONT_SCALE * fit * view->pixel_x, FONT_SCALE * view->pixel_y, color, &view->area) +
			 LETTER_SPACING * fit * view->pixel_x;
	}
}

/* ---- Interface ------------------------------------------------------------------------------------------------- */

void TieBriefingMap_Draw(const TieMapArt* art, AeronDrawList2D* list, int width, int height, const TieSnapshot* snap) {
	const TieBriefMapState* state = &snap->brief_map;
	const int source_w = snap->landru_coord_w ? snap->landru_coord_w : CLASSIC_FB_W;
	const int source_h = snap->landru_coord_h ? snap->landru_coord_h : CLASSIC_FB_H;
	TieScene2dViewportTransform screen;
	int left, top, right, bottom;
	if (!TieScene2dViewport_ComputeXformForSourceAspect(width, height, source_w, source_h, snap->landru_pixel_aspect,
														&screen) ||
		!TieScene2dViewport_MapEdge(screen.region_x, screen.region_w, source_w, state->left, &left) ||
		!TieScene2dViewport_MapEdge(screen.region_y, screen.region_h, source_h, state->top, &top) ||
		!TieScene2dViewport_MapEdge(screen.region_x, screen.region_w, source_w, state->right, &right) ||
		!TieScene2dViewport_MapEdge(screen.region_y, screen.region_h, source_h, state->bottom, &bottom) ||
		right <= left || bottom <= top)
		return;
	const float middle_x = (float)(state->left + ((state->right - state->left) >> 1));
	const float middle_y = (float)(state->top + ((state->bottom - state->top) >> 1));
	const float part = state->progress;
	const MapView view = {
		.art = art,
		.list = list,
		.snap = snap,
		.state = state,
		.area = { left, top, right - left, bottom - top },
		.middle_x = (float)screen.region_x + middle_x * screen.scale_x,
		.middle_y = (float)screen.region_y + middle_y * screen.scale_y,
		.pixel_x = screen.scale_x,
		.pixel_y = screen.scale_y,
		.center_x = Blend(state->before.center_x, state->now.center_x, part),
		.center_y = Blend(state->before.center_y, state->now.center_y, part),
		.scale_x = Blend(state->before.scale_x, state->now.scale_x, part),
		.scale_y = Blend(state->before.scale_y, state->now.scale_y, part),
		.thickness = fmaxf(THICKNESS * screen.scale_y, 1.0f),
	};
	DrawGrid(&view);
	for (int i = 0; i < TIE_BRIEF_MAP_SLOTS; ++i)
		DrawHighlight(&view, i);
	for (int i = 0; i < TIE_BRIEF_MAP_SLOTS; ++i)
		DrawLabel(&view, i);
	for (int i = 0; i < state->ship_count; ++i) {
		if (state->ships[i].shown)
			DrawShip(&view, &state->ships[i], 0.0f, 0.0f, NULL);
	}
}
