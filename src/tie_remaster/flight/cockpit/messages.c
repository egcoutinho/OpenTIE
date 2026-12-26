#include "tie_remaster/flight/cockpit/messages.h"

#include "aeron/aeron.h"
#include "aeron/image.h"
#include "aeron/log.h"
#include "aeron/scene/font_atlas.h"
#include "tie_remaster/flight/cockpit/text.h"
#include "tie_remaster/flight/cockpit3d.h"
#include "tie_remaster/scene2d/srgb_math.h"
#include "tie_runtime/snapshot/snapshot.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The font of the options window: white letters in a picture, with their sizes in a .fnt file. */
#define FONT_FILE "assets/fonts/menu"
#define FONT_MAX_BYTES ((size_t)8 * 1024 * 1024)
#define FONT_CAP_HEIGHT 55.0f /* a capital letter in the picture, in pixels */

/* The size of OpenXWA's flight messages (FlightText_SetFontTier(1) at the 1.44 HUD scale): DejaVu Sans with 16 HUD
 * pixels to the em. The letters here have the height of its capitals and stand on its baseline. */
#define FONT_SIZE 16
#define HUD_SCALE 1.44f
#define CAP_HEIGHT 0.729f /* in em */
#define BASELINE 0.928f	  /* from the top of a line to its baseline, in em */

/* The tops of OpenXWA's two message lines, as fractions of the height (hud.c:2720-2728). */
#define LINE_READY 0.0729927f
#define LINE_SYSTEM 0.1333333f

#define FIRST_CHAR 32
#define CHAR_COUNT 95 /* the printable ASCII characters */
#define ATLAS_COLUMNS 16
#define ATLAS_ROWS 6
#define SHADOW_COLOR 0x40
#define VALUE_COLOR 0x43 /* the training course's timer and bonus */
#define TEXT_CAPACITY 224 /* a message of 70 characters with its colours, and the training values */

struct TieCockpitMessages {
	AeronFontAtlas source; /* the font as the file has it, for its letters' sizes */
	uint8_t* source_rgba;  /* its picture */
	bool source_tried;
	AeronFontAtlas atlas; /* the letters at the size of the screen */
	float em_pixels;	  /* the size that `atlas` was made for, or 0 */
	bool ready;
};

TieCockpitMessages* TieCockpitMessages_Create(void) {
	return (TieCockpitMessages*)calloc(1, sizeof(TieCockpitMessages));
}

void TieCockpitMessages_Destroy(TieCockpitMessages* messages) {
	if (!messages)
		return;
	AeronFontAtlas_Release(&messages->atlas);
	AeronFontAtlas_Release(&messages->source);
	free(messages->source_rgba);
	free(messages);
}

/* The size of a HUD pixel on the screen (hud_layout.c:70, 150-155). */
static float HudPixel(int rt_w, int rt_h) {
	return fminf((float)rt_h / 600.0f, (float)rt_w / 800.0f) / HUD_SCALE;
}

static bool LoadSource(TieCockpitMessages* messages, AeronCommandBuffer* cmd) {
	if (messages->source_tried)
		return messages->source_rgba != NULL;
	messages->source_tried = true;
	AeronFontAtlas* source = &messages->source;
	int width = 0, height = 0;
	uint8_t* rgba = NULL;
	if (AeronFontAtlas_LoadVfs(source, cmd, Aeron_GetVfs(), AERON_VFS_ROOT_RESOURCE, FONT_FILE, FONT_MAX_BYTES))
		rgba = Aeron_ImageReadPngRgba8(Aeron_GetVfs(), AERON_VFS_ROOT_RESOURCE, FONT_FILE ".png", &width, &height);
	if (!rgba || width != source->atlas_w || height != source->atlas_h || source->first_char != FIRST_CHAR ||
		source->num_chars < CHAR_COUNT) {
		Aeron_LogWarn("tie.cockpit3d", "cannot load " FONT_FILE "; the messages stay in the bar");
		free(rgba);
		return false;
	}
	messages->source_rgba = rgba;
	return true;
}

/* How much of the source's letter `glyph` is in the rectangle (x0, y0)-(x1, y1) of its cell, from 0 to 1. */
static float Coverage(const TieCockpitMessages* messages, const AeronFontGlyph* glyph, float x0, float y0, float x1,
					  float y1) {
	const float area = (x1 - x0) * (y1 - y0);
	x0 = fmaxf(x0, 0.0f);
	y0 = fmaxf(y0, 0.0f);
	x1 = fminf(x1, (float)glyph->atlas_w);
	y1 = fminf(y1, (float)glyph->atlas_h);
	float sum = 0.0f;
	for (int y = (int)y0; (float)y < y1; ++y) {
		const float h = fminf(y1, (float)(y + 1)) - fmaxf(y0, (float)y);
		const uint8_t* row = messages->source_rgba +
							 ((size_t)(glyph->atlas_y + y) * (size_t)messages->source.atlas_w + glyph->atlas_x) * 4;
		for (int x = (int)x0; (float)x < x1; ++x)
			sum += h * (fminf(x1, (float)(x + 1)) - fmaxf(x0, (float)x)) * (float)row[x * 4 + 3];
	}
	return sum / (area * 255.0f);
}

