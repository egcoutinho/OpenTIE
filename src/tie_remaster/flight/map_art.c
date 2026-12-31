#include "tie_remaster/flight/map_art.h"

#include "aeron/aeron.h"
#include "aeron/image.h"
#include "aeron/log.h"
#include "aeron/scene/font_atlas.h"
#include "aeron/scene/image_cache.h"
#include "aeron/vfs.h"
#include "tie_remaster/flight/remastered_mode.h"
#include "tie_remaster/flight/remastered_sky.h"
#include "tie_runtime/snapshot/snapshot_types.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The imported icons (remastered_import/map_icons.h). */
#define ICONS_LIST "map/icons.tsv"
#define ICONS_PICTURE "map/icons.rgba"
#define ICONS_LIST_MAX_BYTES ((size_t)256 * 1024)
#define ICONS_PICTURE_MAX_BYTES ((size_t)64 * 1024 * 1024)
#define ICON_SIDES 5
#define ICON_SPECIES 256
#define GENERIC_SPECIES 22 /* for what has no icon of its own, as the original does: the warheads */

/* The font of the options window. */
#define FONT_FILE "assets/fonts/menu"
#define FONT_MAX_BYTES ((size_t)8 * 1024 * 1024)
#define FONT_FIRST_CHAR 32
#define FONT_CHARS 95 /* the printable ASCII characters */
#define FONT_GAP 8	  /* rows left empty between the lines of letters */

#define DOT_PICTURE 16

typedef struct MapIcon {
	uint16_t x, y, w, h; /* in the picture; w is 0 when there is none */
} MapIcon;

struct TieMapArt {
	/* Which files the state below is about: the mode's generation when they were looked for. */
	bool checked;
	unsigned generation;
	bool available;
	AeronTexture* icons;
	int icons_w, icons_h;
	MapIcon icon[ICON_SIDES][ICON_SPECIES];
	AeronFontAtlas font;   /* for its letters' sizes */
	AeronTexture* letters; /* its picture, with smaller copies: the letters here are smaller than in the file */
	int letters_h;
	AeronTexture* line_edge;
	AeronTexture* dot;
};

/* ---- Files ----------------------------------------------------------------------------------------------------- */

static void ReleaseIcons(TieMapArt* art) {
	if (art->icons)
		Aeron_DestroyTexture(art->icons);
	art->icons = NULL;
	memset(art->icon, 0, sizeof art->icon);
}

static void ReleasePictures(TieMapArt* art) {
	ReleaseIcons(art);
	AeronFontAtlas_Release(&art->font);
	AeronTexture** const textures[] = { &art->letters, &art->line_edge, &art->dot };
	for (size_t i = 0; i < sizeof textures / sizeof textures[0]; ++i) {
		if (*textures[i])
			Aeron_DestroyTexture(*textures[i]);
		*textures[i] = NULL;
	}
}

/* Reads the list of icons: the size of the picture, then a line per icon. */
static bool ParseIcons(TieMapArt* art, const char* text) {
	if (sscanf(text, "%d %d", &art->icons_w, &art->icons_h) != 2 || art->icons_w <= 0 || art->icons_h <= 0 ||
		art->icons_w > UINT16_MAX || art->icons_h > UINT16_MAX)
		return false;
	for (const char* line = strchr(text, '\n'); line; line = strchr(line + 1, '\n')) {
		int side, species, x, y, w, h;
		if (sscanf(line + 1, "%d %d %d %d %d %d", &side, &species, &x, &y, &w, &h) != 6)
			continue;
		if (side < 0 || side >= ICON_SIDES || species < 0 || species >= ICON_SPECIES || x < 0 || y < 0 || w <= 0 ||
			h <= 0 || w > art->icons_w - x || h > art->icons_h - y)
			return false;
		art->icon[side][species] = (MapIcon) { (uint16_t)x, (uint16_t)y, (uint16_t)w, (uint16_t)h };
	}
	return art->icon[0][GENERIC_SPECIES].w != 0;
}

