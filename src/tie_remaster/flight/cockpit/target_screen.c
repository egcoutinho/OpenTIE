#include "tie_remaster/flight/cockpit/target_screen.h"

#include "tie_remaster/flight/cockpit/screen_text.h"
#include "tie_remaster/flight/cockpit/text.h"
#include "tie_remaster/flight/target_display.h"
#include "tie_remaster/scene2d/srgb_math.h"
#include "tie_runtime/runtime/exports.h"
#include "tie_runtime/snapshot/snapshot.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Layout ---------------------------------------------------------------------------------------------------
 *
 * The cell is the 256 x 128 image of the target display in the HUD (dynamic_cockpit.c), at 3 atlas pixels to the
 * image's pixel. The picture and the source rectangle are in the image's pixels. OpenXWA writes the text in a pane
 * of 345 x 180 pixels, at 1.44 pixels to the image's one, whose corner is at (8, 1) in the image; the text's
 * positions below are its positions in that pane (hud.c:2716-2771). */

#define IMAGE_SCALE TIE_SCREEN_TEXT_IMAGE_SCALE
#define PANE_X 8.0f
#define PANE_Y 1.0f
#define PANE_W 345

const TieTargetScreenPlace kTieTargetScreenCell = {
	TIE_TARGET_SCREEN_X,
	TIE_TARGET_SCREEN_Y,
	IMAGE_SCALE,
	{ TIE_TARGET_SCREEN_X, TIE_TARGET_SCREEN_Y, TIE_TARGET_SCREEN_W, TIE_TARGET_SCREEN_H },
};

static const float kSource[4] = { 12.5f, 5.5f, 245.5f, 128.0f }; /* dc_sources[] "targeting_computer" */
static const float kPicture[4] = { 58.0f, 12.0f, 140.0f, 114.0f }; /* x, y, w, h */

enum {
	NAME_Y = 20,
	ORDER_Y = 34,
	SHIELD_X = 17,
	SHIELD_VALUE_X = 23,
	UPPER_Y = 84, /* shields and systems */
	HULL_X = 21,
	HULL_VALUE_X = 25,
	LOWER_Y = 125, /* hull and distance */
	VALUE_DY = 12, /* a value is one line under its label */
	SYSTEMS_X = PANE_W - 51,
	SYSTEMS_VALUE_X = PANE_W - 46,
	DISTANCE_X = PANE_W - 49,
	DISTANCE_VALUE_X = PANE_W - 46,
	DISTANCE_POINT_DX = 14,
	DISTANCE_FRACTION_DX = 17,
	CARGO_X = 21,
	RIGHT_X = PANE_W - 14,
	CARGO_Y = 162,
	TRAINING_X = 100, /* the five lines of a training course, which XWA doesn't have */
	TRAINING_Y = 48,
	TRAINING_DY = 20,
};

/* TFTC-C's labels (STRINGS.TXT). */
#define LABEL_SHIELDS "SHD%"
#define LABEL_HULL "HULL%"
#define LABEL_SYSTEMS "SYS%"
#define LABEL_DISTANCE "DIST"

/* The game's text colours. */
enum { COLOR_NAME = 0x43, COLOR_VALUE = 0x46, COLOR_ORDER = 0x4E, COLOR_COMPONENT = 0x52 };

/* The palette colour of the marker of the selected component. */
#define MARKER_COLOR 0xCE

/* ---- Text ----------------------------------------------------------------------------------------------------- */

struct TieTargetScreen {
	TieScreenFont large, small; /* the name; everything else */
	bool ready;
};

TieTargetScreen* TieTargetScreen_Create(void) { return (TieTargetScreen*)calloc(1, sizeof(TieTargetScreen)); }

void TieTargetScreen_Destroy(TieTargetScreen* screen) {
	if (!screen)
		return;
	TieScreenFont_Release(&screen->large);
	TieScreenFont_Release(&screen->small);
	free(screen);
}

bool TieTargetScreen_LoadFont(TieTargetScreen* screen, const AeronFontFace* face, AeronCommandBuffer* cmd) {
	if (!screen)
		return false;
	screen->ready = TieScreenFont_Load(&screen->large, 16, face, cmd, "targeting computer") &&
					TieScreenFont_Load(&screen->small, 12, face, cmd, "targeting computer");
	return screen->ready;
}

/* A percentage, three characters wide. The game hasn't painted the value yet when it is negative. */
static void DrawPercent(const TieScreenTextOutput* out, const TieScreenFont* font, int x, int y, int instrument,
						uint8_t color) {
	const int value = out->snap->hud.instruments[instrument].value;
	char text[8];
	if (value < 0)
		return;
	snprintf(text, sizeof text, "%3d", value > 999 ? 999 : value);
	TieScreenText_Draw(out, font, x, y, text, color);
}