/* Makes the letters at `scale` times the size of the source. The picture is about three times larger than the screen
 * needs, so each pixel takes the average of all the source pixels under it; the texture filter would skip some of them
 * and leave the letters jagged. */
static bool BuildAtlas(TieCockpitMessages* messages, AeronCommandBuffer* cmd, float scale) {
	const AeronFontAtlas* source = &messages->source;
	/* Every letter has a cell of the same size: its left edge is the pen, and row 0 is `top` from the baseline. */
	const int top = (int)floorf(-(float)source->baseline * scale);
	const int cell_w = (int)ceilf((float)source->cell_w * scale);
	const int cell_h = (int)ceilf((float)(source->cell_h - source->baseline) * scale) - top;
	const int width = cell_w * ATLAS_COLUMNS, height = cell_h * ATLAS_ROWS;
	uint8_t* pixels = (uint8_t*)calloc((size_t)width * (size_t)height, 4);
	if (!pixels)
		return false;
	AeronFontGlyph glyphs[CHAR_COUNT] = { 0 };
	for (int i = 0; i < CHAR_COUNT; ++i) {
		const AeronFontGlyph* from = &source->glyphs[i];
		AeronFontGlyph* to = &glyphs[i];
		to->atlas_x = (uint16_t)(i % ATLAS_COLUMNS * cell_w);
		to->atlas_y = (uint16_t)(i / ATLAS_COLUMNS * cell_h);
		to->atlas_w = (uint16_t)cell_w;
		to->atlas_h = (uint16_t)cell_h;
		to->advance = (uint16_t)lroundf((float)from->advance * scale);
		to->offset_y = (int16_t)top;
		for (int y = 0; y < cell_h; ++y) {
			const float y0 = (float)source->baseline + (float)(top + y) / scale;
			for (int x = 0; x < cell_w; ++x) {
				const float x0 = (float)x / scale;
				const float coverage = Coverage(messages, from, x0, y0, x0 + 1.0f / scale, y0 + 1.0f / scale);
				uint8_t* pixel = pixels + ((size_t)(to->atlas_y + y) * (size_t)width + to->atlas_x + (size_t)x) * 4;
				memset(pixel, (int)lroundf(fminf(coverage, 1.0f) * 255.0f), 4);
			}
		}
	}
	const AeronFontAtlasRgba8Desc desc = {
		.pixels = pixels,
		.width = width,
		.height = height,
		.pitch = (size_t)width * 4,
		.first_char = FIRST_CHAR,
		.cell_w = (uint16_t)cell_w,
		.cell_h = (uint16_t)cell_h,
		.baseline = (uint16_t)-top,
		.glyphs = glyphs,
		.glyph_count = CHAR_COUNT,
		.format = AERON_TEXTURE_FORMAT_RGBA8_UNORM,
		.color_space = AERON_COLOR_SPACE_LINEAR_SRGB,
		.alpha_mode = AERON_IMAGE_ALPHA_PREMULTIPLIED,
		.debug_name = "flight messages",
	};
	const bool ok = AeronFontAtlas_InitRgba8(&messages->atlas, cmd, &desc) != 0;
	free(pixels);
	return ok;
}

/* The size of the font's letters on the screen, relative to the source's picture. */
static float FontScale(float em_pixels) { return em_pixels * CAP_HEIGHT / FONT_CAP_HEIGHT; }

void TieCockpitMessages_Prepare(TieCockpitMessages* messages, AeronCommandBuffer* cmd, int rt_w, int rt_h) {
	if (!messages || !cmd || !TieFlightCockpit3d_Enabled() || !LoadSource(messages, cmd))
		return;
	const float em_pixels = FONT_SIZE * HudPixel(rt_w, rt_h);
	if (em_pixels == messages->em_pixels)
		return;
	messages->em_pixels = em_pixels;
	AeronFontAtlas_Release(&messages->atlas);
	messages->ready = BuildAtlas(messages, cmd, FontScale(em_pixels));
	if (!messages->ready)
		Aeron_LogWarn("tie.cockpit3d", "cannot make the message font at %.1f pixels; the messages stay in the bar",
					  em_pixels);
}

bool TieCockpitMessages_Floating(const TieCockpitMessages* messages, const TieSnapshot* snap) {
	if (!messages || !messages->ready || !snap || !TieFlightCockpit3d_Enabled())
		return false;
	return snap->replay_pod.active || snap->cockpit.view_idx == 18 || !snap->cockpit.view_name[0] ||
		   TieFlightCockpit3d_ModernHud(snap);
}