static bool LoadIcons(TieMapArt* art, AeronCommandBuffer* cmd) {
	if (art->icons)
		return true;
	AeronVfs* vfs = TieRemasteredSky_Vfs();
	uint8_t *list = NULL, *pixels = NULL;
	size_t list_size = 0, size = 0;
	char* text = NULL;
	if (vfs && AeronVfs_ReadAll(vfs, AERON_VFS_ROOT_ASSET, ICONS_LIST, ICONS_LIST_MAX_BYTES, &list, &list_size) &&
		AeronVfs_ReadAll(vfs, AERON_VFS_ROOT_ASSET, ICONS_PICTURE, ICONS_PICTURE_MAX_BYTES, &pixels, &size))
		text = (char*)malloc(list_size + 1);
	if (text) {
		memcpy(text, list, list_size);
		text[list_size] = '\0';
		if (ParseIcons(art, text) && size == (size_t)art->icons_w * (size_t)art->icons_h * 4)
			art->icons = Aeron_ImageUploadRgba8(cmd, pixels, art->icons_w, art->icons_h, (size_t)art->icons_w * 4,
												AERON_TEXTURE_FORMAT_RGBA8_SRGB, AERON_COLOR_SPACE_SRGB,
												AERON_IMAGE_ALPHA_PREMULTIPLIED, true, "map icons");
	}
	free(text);
	free(list);
	free(pixels);
	if (!art->icons)
		ReleaseIcons(art);
	return art->icons != NULL;
}

/* A picture without color, premultiplied. */
static AeronTexture* Upload(AeronCommandBuffer* cmd, const uint8_t* rgba, int width, int height, bool smaller_copies,
							const char* name) {
	return Aeron_ImageUploadRgba8(cmd, rgba, width, height, (size_t)width * 4, AERON_TEXTURE_FORMAT_RGBA8_UNORM,
								  AERON_COLOR_SPACE_LINEAR_SRGB, AERON_IMAGE_ALPHA_PREMULTIPLIED, smaller_copies, name);
}

/* The lines of letters touch each other in the font's picture, and in its smaller copies a letter would show the feet of
 * the one above it. This moves them apart. */
static int LetterTop(const AeronFontGlyph* glyph) {
	return glyph->atlas_y + glyph->atlas_y / glyph->atlas_h * FONT_GAP;
}

static uint8_t* SpaceLetters(const AeronFontAtlas* font, const uint8_t* rgba, int* height) {
	const size_t row = (size_t)font->atlas_w * 4;
	int bottom = 0;
	for (int i = 0; i < FONT_CHARS; ++i) {
		const AeronFontGlyph* glyph = &font->glyphs[i];
		if (!glyph->atlas_h || glyph->atlas_x + glyph->atlas_w > font->atlas_w ||
			glyph->atlas_y + glyph->atlas_h > font->atlas_h)
			return NULL;
		if (LetterTop(glyph) + glyph->atlas_h > bottom)
			bottom = LetterTop(glyph) + glyph->atlas_h;
	}
	uint8_t* spaced = (uint8_t*)calloc((size_t)bottom, row);
	for (int i = 0; spaced && i < FONT_CHARS; ++i) {
		const AeronFontGlyph* glyph = &font->glyphs[i];
		for (int y = 0; y < glyph->atlas_h; ++y)
			memcpy(spaced + (size_t)(LetterTop(glyph) + y) * row + (size_t)glyph->atlas_x * 4,
				   rgba + (size_t)(glyph->atlas_y + y) * row + (size_t)glyph->atlas_x * 4, (size_t)glyph->atlas_w * 4);
	}
	*height = bottom;
	return spaced;
}

static bool LoadFont(TieMapArt* art, AeronCommandBuffer* cmd) {
	if (art->letters)
		return true;
	AeronVfs* vfs = Aeron_GetVfs();
	if (!art->font.loaded &&
		!AeronFontAtlas_LoadVfs(&art->font, cmd, vfs, AERON_VFS_ROOT_RESOURCE, FONT_FILE, FONT_MAX_BYTES))
		return false;
	int width = 0, height = 0;
	uint8_t* rgba = Aeron_ImageReadPngRgba8(vfs, AERON_VFS_ROOT_RESOURCE, FONT_FILE ".png", &width, &height);
	if (rgba && width == art->font.atlas_w && height == art->font.atlas_h && art->font.first_char == FONT_FIRST_CHAR &&
		art->font.num_chars >= FONT_CHARS) {
		uint8_t* spaced = SpaceLetters(&art->font, rgba, &art->letters_h);
		if (spaced)
			art->letters = Upload(cmd, spaced, width, art->letters_h, true, "map letters");
		free(spaced);
	}
	free(rgba);
	return art->letters != NULL;
}

