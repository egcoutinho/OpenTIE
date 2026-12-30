#include "tie_app/notice.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aeron/aeron.h"
#include "aeron/image.h"
#include "tie_app/settings/settings.h"

#define NOTICE_US 2000000u
#define NOTICE_COLOR 0.83f /* linear, a soft white */

/* The size of the floating messages (cockpit/messages.c). The line is between the instruments at the top of
 * the cockpits, such as the TIE Avenger's, and the reticle. */
#define NOTICE_LINE 0.3f /* the top, as a fraction of the height */
#define NOTICE_EM 16.0f		   /* in HUD pixels */
#define NOTICE_HUD_SCALE 1.44f
#define NOTICE_CAP_HEIGHT 0.729f /* in em */
#define NOTICE_BASELINE 0.928f	 /* from the top of a line to its baseline, in em */
#define FONT_CAP_HEIGHT 55.0f	 /* a capital letter in the font's picture, in pixels */

/* The dark box behind the text. */
#define NOTICE_BOX_OPACITY 0.9f
#define NOTICE_BOX_COLOR 0.004f /* linear */
#define NOTICE_BOX_SIDES 0.6f	/* the room around the letters, in em */
#define NOTICE_BOX_ABOVE 0.45f
#define NOTICE_BOX_BELOW 0.55f /* from the baseline */
#define NOTICE_BOX_CORNER 0.25f

static struct {
	const AeronFontAtlas* font;
	uint8_t* letters; /* the font's picture */
	char text[64];
	uint64_t until_us; /* 0 before the first frame that shows it */
	AeronTexture* texture;
	AeronRectI rect;	/* where it goes, in logical units */
	/* The size of the game's part of the window that it was drawn for, in pixels and logical units. */
	int pixels_w, pixels_h, logical_w, logical_h;
} s_notice;

bool TieNotice_Init(const AeronFontAtlas* font, const char* font_path) {
	char path[512];
	int width = 0, height = 0;
	snprintf(path, sizeof path, "%s.png", font_path);
	uint8_t* letters =
		Aeron_ImageReadPngRgba8(Aeron_GetVfs(), AERON_VFS_ROOT_RESOURCE, path, &width, &height);
	if (!letters || width != font->atlas_w || height != font->atlas_h) {
		Aeron_LogWarn("tie", "cannot read %s; the hotkeys' notices don't show", path);
		free(letters);
		return false;
	}
	s_notice.font = font;
	s_notice.letters = letters;
	return true;
}

static void TieNotice_Clear(void) {
	if (s_notice.texture)
		Aeron_DestroyTexture(s_notice.texture);
	s_notice.texture = NULL;
	s_notice.text[0] = '\0';
	s_notice.until_us = 0;
}

void TieNotice_Shutdown(void) {
	TieNotice_Clear();
	free(s_notice.letters);
	memset(&s_notice, 0, sizeof s_notice);
}

void TieNotice_Show(const char* text) {
	TieNotice_Clear();
	if (s_notice.letters)
		snprintf(s_notice.text, sizeof s_notice.text, "%s", text);
}

/* Hides the notice if it shows `text`. */
void TieNotice_Dismiss(const char* text) {
	if (strcmp(s_notice.text, text) == 0)
		TieNotice_Clear();
}

static const AeronFontGlyph* TieNotice_Glyph(char c) {
	const int index = (uint8_t)c - s_notice.font->first_char;
	return index >= 0 && index < s_notice.font->num_chars ? &s_notice.font->glyphs[index] : NULL;
}

/* How much of the square of `size` source pixels at (`x`, `y`) of a letter's cell is covered, from 0 to 1.
 * The font's picture is larger than the screen needs, so each pixel takes the average of all the source
 * pixels under it. */