/* The order line, centred the way hud.c does it: each part gives up its own half, and the number counts as "0:00"
 * whatever it is. */
static void DrawOrder(const TieScreenTextOutput* out, const TieScreenFont* font, uint8_t color) {
	const TieHudState* hud = &out->snap->hud;
	if (!hud->target_order_line[0])
		return;
	int x = PANE_W / 2 - TieScreenText_Width(font, hud->target_order_line) / 2;
	if (hud->target_order_suffix[0])
		x -= TieScreenText_Width(font, " - 0:00") / 2;
	x = TieScreenText_Draw(out, font, x, ORDER_Y, hud->target_order_line, color);
	if (hud->target_order_suffix[0]) {
		x = TieScreenText_Draw(out, font, x, ORDER_Y, " -", color);
		TieScreenText_Draw(out, font, x, ORDER_Y, hud->target_order_suffix, color);
	}
}

/* The component at the right end of the bottom line; the percent has room for "100% " (hud.c:13310-13330). */
static void DrawComponent(const TieScreenTextOutput* out, const TieScreenFont* font, uint8_t color) {
	const TieHudState* hud = &out->snap->hud;
	if (!hud->target_component_line[0])
		return;
	int x = RIGHT_X - TieScreenText_Width(font, hud->target_component_line);
	if (hud->target_component_percent == 0xFFu) {
		TieScreenText_Draw(out, font, x, CARGO_Y, hud->target_component_line, color);
		return;
	}
	char percent[8];
	snprintf(percent, sizeof percent, " %3u%%", (unsigned)hud->target_component_percent);
	x -= TieScreenText_Width(font, "100% ");
	x = TieScreenText_Draw(out, font, x, CARGO_Y, hud->target_component_line, color);
	TieScreenText_Draw(out, font, x, CARGO_Y, percent, color);
}

/* A training course shows its counters in place of the target (gate_trainingupdatecrt; the colours are its own). */
static void DrawTraining(const TieScreenTextOutput* out, const TieScreenFont* font) {
	const TieHudState* hud = &out->snap->hud;
	const struct {
		uint8_t label_color, value_color;
		int digits;
		unsigned value;
	} rows[5] = {
		{ 0x49, 0x4A, 2, hud->training.level },
		{ 0x45, 0x46, 3, hud->training.gates_remaining },
		{ 0x45, 0x46, 3, hud->training.gates_passed },
		{ 0x4D, 0x4E, 3, hud->training.targets_hit },
		{ 0x51, 0x52, 6, (unsigned)hud->training.score },
	};
	for (int i = 0; i < 5; ++i) {
		const int y = TRAINING_Y + i * TRAINING_DY;
		const char* label = TieRecoveredData_GateLabel(i);
		char value[16];
		snprintf(value, sizeof value, i == 0 ? "%0*u" : "%*u", rows[i].digits, rows[i].value);
		if (label)
			TieScreenText_Draw(out, font, TRAINING_X, y, label, TieCockpitText_RemapColor(rows[i].label_color));
		TieScreenText_Draw(out, font, PANE_W - TRAINING_X - TieScreenText_Width(font, value), y, value,
						   TieCockpitText_RemapColor(rows[i].value_color));
	}
}