/* The soft edge of the lines and the dot, which is bright in its middle. */
static bool MakeShapes(TieMapArt* art, AeronCommandBuffer* cmd) {
	if (!art->line_edge) {
		const uint8_t edge[8] = { 0, 0, 0, 0, 255, 255, 255, 255 };
		art->line_edge = Upload(cmd, edge, 2, 1, false, "map line edge");
	}
	if (!art->dot) {
		uint8_t dot[DOT_PICTURE * DOT_PICTURE * 4];
		for (int i = 0; i < DOT_PICTURE * DOT_PICTURE; ++i) {
			const float x = ((float)(i % DOT_PICTURE) + 0.5f) * 2.0f / DOT_PICTURE - 1.0f;
			const float y = ((float)(i / DOT_PICTURE) + 0.5f) * 2.0f / DOT_PICTURE - 1.0f;
			const float light = expf(-4.5f * (x * x + y * y)) - expf(-4.5f);
			memset(&dot[i * 4], (int)lroundf(255.0f * fmaxf(light, 0.0f)), 4);
		}
		art->dot = Upload(cmd, dot, DOT_PICTURE, DOT_PICTURE, true, "map dot");
	}
	return art->line_edge && art->dot;
}

TieMapArt* TieMapArt_Create(void) { return (TieMapArt*)calloc(1, sizeof(TieMapArt)); }

void TieMapArt_Destroy(TieMapArt* art) {
	if (!art)
		return;
	ReleasePictures(art);
	free(art);
}

bool TieMapArt_Available(TieMapArt* art) {
	if (!art)
		return false;
	if (!art->checked || art->generation != TieRemasteredMode_Generation()) {
		art->checked = true;
		art->generation = TieRemasteredMode_Generation();
		ReleaseIcons(art);
		AeronVfs* vfs = TieRemasteredMode_Active() ? TieRemasteredSky_Vfs() : NULL;
		art->available = vfs && AeronVfs_Exists(vfs, AERON_VFS_ROOT_ASSET, ICONS_LIST) &&
						 AeronVfs_Exists(vfs, AERON_VFS_ROOT_ASSET, ICONS_PICTURE);
		if (vfs && !art->available)
			Aeron_LogInfo("tie.remastered", "no %s in the Remastered folder; the maps stay the original", ICONS_LIST);
	}
	return art->available;
}

bool TieMapArt_Load(TieMapArt* art, AeronCommandBuffer* cmd) {
	if (LoadIcons(art, cmd) && LoadFont(art, cmd) && MakeShapes(art, cmd))
		return true;
	Aeron_LogWarn("tie.remastered", "cannot load the pictures of the maps; they stay the original");
	ReleasePictures(art); /* the caller cancels `cmd`, and with it the pictures that did load */
	art->available = false;
	return false;
}

/* ---- Drawing --------------------------------------------------------------------------------------------------- */

static void DrawPart(AeronDrawList2D* list, AeronTexture* texture, const float uv[4], float x, float y, float width,
					 float height, const float color[4], bool one_color, const AeronRectI* scissor) {
	AeronDrawList2DSprite sprite = { 0 };
	sprite.texture = texture;
	sprite.src_u0 = uv[0];
	sprite.src_v0 = uv[1];
	sprite.src_u1 = uv[2];
	sprite.src_v1 = uv[3];
	sprite.dst_x = x;
	sprite.dst_y = y;
	sprite.dst_w = width;
	sprite.dst_h = height;
	memcpy(sprite.tint, color, sizeof sprite.tint);
	sprite.blend = AERON_BLIT2D_BLEND_PMA;
	sprite.filter = AERON_BLIT2D_FILTER_LINEAR;
	sprite.monochrome = one_color ? 1.0f : 0.0f;
	if (scissor)
		sprite.scissor = *scissor;
	AeronDrawList_AddSprite(list, &sprite);
}