uint64_t TieCockpitMessages_Hash(const TieCockpitMessages* messages, const TieSnapshot* snap) {
	if (!TieCockpitMessages_Floating(messages, snap))
		return 0;
	uint64_t hash = 1469598103934665603ull;
	if (snap->hud.msg_bar.present) {
		hash = (hash ^ (snap->hud.msg_bar.side + 1u)) * 1099511628211ull;
		for (const char* c = snap->hud.msg_bar.body; *c; ++c)
			hash = (hash ^ (uint8_t)*c) * 1099511628211ull;
	}
	return hash;
}

/* ---- Text ----------------------------------------------------------------------------------------------------- */

/* The character's place in the font, or -1 for those below the space (a message can start with its type), which take no
 * room. A character that the font doesn't have shows as a question mark. */
static int CharIndex(char c) {
	const uint8_t u = (uint8_t)c;
	if (u < FIRST_CHAR)
		return -1;
	return u < FIRST_CHAR + CHAR_COUNT ? u - FIRST_CHAR : '?' - FIRST_CHAR;
}

/* The room that a character takes, in screen pixels. */
static float CharAdvance(const TieCockpitMessages* messages, char c) {
	const int index = CharIndex(c);
	return index < 0 ? 0.0f : (float)messages->source.glyphs[index].advance * FontScale(messages->em_pixels);
}

/* The width of `text` in screen pixels. 0xFE and the byte after it are a colour, not characters. */
static float TextWidth(const TieCockpitMessages* messages, const char* text) {
	float width = 0.0f;
	for (const char* c = text; *c; ++c) {
		if ((uint8_t)*c != 0xFEu)
			width += CharAdvance(messages, *c);
		else if (!*++c)
			break;
	}
	return width;
}

/* Draws `text` from (`x`, `top`) in screen pixels. `color` is a palette index, and so are the colours of the text's
 * 0xFE escapes; `one_color` ignores the escapes' colours. The letters are placed at whole pixels, so they stay sharp. */
static void DrawText(const TieCockpitMessages* messages, AeronDrawList2D* list, const TieSnapshot* snap, float x,
					 float top, const char* text, uint8_t color, bool one_color) {
	const AeronFontAtlas* atlas = &messages->atlas;
	const float baseline = floorf(top + BASELINE * messages->em_pixels + 0.5f);
	float r, g, b;
	TieScene2dSrgb_PalToLinearRgb(snap->palette[color], &r, &g, &b);
	for (const char* c = text; *c; ++c) {
		const uint8_t u = (uint8_t)*c;
		if (u == 0xFEu) {
			if (!*++c)
				break;
			if (!one_color)
				TieScene2dSrgb_PalToLinearRgb(snap->palette[(uint8_t)*c], &r, &g, &b);
			continue;
		}
		const int index = CharIndex(*c);
		if (index < 0)
			continue;
		if (u != ' ') {
			const AeronFontGlyph* glyph = &atlas->glyphs[index];
			AeronDrawList2DSprite sprite = { 0 };
			sprite.texture = atlas->texture;
			sprite.src_u0 = (float)glyph->atlas_x / (float)atlas->atlas_w;
			sprite.src_v0 = (float)glyph->atlas_y / (float)atlas->atlas_h;
			sprite.src_u1 = (float)(glyph->atlas_x + glyph->atlas_w) / (float)atlas->atlas_w;
			sprite.src_v1 = (float)(glyph->atlas_y + glyph->atlas_h) / (float)atlas->atlas_h;
			sprite.dst_x = floorf(x + 0.5f);
			sprite.dst_y = baseline + (float)glyph->offset_y;
			sprite.dst_w = (float)glyph->atlas_w;
			sprite.dst_h = (float)glyph->atlas_h;
			sprite.tint[0] = r;
			sprite.tint[1] = g;
			sprite.tint[2] = b;
			sprite.tint[3] = 1.0f;
			sprite.blend = AERON_BLIT2D_BLEND_PMA;
			sprite.filter = AERON_BLIT2D_FILTER_NEAREST;
			AeronDrawList_AddSprite(list, &sprite);
		}
		x += CharAdvance(messages, *c);
	}
}

/* Draws a line in the middle of the screen, over its shadow one HUD pixel to the right. As in OpenXWA, the full stop
 * that the game adds at the end doesn't count for the middle (hud.c:16542). */
