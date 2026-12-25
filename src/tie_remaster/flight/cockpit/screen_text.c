#include "tie_remaster/flight/cockpit/screen_text.h"

#include "tie_remaster/scene2d/srgb_math.h"
#include "tie_runtime/snapshot/snapshot.h"

#include <math.h>

#define FIRST_CHAR 32
#define BASELINE 0.928f /* from the top of a line to its baseline, in em: DejaVu Sans's ascent */

bool TieScreenFont_Load(TieScreenFont* font, int size, const AeronFontFace* face, AeronCommandBuffer* cmd,
						const char* debug_name) {
	uint32_t codepoints[TIE_SCREEN_TEXT_CHARS];
	for (int i = 0; i < TIE_SCREEN_TEXT_CHARS; ++i) {
		float advance = 0.0f;
		codepoints[i] = (uint32_t)(FIRST_CHAR + i);
		(void)AeronFontFace_Advance(face, codepoints[i], &advance);
		font->advance[i] = (uint8_t)floorf(advance * (float)size + 1e-3f);
	}
	font->size = size;
	AeronFontAtlas_Release(&font->atlas);
	const AeronFontFaceAtlasDesc desc = {
		.em_pixels = (float)size / TIE_SCREEN_TEXT_PANE_SCALE * TIE_SCREEN_TEXT_IMAGE_SCALE,
		.first_char = FIRST_CHAR,
		.char_count = TIE_SCREEN_TEXT_CHARS,
		.codepoints = codepoints,
		.debug_name = debug_name,
	};
	return AeronFontFace_BuildAtlas(face, cmd, &desc, &font->atlas) != 0;
}

void TieScreenFont_Release(TieScreenFont* font) { AeronFontAtlas_Release(&font->atlas); }

/* A control character counts as a space, and one that the font's range doesn't have shows as a question mark. */
static int CharIndex(char c) {
	const unsigned char u = (unsigned char)c;
	if (u < FIRST_CHAR)
		return 0;
	return u < FIRST_CHAR + TIE_SCREEN_TEXT_CHARS ? u - FIRST_CHAR : '?' - FIRST_CHAR;
}

int TieScreenText_Advance(const TieScreenFont* font, char c) { return font->advance[CharIndex(c)]; }

int TieScreenText_Width(const TieScreenFont* font, const char* text) {
	int width = 0;
	for (const char* c = text; *c; ++c) {
		if ((unsigned char)*c == 0xFEu) {
			if (!*++c)
				break;
			continue;
		}
		width += font->advance[CharIndex(*c)];
	}
	return width;
}

int TieScreenText_Draw(const TieScreenTextOutput* out, const TieScreenFont* font, int x, int y, const char* text,
					   uint8_t color) {
	const AeronFontAtlas* atlas = &font->atlas;
	const float zoom = out->zoom > 0.0f ? out->zoom : 1.0f;
	const float to_atlas = TIE_SCREEN_TEXT_IMAGE_SCALE / TIE_SCREEN_TEXT_PANE_SCALE * zoom;
	const float baseline = out->y + ((float)y + BASELINE * (float)font->size) * to_atlas;
	float r, g, b;
	TieScene2dSrgb_PalToLinearRgb(out->snap->palette[color], &r, &g, &b);
	for (const char* c = text; *c; ++c) {
		if ((unsigned char)*c == 0xFEu) {
			if (!*++c)
				break;
			TieScene2dSrgb_PalToLinearRgb(out->snap->palette[(unsigned char)*c], &r, &g, &b);
			continue;
		}
		const int index = CharIndex(*c);
		const AeronFontGlyph* glyph = &atlas->glyphs[index];
		const int advance = font->advance[index];
		if (glyph->atlas_w > 0 && glyph->atlas_h > 0) {
			/* The glyph sits in the middle of its whole advance. */
			const float pen =
				out->x + (float)x * to_atlas + ((float)advance * to_atlas - (float)glyph->advance * zoom) * 0.5f;
			AeronDrawList2DSprite sprite = { 0 };
			sprite.texture = atlas->texture;
			sprite.src_u0 = (float)glyph->atlas_x / (float)atlas->atlas_w;
			sprite.src_v0 = (float)glyph->atlas_y / (float)atlas->atlas_h;
			sprite.src_u1 = (float)(glyph->atlas_x + glyph->atlas_w) / (float)atlas->atlas_w;
			sprite.src_v1 = (float)(glyph->atlas_y + glyph->atlas_h) / (float)atlas->atlas_h;
			sprite.dst_x = pen + (float)glyph->offset_x * zoom;
			sprite.dst_y = baseline + (float)glyph->offset_y * zoom;
			sprite.dst_w = (float)glyph->atlas_w * zoom;
			sprite.dst_h = (float)glyph->atlas_h * zoom;
			sprite.tint[0] = r;
			sprite.tint[1] = g;
			sprite.tint[2] = b;
			sprite.tint[3] = 1.0f;
			sprite.blend = AERON_BLIT2D_BLEND_PMA;
			sprite.filter = AERON_BLIT2D_FILTER_LINEAR;
			sprite.scissor = out->area;
			AeronDrawList_AddSprite(out->list, &sprite);
		}
		x += advance;
	}
	return x;
}