void TieTargetScreen_RecordText(const TieTargetScreen* screen, AeronDrawList2D* list, const TieSnapshot* snap,
								const TieTargetScreenPlace* place) {
	if (!screen || !screen->ready || !list || !snap)
		return;
	const TieHudState* hud = &snap->hud;
	const TieScreenTextOutput out = {
		.list = list,
		.snap = snap,
		.x = place->x + PANE_X * place->scale,
		.y = place->y + PANE_Y * place->scale,
		.area = place->area,
		.zoom = place->scale / IMAGE_SCALE,
	};
	const TieScreenFont *large = &screen->large, *small = &screen->small;
	if (hud->training.active) {
		DrawTraining(&out, small);
		return;
	}
	if (!TieFlightTargetDisplay_Visible(snap))
		return;
	const uint8_t value_color = TieCockpitText_RemapColor(COLOR_VALUE);
	TieScreenText_Draw(&out, large, (PANE_W - TieScreenText_Width(large, hud->target_name)) / 2, NAME_Y,
					   hud->target_name, TieCockpitText_RemapColor(COLOR_NAME));
	DrawOrder(&out, small, TieCockpitText_RemapColor(COLOR_ORDER));

	TieScreenText_Draw(&out, small, SHIELD_X, UPPER_Y, LABEL_SHIELDS, value_color);
	DrawPercent(&out, small, SHIELD_VALUE_X, UPPER_Y + VALUE_DY, TIE_HUDI_TARGET_SHIELD_PCT, value_color);
	TieScreenText_Draw(&out, small, HULL_X, LOWER_Y, LABEL_HULL, value_color);
	DrawPercent(&out, small, HULL_VALUE_X, LOWER_Y + VALUE_DY, TIE_HUDI_TARGET_HULL_PCT, value_color);
	TieScreenText_Draw(&out, small, SYSTEMS_X, UPPER_Y, LABEL_SYSTEMS, value_color);
	DrawPercent(&out, small, SYSTEMS_VALUE_X, UPPER_Y + VALUE_DY, TIE_HUDI_TARGET_SUBSYSTEM_PCT, value_color);

	TieScreenText_Draw(&out, small, DISTANCE_X, LOWER_Y, LABEL_DISTANCE, value_color);
	const int whole = hud->instruments[TIE_HUDI_TARGET_DIST_KM_INT].value;
	const int fraction = hud->instruments[TIE_HUDI_TARGET_DIST_KM_FRAC].value;
	if (whole >= 0 && whole <= 99 && fraction >= 0 && fraction <= 99) {
		char text[8];
		const int y = LOWER_Y + VALUE_DY;
		snprintf(text, sizeof text, "%2d", whole);
		TieScreenText_Draw(&out, small, DISTANCE_VALUE_X, y, text, value_color);
		TieScreenText_Draw(&out, small, DISTANCE_VALUE_X + DISTANCE_POINT_DX, y, ".", value_color);
		snprintf(text, sizeof text, "%02d", fraction);
		TieScreenText_Draw(&out, small, DISTANCE_VALUE_X + DISTANCE_FRACTION_DX, y, text, value_color);
	}

	TieScreenText_Draw(&out, small, CARGO_X, CARGO_Y, hud->target_cargo, value_color);
	DrawComponent(&out, small, TieCockpitText_RemapColor(COLOR_COMPONENT));
}

/* ---- Picture -------------------------------------------------------------------------------------------------- */

void TieTargetScreen_RecordGraphics(const TieTargetScreen* screen, AeronDrawList2D* list, const TieSnapshot* snap,
									const TieTargetScreenPlace* place) {
	TieTargetPicture picture;
	if (!screen || !list || !snap || !TieFlightTargetDisplay_Picture(&picture))
		return;
	const float x = place->x + kPicture[0] * place->scale;
	const float y = place->y + kPicture[1] * place->scale;
	const float w = kPicture[2] * place->scale, h = kPicture[3] * place->scale;
	const int left = (int)floorf(x), top = (int)floorf(y);
	const AeronRectI area = { left, top, (int)ceilf(x + w) - left, (int)ceilf(y + h) - top };
	AeronDrawList2DSprite sprite = { 0 };
	sprite.texture = picture.texture;
	sprite.src_u1 = sprite.src_v1 = 1.0f;
	sprite.dst_x = x;
	sprite.dst_y = y;
	sprite.dst_w = w;
	sprite.dst_h = h;
	sprite.tint[0] = sprite.tint[1] = sprite.tint[2] = sprite.tint[3] = 1.0f;
	sprite.blend = AERON_BLIT2D_BLEND_PMA;
	sprite.filter = AERON_BLIT2D_FILTER_LINEAR;
	sprite.scissor = area;
	AeronDrawList_AddSprite(list, &sprite);

	if (!picture.has_marker)
		return;
	/* The outline of a square of 4 x 4 classic pixels, one pixel thick (hud_cmd.c); the classic picture is 176 x 144
	 * pixels in OpenXWA. */
	const float px = w / 176.0f, py = h / 144.0f;
	const float mx = x + picture.marker_x * w - 2.0f * px, my = y + picture.marker_y * h - 2.0f * py;
	float color[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	TieScene2dSrgb_PalToLinearRgb(snap->palette[MARKER_COLOR], &color[0], &color[1], &color[2]);
	AeronDrawList_AddFill(list, mx, my, 4.0f * px, py, color, AERON_BLIT2D_BLEND_PMA, &area);
	AeronDrawList_AddFill(list, mx, my + 3.0f * py, 4.0f * px, py, color, AERON_BLIT2D_BLEND_PMA, &area);
	AeronDrawList_AddFill(list, mx, my + py, px, 2.0f * py, color, AERON_BLIT2D_BLEND_PMA, &area);
	AeronDrawList_AddFill(list, mx + 3.0f * px, my + py, px, 2.0f * py, color, AERON_BLIT2D_BLEND_PMA, &area);
}

void TieTargetScreen_SourceRect(float out[4]) {
	out[0] = (float)TIE_TARGET_SCREEN_X + kSource[0] * IMAGE_SCALE;
	out[1] = (float)TIE_TARGET_SCREEN_Y + kSource[1] * IMAGE_SCALE;
	out[2] = (float)TIE_TARGET_SCREEN_X + kSource[2] * IMAGE_SCALE;
	out[3] = (float)TIE_TARGET_SCREEN_Y + kSource[3] * IMAGE_SCALE;
}