static float TieNotice_Coverage(const AeronFontGlyph* glyph, float x, float y, float size) {
	const float x0 = fmaxf(x, 0.0f), x1 = fminf(x + size, (float)glyph->atlas_w);
	const float y0 = fmaxf(y, 0.0f), y1 = fminf(y + size, (float)glyph->atlas_h);
	float sum = 0.0f;
	for (int row = (int)y0; (float)row < y1; ++row) {
		const float h = fminf(y1, (float)(row + 1)) - fmaxf(y0, (float)row);
		const uint8_t* source =
			s_notice.letters +
			((size_t)(glyph->atlas_y + row) * (size_t)s_notice.font->atlas_w + glyph->atlas_x) * 4;
		for (int column = (int)x0; (float)column < x1; ++column) {
			const float w = fminf(x1, (float)(column + 1)) - fmaxf(x0, (float)column);
			sum += w * h * (float)source[column * 4 + 3];
		}
	}
	return fminf(sum / (size * size * 255.0f), 1.0f);
}

/* Draws the text into `pixels` (premultiplied, linear) with its baseline at `baseline`. The letters start at
 * whole pixels, so they stay sharp. */
static void TieNotice_DrawText(uint8_t* pixels, int width, int height, float x, int baseline, float scale,
							   float color) {
	const int top = (int)floorf((float)baseline - (float)s_notice.font->baseline * scale);
	const int bottom =
		(int)ceilf((float)baseline + (float)(s_notice.font->cell_h - s_notice.font->baseline) * scale);
	for (const char* c = s_notice.text; *c; ++c) {
		const AeronFontGlyph* glyph = TieNotice_Glyph(*c);
		if (!glyph)
			continue;
		const int left = (int)floorf(x + 0.5f);
		const int right = left + (int)ceilf((float)glyph->atlas_w * scale);
		for (int py = top < 0 ? 0 : top; py < bottom && py < height; ++py) {
			const float source_y = (float)s_notice.font->baseline + (float)(py - baseline) / scale;
			for (int px = left < 0 ? 0 : left; px < right && px < width; ++px) {
				const float source_x = (float)(px - left) / scale;
				const float cover = TieNotice_Coverage(glyph, source_x, source_y, 1.0f / scale);
				uint8_t* pixel = pixels + ((size_t)py * (size_t)width + (size_t)px) * 4;
				for (int i = 0; i < 4; ++i)
					pixel[i] = (uint8_t)lroundf((float)pixel[i] * (1.0f - cover) +
												(i < 3 ? color : 1.0f) * cover * 255.0f);
			}
		}
		x += (float)glyph->advance * scale;
	}
}

/* Fills the box from (`x0`, `y0`) to (`x1`, `y1`), with round corners, in empty `pixels`. */
static void TieNotice_DrawBox(uint8_t* pixels, int width, int height, float x0, float y0, float x1, float y1,
							  float corner) {
	for (int py = 0; py < height; ++py) {
		const float y = (float)py + 0.5f;
		const float dy = fmaxf(fmaxf(y0 + corner - y, y - (y1 - corner)), 0.0f);
		for (int px = 0; px < width; ++px) {
			const float x = (float)px + 0.5f;
			const float dx = fmaxf(fmaxf(x0 + corner - x, x - (x1 - corner)), 0.0f);
			const float cover = fmaxf(0.0f, fminf(corner + 0.5f - sqrtf(dx * dx + dy * dy), 1.0f));
			uint8_t* pixel = pixels + ((size_t)py * (size_t)width + (size_t)px) * 4;
			for (int i = 0; i < 4; ++i)
				pixel[i] =
					(uint8_t)lroundf((i < 3 ? NOTICE_BOX_COLOR : 1.0f) * NOTICE_BOX_OPACITY * cover * 255.0f);
		}
	}
}

/* Makes the texture. It has the size in pixels that Aeron gives its place in the window, so its pixels aren't
 * resampled. */