void TieMapArt_DrawDot(const TieMapArt* art, AeronDrawList2D* list, float x, float y, float radius,
					   const float color[4]) {
	static const float kWhole[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
	DrawPart(list, art->dot, kWhole, x - radius, y - radius, radius * 2.0f, radius * 2.0f, color, false, NULL);
}

static const MapIcon* FindIcon(const TieMapArt* art, uint8_t side, uint8_t species) {
	const MapIcon* icons = art->icon[side < ICON_SIDES ? side : TIE_FLIGHT_MAP_OTHER];
	return icons[species].w ? &icons[species] : &icons[GENERIC_SPECIES];
}

bool TieMapArt_IconSize(const TieMapArt* art, uint8_t side, uint8_t species, float* width, float* height) {
	const MapIcon* icon = FindIcon(art, side, species);
	*width = (float)icon->w;
	*height = (float)icon->h;
	return icon->w != 0;
}

void TieMapArt_DrawIcon(const TieMapArt* art, AeronDrawList2D* list, uint8_t side, uint8_t species, float x, float y,
						float width, float height, const float color[4], const AeronRectI* scissor) {
	static const float kWhite[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	const MapIcon* icon = FindIcon(art, side, species);
	const float uv[4] = { (float)icon->x / (float)art->icons_w, (float)icon->y / (float)art->icons_h,
						  (float)(icon->x + icon->w) / (float)art->icons_w,
						  (float)(icon->y + icon->h) / (float)art->icons_h };
	DrawPart(list, art->icons, uv, x, y, width, height, color ? color : kWhite, color != NULL, scissor);
}

/* The draw list's own lines have hard edges. Each half of this one goes from its middle out to half a pixel past its
 * edge, and the texture fades it over that last pixel. */
void TieMapArt_DrawLine(const TieMapArt* art, AeronDrawList2D* list, const float from[2], const float to[2],
						float thickness, const float color[4], const AeronRectI* scissor) {
	const float dx = to[0] - from[0], dy = to[1] - from[1];
	const float length = sqrtf(dx * dx + dy * dy);
	if (length < 1e-3f)
		return;
	const float reach = thickness * 0.5f + 0.5f;
	const float nx = -dy / length * reach, ny = dx / length * reach;
	for (int half = -1; half <= 1; half += 2) {
		const float ox = nx * (float)half, oy = ny * (float)half;
		const float middle = 0.25f + 0.5f * reach; /* 0.25 is transparent and 0.75 opaque */
		AeronDrawList2DQuad4 quad = { 0 };
		quad.texture = art->line_edge;
		const float corners[4][4] = {
			{ from[0], from[1], middle, 0.5f },
			{ to[0], to[1], middle, 0.5f },
			{ from[0] + ox, from[1] + oy, 0.25f, 0.5f },
			{ to[0] + ox, to[1] + oy, 0.25f, 0.5f },
		};
		memcpy(quad.corners, corners, sizeof corners);
		memcpy(quad.tint, color, sizeof quad.tint);
		quad.blend = AERON_BLIT2D_BLEND_PMA;
		quad.filter = AERON_BLIT2D_FILTER_LINEAR;
		if (scissor)
			quad.scissor = *scissor;
		AeronDrawList_AddQuad4(list, &quad);
	}
}

float TieMapArt_DrawLetter(const TieMapArt* art, AeronDrawList2D* list, char letter, float x, float baseline,
						   float scale_x, float scale_y, const float color[4], const AeronRectI* scissor) {
	const AeronFontAtlas* font = &art->font;
	const uint8_t c = (uint8_t)letter;
	const bool known = c >= FONT_FIRST_CHAR && c < FONT_FIRST_CHAR + FONT_CHARS;
	const AeronFontGlyph* glyph = &font->glyphs[(known ? c : '?') - FONT_FIRST_CHAR];
	if (list && letter != ' ') {
		/* The cell is wider than its letter, which starts at its left edge. */
		const float cell = fminf((float)glyph->advance + 4.0f, (float)glyph->atlas_w);
		const float top = (float)LetterTop(glyph);
		const float uv[4] = { (float)glyph->atlas_x / (float)font->atlas_w, top / (float)art->letters_h,
							  ((float)glyph->atlas_x + cell) / (float)font->atlas_w,
							  (top + (float)glyph->atlas_h) / (float)art->letters_h };
		DrawPart(list, art->letters, uv, x, baseline - (float)font->baseline * scale_y, cell * scale_x,
				 (float)glyph->atlas_h * scale_y, color, false, scissor);
	}
	return (float)glyph->advance * scale_x;
}