static void DrawLine(const TieCockpitMessages* messages, AeronDrawList2D* list, const TieSnapshot* snap, int rt_w,
					 int rt_h, float line, const char* text, uint8_t color, bool added_stop) {
	const float hud_pixel = HudPixel(rt_w, rt_h);
	const float width = TextWidth(messages, text) - (added_stop ? CharAdvance(messages, '.') : 0.0f);
	const float x = ((float)rt_w - width) * 0.5f;
	const float top = line * (float)rt_h;
	DrawText(messages, list, snap, x + hud_pixel, top, text, TieCockpitText_RemapColor(SHADOW_COLOR), true);
	DrawText(messages, list, snap, x, top, text, color, false);
}

/* ---- Messages ------------------------------------------------------------------------------------------------- */

/* Turns the message's colour marks into escapes. The game ends a message with a full stop when it has no other mark;
 * OpenXWA doesn't add it after another full stop, so a second one is removed. Returns whether a stop was added. */
static bool BuildBody(const char* body, int start, uint8_t color, char out[TEXT_CAPACITY]) {
	const int length = TieCockpitText_BuildMsgBodyWithColors(body, start, color, out, TEXT_CAPACITY);
	if (length < 1 || out[length - 1] != '.')
		return false;
	if (length > 1 && out[length - 2] == '.') {
		out[length - 1] = '\0';
		return false;
	}
	return true;
}

/* The end of a training level: the game paints the time left and the bonus into the gaps of its message ("Time Left:
 *      Bonus:"). The first gap is the only long run of spaces, whatever the language. Returns false, leaving the text
 * as it was, when the message has no such gap. */
static bool InsertTrainingValues(char text[TEXT_CAPACITY], uint8_t color, const char* timer, const char* bonus) {
	const char* gap = strstr(text, "    ");
	if (!gap)
		return false;
	const char value_color = (char)TieCockpitText_RemapColor(VALUE_COLOR);
	const char* rest = gap + strspn(gap, " ");
	char out[TEXT_CAPACITY];
	const int length = snprintf(out, sizeof out, "%.*s \xFE%c%s\xFE%c  %s \xFE%c%s", (int)(gap - text), text,
								value_color, timer, (char)color, rest, value_color, bonus);
	if (length < 0 || length >= (int)sizeof out)
		return false;
	memcpy(text, out, (size_t)length + 1);
	return true;
}

void TieCockpitMessages_Record(const TieCockpitMessages* messages, AeronDrawList2D* list, const TieSnapshot* snap,
							   int rt_w, int rt_h) {
	if (!list || rt_w <= 0 || rt_h <= 0 || !TieCockpitMessages_Floating(messages, snap))
		return;
	char text[TEXT_CAPACITY];

	/* The replay's own messages. They take the lower line because the top of the replay's frame covers the upper one.
	 * The colour is a palette index already. */
	if (snap->replay_pod.active) {
		const TieReplayPodText* message = &snap->replay_pod.text[TIE_REPLAY_POD_TEXT_MESSAGE];
		if (!message->active || !message->text[0])
			return;
		const bool added_stop = BuildBody(message->text, 0, message->color, text);
		DrawLine(messages, list, snap, rt_w, rt_h, LINE_SYSTEM, text, message->color, added_stop);
		return;
	}

	const TieHudState* hud = &snap->hud;
	const bool bonus_active = hud->training.active && hud->training.bonus_active;
	char timer[12] = "", bonus[12] = "";
	if (bonus_active) {
		snprintf(timer, sizeof timer, "%02u:%02u", (unsigned)hud->training.timer_min % 100u,
				 (unsigned)hud->training.timer_sec % 100u);
		snprintf(bonus, sizeof bonus, "%05u", (unsigned)(uint16_t)hud->training.bonus);
	}

	bool values_shown = !bonus_active;
	float free_line = LINE_SYSTEM;
	if (hud->msg_bar.present) {
		int start = 0;
		const uint8_t color = TieCockpitText_RemapColor(TieCockpitText_PickMsgBaseColor(
			hud->msg_bar.body, hud->msg_bar.msg_type, hud->msg_bar.side, &start));
		const bool added_stop = BuildBody(hud->msg_bar.body, start, color, text);
		if (bonus_active)
			values_shown = InsertTrainingValues(text, color, timer, bonus);
		/* Ship systems, prompts and acknowledgements take OpenXWA's system line; the others its ready line. */
		const uint8_t type = hud->msg_bar.msg_type;
		const bool system = type == 3 || type == 4 || type == 7;
		DrawLine(messages, list, snap, rt_w, rt_h, system ? LINE_SYSTEM : LINE_READY, text, color, added_stop);
		if (system)
			free_line = LINE_READY;
	}
	/* Another message is up: the values go in the other line. */
	if (!values_shown) {
		snprintf(text, sizeof text, "%s  %s", timer, bonus);
		DrawLine(messages, list, snap, rt_w, rt_h, free_line, text, TieCockpitText_RemapColor(VALUE_COLOR), false);
	}
}