static bool TieNotice_Draw(const AeronRectI* content, int logical_w, int logical_h) {
	const float hud_pixel =
		fminf((float)content->height / 600.0f, (float)content->width / 800.0f) / NOTICE_HUD_SCALE;
	const float em = NOTICE_EM * hud_pixel;
	const float scale = em * NOTICE_CAP_HEIGHT / FONT_CAP_HEIGHT;
	float text_width = 0.0f;
	for (const char* c = s_notice.text; *c; ++c) {
		const AeronFontGlyph* glyph = TieNotice_Glyph(*c);
		text_width += glyph ? (float)glyph->advance * scale : 0.0f;
	}
	const float x = ((float)content->width - text_width) * 0.5f;
	const float top = NOTICE_LINE * (float)content->height;
	const int baseline = (int)floorf(top + NOTICE_BASELINE * em + 0.5f);

	/* A place with room for the box. */
	const float to_logical = (float)logical_h / (float)content->height;
	AeronRectI* rect = &s_notice.rect;
	rect->x = (int)fmaxf(floorf((x - em) * to_logical), 0.0f);
	rect->y = (int)floorf((top - em) * to_logical);
	rect->width = (int)ceilf((text_width + 5.0f * em) * to_logical);
	rect->height = (int)ceilf(3.0f * em * to_logical);
	const int left = rect->x * content->width / logical_w;
	const int up = rect->y * content->height / logical_h;
	const int width = rect->width * content->width / logical_w;
	const int height = rect->height * content->height / logical_h;
	if (width <= 0 || height <= 0)
		return false;

	uint8_t* pixels = (uint8_t*)calloc((size_t)width * (size_t)height, 4);
	if (!pixels)
		return false;
	const float text_left = x - (float)left, line = (float)(baseline - up);
	const float box_top = line - (NOTICE_CAP_HEIGHT + NOTICE_BOX_ABOVE) * em;
	const float box_right = text_left + text_width + NOTICE_BOX_SIDES * em;
	TieNotice_DrawBox(pixels, width, height, text_left - NOTICE_BOX_SIDES * em, box_top, box_right,
					  line + NOTICE_BOX_BELOW * em, NOTICE_BOX_CORNER * em);
	TieNotice_DrawText(pixels, width, height, text_left + hud_pixel, baseline - up, scale, 0.0f);
	TieNotice_DrawText(pixels, width, height, text_left, baseline - up, scale, NOTICE_COLOR);
	if (s_notice.texture)
		Aeron_DestroyTexture(s_notice.texture);
	s_notice.texture = Aeron_CreateTexture(&(AeronTextureDesc) {
		.width = width,
		.height = height,
		.mip_count = 1,
		.format = AERON_TEXTURE_FORMAT_RGBA8_UNORM,
		.usage = AERON_TEXTURE_USAGE_SAMPLED | AERON_TEXTURE_USAGE_TRANSFER_DST,
		.debug_name = "tie.notice",
	});
	const bool ok = s_notice.texture && Aeron_UploadTextureData(&(AeronTextureUploadDesc) {
											.texture = s_notice.texture,
											.width = width,
											.height = height,
											.pixels = pixels,
											.pitch = width * 4,
											.pixel_format = AERON_PIXEL_FORMAT_RGBA8888,
											.color_space = AERON_COLOR_SPACE_LINEAR_SRGB,
										});
	free(pixels);
	s_notice.pixels_w = content->width;
	s_notice.pixels_h = content->height;
	s_notice.logical_w = logical_w;
	s_notice.logical_h = logical_h;
	return ok;
}

void TieNotice_Frame(void) {
	/* The settings window would hide it, so it waits. */
	if (!s_notice.text[0] || TieSettings_Open())
		return;
	/* The two seconds start here, because what the hotkey did can take a while. */
	const uint64_t now = Aeron_NowUs();
	if (!s_notice.until_us)
		s_notice.until_us = now + NOTICE_US;
	AeronRectI content;
	int logical_w, logical_h;
	if (now >= s_notice.until_us) {
		TieNotice_Clear();
		return;
	}
	if (!Aeron_GetContentPixelRect(&content) || !Aeron_GetLogicalSize(&logical_w, &logical_h))
		return;
	if ((!s_notice.texture || content.width != s_notice.pixels_w || content.height != s_notice.pixels_h ||
		 logical_w != s_notice.logical_w || logical_h != s_notice.logical_h) &&
		!TieNotice_Draw(&content, logical_w, logical_h)) {
		Aeron_LogWarn("tie", "cannot draw the notice '%s'", s_notice.text);
		TieNotice_Clear();
		return;
	}
	Aeron_SubmitTextureLayer(&(AeronTextureLayerDesc) {
		.texture = s_notice.texture,
		.logical_rect = s_notice.rect,
		.blend_mode = AERON_LAYER_BLEND_PREMULTIPLIED,
		.color_space = AERON_COLOR_SPACE_LINEAR_DISPLAY,
	});
}
