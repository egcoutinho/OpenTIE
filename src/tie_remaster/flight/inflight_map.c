#include "tie_remaster/flight/inflight_map.h"

#include "aeron/aeron.h"
#include "aeron/image.h"
#include "aeron/log.h"
#include "aeron/scene/draw_list2d.h"
#include "aeron/scene/font_atlas.h"
#include "aeron/scene/image_cache.h"
#include "aeron/vfs.h"
#include "tie_remaster/flight/cockpit/text.h"
#include "tie_remaster/flight/remastered_mode.h"
#include "tie_remaster/flight/remastered_sky.h"
#include "tie_remaster/scene2d/srgb_math.h"
#include "tie_runtime/snapshot/snapshot.h"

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
#define FONT_CAP_HEIGHT 55.0f /* a capital letter in the picture, in pixels */
#define FONT_FIRST_CHAR 32
#define FONT_CHARS 95 /* the printable ASCII characters */

/* The original map is 640x480 with a focal length of 512 pixels. All sizes here are in its pixels. */
#define MAP_WIDTH 640.0f
#define MAP_HEIGHT 480.0f
#define FOCAL_LENGTH 512.0f
#define NEAR_Z 200.0f /* in world units */

/* The grid around the center of the map, in world units. */
#define GRID_LINES 33
#define GRID_STEP 65536.0f
#define GRID_LENGTH (GRID_STEP * (GRID_LINES - 1))
static const uint8_t kGridColor[3] = { 14, 58, 145 };

#define GRID_THICKNESS 1.3f
#define LINE_THICKNESS 0.9f
#define ICON_SCALE 1.55f	  /* the HD icons to the original ones, in height */
#define ICON_WIDEST 1.25f	  /* and how much wider than that they may be */
#define FRAME_MARGIN 2.0f	  /* around a marked icon */
#define FRAME_FILL 0.3f		  /* the brightness inside the frame */
#define TEXT_CAPITALS 8.6f	  /* the height of the capitals */
#define TEXT_WIDTH 0.68f	  /* how much narrower the letters are than in the font */
#define TEXT_SPACING 1.6f	  /* between letters */
#define TEXT_SHADOW 0.67f
#define NAME_ABOVE_ICON 1.4f  /* from the baseline to the icon */
#define DISTANCE_BELOW_ICON 1.8f
#define PANEL_HEIGHT 11.0f
#define PANEL_WIDTH 160.0f
#define PANEL_MARGIN 2.0f
#define PANEL_COLOR 0x40 /* before the remap */
#define PANEL_BASELINE 9.4f

#define STAR_COUNT 7500 /* on the whole sky */
#define STAR_RADIUS 0.9f
#define STAR_PICTURE 16

typedef struct MapIcon {
	uint16_t x, y, w, h; /* in the picture; w is 0 when there is none */
} MapIcon;

struct TieInflightMap {
	AeronDrawList2D* list;
	/* Which files the state below is about: the mode's generation when they were looked for. */
	bool checked;
	unsigned generation;
	bool available;
	AeronTexture* icons;
	int icons_w, icons_h;
	MapIcon icon[ICON_SIDES][ICON_SPECIES];
	AeronFontAtlas font; /* for its letters' sizes */
	AeronTexture* letters; /* its picture, with smaller copies: the letters here are smaller than in the file */
	AeronTexture* line_edge;
	AeronTexture* star;
	float stars[STAR_COUNT][4]; /* direction and brightness */
};

/* What a frame draws with. */
typedef struct MapView {
	const TieInflightMap* map;
	AeronDrawList2D* list;
	const TieSnapshot* snap;
	const TieFlightMapState* state;
	float width, height; /* the target's */
	float scale;		 /* the target's pixels in one of the original's */
} MapView;

/* ---- Files ----------------------------------------------------------------------------------------------------- */

static void ReleaseIcons(TieInflightMap* map) {
	if (map->icons)
		Aeron_DestroyTexture(map->icons);
	map->icons = NULL;
	memset(map->icon, 0, sizeof map->icon);
}

static void ReleasePictures(TieInflightMap* map) {
	ReleaseIcons(map);
	AeronFontAtlas_Release(&map->font);
	AeronTexture** const textures[] = { &map->letters, &map->line_edge, &map->star };
	for (size_t i = 0; i < sizeof textures / sizeof textures[0]; ++i) {
		if (*textures[i])
			Aeron_DestroyTexture(*textures[i]);
		*textures[i] = NULL;
	}
}

/* Reads the list of icons: the size of the picture, then a line per icon. */
static bool ParseIcons(TieInflightMap* map, const char* text) {
	if (sscanf(text, "%d %d", &map->icons_w, &map->icons_h) != 2 || map->icons_w <= 0 || map->icons_h <= 0 ||
		map->icons_w > UINT16_MAX || map->icons_h > UINT16_MAX)
		return false;
	for (const char* line = strchr(text, '\n'); line; line = strchr(line + 1, '\n')) {
		int side, species, x, y, w, h;
		if (sscanf(line + 1, "%d %d %d %d %d %d", &side, &species, &x, &y, &w, &h) != 6)
			continue;
		if (side < 0 || side >= ICON_SIDES || species < 0 || species >= ICON_SPECIES || x < 0 || y < 0 || w <= 0 ||
			h <= 0 || w > map->icons_w - x || h > map->icons_h - y)
			return false;
		map->icon[side][species] = (MapIcon) { (uint16_t)x, (uint16_t)y, (uint16_t)w, (uint16_t)h };
	}
	return map->icon[0][GENERIC_SPECIES].w != 0;
}

static bool LoadIcons(TieInflightMap* map, AeronCommandBuffer* cmd) {
	if (map->icons)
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
		if (ParseIcons(map, text) && size == (size_t)map->icons_w * (size_t)map->icons_h * 4)
			map->icons = Aeron_ImageUploadRgba8(cmd, pixels, map->icons_w, map->icons_h, (size_t)map->icons_w * 4,
												AERON_TEXTURE_FORMAT_RGBA8_SRGB, AERON_COLOR_SPACE_SRGB,
												AERON_IMAGE_ALPHA_PREMULTIPLIED, true, "in-flight map icons");
	}
	free(text);
	free(list);
	free(pixels);
	if (!map->icons)
		ReleaseIcons(map);
	return map->icons != NULL;
}

static bool LoadFont(TieInflightMap* map, AeronCommandBuffer* cmd) {
	if (map->letters)
		return true;
	AeronVfs* vfs = Aeron_GetVfs();
	if (!map->font.loaded &&
		!AeronFontAtlas_LoadVfs(&map->font, cmd, vfs, AERON_VFS_ROOT_RESOURCE, FONT_FILE, FONT_MAX_BYTES))
		return false;
	int width = 0, height = 0;
	uint8_t* rgba = Aeron_ImageReadPngRgba8(vfs, AERON_VFS_ROOT_RESOURCE, FONT_FILE ".png", &width, &height);
	if (rgba && width == map->font.atlas_w && height == map->font.atlas_h && map->font.first_char == FONT_FIRST_CHAR &&
		map->font.num_chars >= FONT_CHARS)
		map->letters = Aeron_ImageUploadRgba8(cmd, rgba, width, height, (size_t)width * 4,
											  AERON_TEXTURE_FORMAT_RGBA8_UNORM, AERON_COLOR_SPACE_LINEAR_SRGB,
											  AERON_IMAGE_ALPHA_PREMULTIPLIED, true, "in-flight map letters");
	free(rgba);
	return map->letters != NULL;
}

/* The soft edge of the lines and the picture of a star. */
static bool MakeShapes(TieInflightMap* map, AeronCommandBuffer* cmd) {
	if (!map->line_edge) {
		const uint8_t edge[8] = { 0, 0, 0, 0, 255, 255, 255, 255 };
		map->line_edge = Aeron_ImageUploadRgba8(cmd, edge, 2, 1, 8, AERON_TEXTURE_FORMAT_RGBA8_UNORM,
												AERON_COLOR_SPACE_LINEAR_SRGB, AERON_IMAGE_ALPHA_PREMULTIPLIED,
												false, "in-flight map line edge");
	}
	if (!map->star) {
		uint8_t dot[STAR_PICTURE * STAR_PICTURE * 4];
		for (int i = 0; i < STAR_PICTURE * STAR_PICTURE; ++i) {
			const float x = ((float)(i % STAR_PICTURE) + 0.5f) * 2.0f / STAR_PICTURE - 1.0f;
			const float y = ((float)(i / STAR_PICTURE) + 0.5f) * 2.0f / STAR_PICTURE - 1.0f;
			const float light = expf(-4.5f * (x * x + y * y)) - expf(-4.5f);
			memset(&dot[i * 4], (int)lroundf(255.0f * fmaxf(light, 0.0f)), 4);
		}
		map->star = Aeron_ImageUploadRgba8(cmd, dot, STAR_PICTURE, STAR_PICTURE, STAR_PICTURE * 4,
										   AERON_TEXTURE_FORMAT_RGBA8_UNORM, AERON_COLOR_SPACE_LINEAR_SRGB,
										   AERON_IMAGE_ALPHA_PREMULTIPLIED, true, "in-flight map star");
	}
	return map->line_edge && map->star;
}

/* The same stars every time, evenly over the sky, most of them faint. The game's random numbers must not be used. */
static void MakeStars(TieInflightMap* map) {
	uint32_t seed = 0x9E3779B9u;
	for (int i = 0; i < STAR_COUNT; ++i) {
		float random[3];
		for (int j = 0; j < 3; ++j) {
			seed ^= seed << 13;
			seed ^= seed >> 17;
			seed ^= seed << 5;
			random[j] = (float)(seed >> 8) / 16777216.0f;
		}
		const float z = random[0] * 2.0f - 1.0f, angle = random[1] * 6.2831853f;
		const float radius = sqrtf(fmaxf(1.0f - z * z, 0.0f));
		map->stars[i][0] = radius * cosf(angle);
		map->stars[i][1] = radius * sinf(angle);
		map->stars[i][2] = z;
		map->stars[i][3] =
			TieScene2dSrgb_ToLinear((30.0f + 170.0f * random[2] * random[2] * random[2]) / 255.0f);
	}
}

/* ---- Drawing --------------------------------------------------------------------------------------------------- */

/* The palette color `index`, with its sRGB values times `gain` plus `add`. */
static void PaletteColor(const TieSnapshot* snap, uint8_t index, float gain, float add, float out[4]) {
	const uint32_t argb = snap->palette[index];
	for (int i = 0; i < 3; ++i)
		out[i] = TieScene2dSrgb_ToLinear(fminf((float)(argb >> (16 - 8 * i) & 0xFFu) / 255.0f * gain + add, 1.0f));
	out[3] = 1.0f;
}

/* A world position as the camera sees it: right, down and forward. */
static void ToEye(const TieFlightMapState* state, float x, float y, float z, float eye[3]) {
	const float d[3] = { x - (float)state->camera[0], y - (float)state->camera[1], z - (float)state->camera[2] };
	for (int i = 0; i < 3; ++i)
		eye[i] = state->axes[i * 3] * d[0] + state->axes[i * 3 + 1] * d[1] + state->axes[i * 3 + 2] * d[2];
}

/* In doubles: the end of a line that is next to the camera falls millions of pixels away. */
static void ToScreen(const MapView* view, const float eye[3], double out[2]) {
	const double focal = (double)(FOCAL_LENGTH * view->scale) / (double)eye[2];
	out[0] = (double)view->width * 0.5 + (double)eye[0] * focal;
	out[1] = (double)view->height * 0.5 + (double)eye[1] * focal;
}

/* Cuts the line at the edges of the screen, `margin` outside: the GPU isn't precise with ends that are far away.
 * Returns false when nothing of it shows. */
static bool ClipToScreen(const MapView* view, double margin, double a[2], double b[2]) {
	const double d[2] = { b[0] - a[0], b[1] - a[1] };
	const double limit[2] = { (double)view->width, (double)view->height };
	double from = 0.0, to = 1.0;
	for (int axis = 0; axis < 2; ++axis) {
		const double low = -margin - a[axis], high = limit[axis] + margin - a[axis];
		if (d[axis] == 0.0) {
			if (low > 0.0 || high < 0.0)
				return false;
			continue;
		}
		const double t0 = low / d[axis], t1 = high / d[axis];
		from = fmax(from, fmin(t0, t1));
		to = fmin(to, fmax(t0, t1));
	}
	if (!(from < to))
		return false;
	for (int axis = 0; axis < 2; ++axis) {
		b[axis] = a[axis] + d[axis] * to;
		a[axis] += d[axis] * from;
	}
	return true;
}

/* A line with smooth edges, which the draw list's own lines don't have. Each half goes from its middle out to half a
 * pixel past its edge, and the texture fades it over that last pixel. */
static void DrawScreenLine(const MapView* view, double from[2], double to[2], float thickness, const float color[4]) {
	if (!ClipToScreen(view, (double)thickness + 2.0, from, to))
		return;
	const float a[2] = { (float)from[0], (float)from[1] }, b[2] = { (float)to[0], (float)to[1] };
	const float dx = b[0] - a[0], dy = b[1] - a[1];
	const float length = sqrtf(dx * dx + dy * dy);
	if (length < 1e-3f)
		return;
	const float reach = thickness * 0.5f + 0.5f;
	const float nx = -dy / length * reach, ny = dx / length * reach;
	for (int half = -1; half <= 1; half += 2) {
		const float ox = nx * (float)half, oy = ny * (float)half;
		const float middle = 0.25f + 0.5f * reach; /* 0.25 is transparent and 0.75 opaque */
		AeronDrawList2DQuad4 quad = { 0 };
		quad.texture = view->map->line_edge;
		const float corners[4][4] = {
			{ a[0], a[1], middle, 0.5f },
			{ b[0], b[1], middle, 0.5f },
			{ a[0] + ox, a[1] + oy, 0.25f, 0.5f },
			{ b[0] + ox, b[1] + oy, 0.25f, 0.5f },
		};
		memcpy(quad.corners, corners, sizeof corners);
		memcpy(quad.tint, color, sizeof quad.tint);
		quad.blend = AERON_BLIT2D_BLEND_PMA;
		quad.filter = AERON_BLIT2D_FILTER_LINEAR;
		AeronDrawList_AddQuad4(view->list, &quad);
	}
}

/* A line between two world positions. `thickness` is in the original's pixels. */
static void DrawWorldLine(const MapView* view, const float from[3], const float to[3], float thickness,
						  const float color[4]) {
	float a[3], b[3];
	ToEye(view->state, from[0], from[1], from[2], a);
	ToEye(view->state, to[0], to[1], to[2], b);
	if (a[2] < NEAR_Z && b[2] < NEAR_Z)
		return;
	float* behind = a[2] < NEAR_Z ? a : b[2] < NEAR_Z ? b : NULL;
	if (behind) {
		const float* front = behind == a ? b : a;
		const float t = (front[2] - NEAR_Z) / (front[2] - behind[2]);
		for (int i = 0; i < 3; ++i)
			behind[i] = front[i] + (behind[i] - front[i]) * t;
	}
	double p[2], q[2];
	ToScreen(view, a, p);
	ToScreen(view, b, q);
	DrawScreenLine(view, p, q, fmaxf(thickness * view->scale, 1.0f), color);
}

static void DrawPicture(const MapView* view, AeronTexture* texture, const float uv[4], float x, float y, float w,
						float h, const float color[4]) {
	AeronDrawList2DSprite sprite = { 0 };
	sprite.texture = texture;
	sprite.src_u0 = uv[0];
	sprite.src_v0 = uv[1];
	sprite.src_u1 = uv[2];
	sprite.src_v1 = uv[3];
	sprite.dst_x = x;
	sprite.dst_y = y;
	sprite.dst_w = w;
	sprite.dst_h = h;
	memcpy(sprite.tint, color, sizeof sprite.tint);
	sprite.blend = AERON_BLIT2D_BLEND_PMA;
	sprite.filter = AERON_BLIT2D_FILTER_LINEAR;
	AeronDrawList_AddSprite(view->list, &sprite);
}

static void DrawStars(const MapView* view) {
	static const float kWhole[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
	const float radius = STAR_RADIUS * view->scale;
	const float* axes = view->state->axes;
	for (int i = 0; i < STAR_COUNT; ++i) {
		const float* star = view->map->stars[i];
		float eye[3];
		double screen[2];
		for (int a = 0; a < 3; ++a)
			eye[a] = axes[a * 3] * star[0] + axes[a * 3 + 1] * star[1] + axes[a * 3 + 2] * star[2];
		if (eye[2] < 0.05f)
			continue;
		ToScreen(view, eye, screen);
		const float at[2] = { (float)screen[0], (float)screen[1] };
		if (at[0] < -radius || at[1] < -radius || at[0] > view->width + radius || at[1] > view->height + radius)
			continue;
		const float color[4] = { star[3], star[3], star[3], star[3] };
		DrawPicture(view, view->map->star, kWhole, at[0] - radius, at[1] - radius, radius * 2.0f, radius * 2.0f,
					color);
	}
}

/* The game writes its small texts in capitals. A character that the font doesn't have shows as a question mark. */
static int CharIndex(char c) {
	const uint8_t u = (uint8_t)(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
	return u >= FONT_FIRST_CHAR && u < FONT_FIRST_CHAR + FONT_CHARS ? u - FONT_FIRST_CHAR : '?' - FONT_FIRST_CHAR;
}

/* Draws `text` from `x` on `baseline`, or only measures it when `draw` is false. Returns its width. 0xFE and the byte
 * after it are a color, not characters; `shadow` draws everything black. */
static float TextRun(const MapView* view, float x, float baseline, const char* text, bool draw, bool shadow) {
	const AeronFontAtlas* font = &view->map->font;
	const float scale = TEXT_CAPITALS * view->scale / FONT_CAP_HEIGHT;
	const float spacing = TEXT_SPACING * view->scale;
	const float start = x;
	float color[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	for (const char* c = text; *c; ++c) {
		if ((uint8_t)*c == 0xFEu) {
			if (!*++c)
				break;
			if (!shadow)
				PaletteColor(view->snap, (uint8_t)*c, 1.2f, 0.07f, color); /* thin letters look darker */
			continue;
		}
		const AeronFontGlyph* glyph = &font->glyphs[CharIndex(*c)];
		/* The cell is wider than its letter, which starts at its left edge. */
		const float cell = fminf((float)glyph->advance + 4.0f, (float)glyph->atlas_w);
		if (draw && *c != ' ') {
			const float uv[4] = { (float)glyph->atlas_x / (float)font->atlas_w,
								  (float)glyph->atlas_y / (float)font->atlas_h,
								  ((float)glyph->atlas_x + cell) / (float)font->atlas_w,
								  (float)(glyph->atlas_y + glyph->atlas_h) / (float)font->atlas_h };
			DrawPicture(view, view->map->letters, uv, x, baseline - (float)font->baseline * scale,
						cell * scale * TEXT_WIDTH, (float)glyph->atlas_h * scale, color);
		}
		x += (float)glyph->advance * scale * TEXT_WIDTH + spacing;
	}
	return x > start ? x - start - spacing : 0.0f;
}

/* Draws `text` over its shadow. `align` is the part of its width to the left of `x`: 0, 0.5 or 1. */
static void DrawText(const MapView* view, float x, float baseline, float align, const char* text) {
	x = floorf(x - TextRun(view, 0.0f, 0.0f, text, false, false) * align + 0.5f);
	baseline = floorf(baseline + 0.5f);
	const float offset = fmaxf(floorf(TEXT_SHADOW * view->scale + 0.5f), 1.0f);
	TextRun(view, x + offset, baseline + offset, text, true, true);
	TextRun(view, x, baseline, text, true, false);
}

static const MapIcon* FindIcon(const TieInflightMap* map, uint8_t side, uint8_t species) {
	const MapIcon* icons = map->icon[side < ICON_SIDES ? side : TIE_FLIGHT_MAP_OTHER];
	return icons[species].w ? &icons[species] : &icons[GENERIC_SPECIES];
}

static void DrawItem(const MapView* view, const TieFlightMapItem* item) {
	const TieFlightMapState* state = view->state;
	const float position[3] = { (float)item->position[0], (float)item->position[1], (float)item->position[2] };
	const float ground[3] = { position[0], position[1], (float)TIE_FLIGHT_MAP_GRID_Z };
	float color[4];
	if (item->has_destination) {
		const float destination[3] = { (float)item->destination[0], (float)item->destination[1],
									   (float)item->destination[2] };
		PaletteColor(view->snap, state->destination_color, 1.0f, 0.0f, color);
		DrawWorldLine(view, position, destination, LINE_THICKNESS, color);
	}
	PaletteColor(view->snap, item->line_color, 1.0f, 0.0f, color);
	DrawWorldLine(view, ground, position, LINE_THICKNESS, color);
	if (item->moves) {
		const float course[3] = { (float)item->course[0], (float)item->course[1], ground[2] };
		DrawWorldLine(view, ground, course, LINE_THICKNESS, color);
	}

	float eye[3];
	double screen[2];
	ToEye(state, position[0], position[1], position[2], eye);
	if (eye[2] < NEAR_Z)
		return;
	ToScreen(view, eye, screen);
	const float at[2] = { (float)screen[0], (float)screen[1] };
	const MapIcon* icon = FindIcon(view->map, item->side, item->species);
	if (!icon->w || !item->icon_w || !item->icon_h)
		return;
	/* As high as the original icon, enlarged, unless that makes it much wider than the original. */
	const float size = ICON_SCALE * view->scale;
	const float zoom = fminf((float)item->icon_h * size / (float)icon->h,
							 (float)item->icon_w * size * ICON_WIDEST / (float)icon->w);
	const float w = (float)icon->w * zoom, h = (float)icon->h * zoom;
	const float x = at[0] - w * 0.5f, y = at[1] - h * 0.5f;
	if (item->marked) {
		const float margin = FRAME_MARGIN * view->scale;
		float fill[4];
		PaletteColor(view->snap, item->line_color, FRAME_FILL, 0.0f, fill);
		const float left = floorf(x - margin), top = floorf(y - margin);
		const float box_w = ceilf(x + w + margin) - left, box_h = ceilf(y + h + margin) - top;
		AeronDrawList_AddFill(view->list, left, top, box_w, box_h, fill, AERON_BLIT2D_BLEND_PMA, NULL);
		AeronDrawList_AddFrame(view->list, left, top, box_w, box_h, fmaxf(floorf(view->scale * 0.5f), 1.0f), color,
							   AERON_BLIT2D_BLEND_PMA, NULL);
	}
	static const float kWhite[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	const float uv[4] = { (float)icon->x / (float)view->map->icons_w, (float)icon->y / (float)view->map->icons_h,
						  (float)(icon->x + icon->w) / (float)view->map->icons_w,
						  (float)(icon->y + icon->h) / (float)view->map->icons_h };
	DrawPicture(view, view->map->icons, uv, x, y, w, h, kWhite);
	if (!item->labeled)
		return;

	const float half = (float)item->icon_h * size * 0.5f;
	if (item->name[0])
		DrawText(view, at[0], at[1] - half - NAME_ABOVE_ICON * view->scale, 0.5f, item->name);
	char distance[16];
	snprintf(distance, sizeof distance, "\xFE%c%u.%02u", (char)item->text_color, item->distance / 100u,
			 item->distance % 100u);
	DrawText(view, at[0], at[1] + half + (DISTANCE_BELOW_ICON + TEXT_CAPITALS) * view->scale, 0.5f, distance);
}

/* The items on one side of the grid. */
static void DrawItems(const MapView* view, bool above) {
	for (int i = 0; i < view->state->item_count && i < TIE_FLIGHT_MAP_ITEMS; ++i) {
		const TieFlightMapItem* item = &view->state->items[i];
		if ((item->position[2] >= TIE_FLIGHT_MAP_GRID_Z) == above)
			DrawItem(view, item);
	}
}

static void DrawGrid(const MapView* view) {
	const float color[4] = { TieScene2dSrgb_ByteToLinear(kGridColor[0]), TieScene2dSrgb_ByteToLinear(kGridColor[1]),
							 TieScene2dSrgb_ByteToLinear(kGridColor[2]), 1.0f };
	const float left = (float)view->state->focus[0] - GRID_LENGTH * 0.5f;
	const float top = (float)view->state->focus[1] - GRID_LENGTH * 0.5f;
	for (int i = 0; i < GRID_LINES; ++i) {
		const float x = left + GRID_STEP * (float)i, y = top + GRID_STEP * (float)i;
		const float z = (float)TIE_FLIGHT_MAP_GRID_Z;
		DrawWorldLine(view, (const float[3]) { left, y, z }, (const float[3]) { left + GRID_LENGTH, y, z },
					  GRID_THICKNESS, color);
		DrawWorldLine(view, (const float[3]) { x, top, z }, (const float[3]) { x, top + GRID_LENGTH, z },
					  GRID_THICKNESS, color);
	}
}

/* A dark strip at an edge of the screen, for the texts on it. */
static void DrawPanel(const MapView* view, float x, float y, float width) {
	float color[4];
	PaletteColor(view->snap, TieCockpitText_RemapColor(PANEL_COLOR), 1.0f, 0.0f, color);
	AeronDrawList_AddFill(view->list, x, y, width, PANEL_HEIGHT * view->scale, color, AERON_BLIT2D_BLEND_PMA, NULL);
}

static void DrawEdgeTexts(const MapView* view) {
	const TieFlightMapState* state = view->state;
	const float margin = PANEL_MARGIN * view->scale, baseline = PANEL_BASELINE * view->scale;
	const float panel = PANEL_WIDTH * view->scale;
	const float bottom = view->height - PANEL_HEIGHT * view->scale;
	for (int i = 0; i < 3; ++i) {
		const float x = (view->width - panel) * 0.5f * (float)i;
		DrawPanel(view, x, bottom, panel);
		DrawText(view, x + margin, bottom + baseline, 0.0f, state->side_name[i]);
		DrawText(view, x + panel - margin, bottom + baseline, 1.0f, state->side_state[i]);
	}
	for (int i = 0; i < 2; ++i) {
		const float width = TextRun(view, 0.0f, 0.0f, state->help[i], false, false) + margin * 2.0f;
		const float x = i ? view->width - width : 0.0f;
		DrawPanel(view, x, 0.0f, width);
		DrawText(view, x + margin, baseline, 0.0f, state->help[i]);
	}
}

/* ---- Interface ------------------------------------------------------------------------------------------------- */

TieInflightMap* TieInflightMap_Create(void) {
	TieInflightMap* map = (TieInflightMap*)calloc(1, sizeof *map);
	if (!map)
		return NULL;
	map->list = AeronDrawList_Create(0);
	if (!map->list) {
		free(map);
		return NULL;
	}
	MakeStars(map);
	return map;
}

void TieInflightMap_Destroy(TieInflightMap* map) {
	if (!map)
		return;
	ReleasePictures(map);
	AeronDrawList_Destroy(map->list);
	free(map);
}

bool TieInflightMap_Available(TieInflightMap* map) {
	if (!map)
		return false;
	if (!map->checked || map->generation != TieRemasteredMode_Generation()) {
		map->checked = true;
		map->generation = TieRemasteredMode_Generation();
		ReleaseIcons(map);
		AeronVfs* vfs = TieRemasteredMode_Active() ? TieRemasteredSky_Vfs() : NULL;
		map->available = vfs && AeronVfs_Exists(vfs, AERON_VFS_ROOT_ASSET, ICONS_LIST) &&
						 AeronVfs_Exists(vfs, AERON_VFS_ROOT_ASSET, ICONS_PICTURE);
		if (vfs && !map->available)
			Aeron_LogInfo("tie.remastered", "no %s in the Remastered folder; the in-flight map stays the original",
						  ICONS_LIST);
	}
	return map->available;
}

bool TieInflightMap_Render(TieInflightMap* map, AeronCommandBuffer* cmd, AeronRenderTarget* target, int width,
						   int height, const TieSnapshot* snap) {
	if (!TieInflightMap_Available(map))
		return false;
	if (!LoadIcons(map, cmd) || !LoadFont(map, cmd) || !MakeShapes(map, cmd)) {
		Aeron_LogWarn("tie.remastered", "cannot load the in-flight map's pictures; the map stays the original");
		ReleasePictures(map); /* the caller cancels `cmd`, and with it the pictures that did load */
		map->available = false;
		return false;
	}
	const MapView view = {
		.map = map,
		.list = map->list,
		.snap = snap,
		.state = &snap->flight_map,
		.width = (float)width,
		.height = (float)height,
		.scale = fminf((float)width / MAP_WIDTH, (float)height / MAP_HEIGHT),
	};
	static const float kBlack[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	AeronDrawList_Begin(map->list, target, width, height, AERON_DRAWLIST2D_CLEAR, kBlack);
	DrawStars(&view);
	/* The grid hides what is on its other side, as in the original. */
	const bool above = view.state->camera[2] >= TIE_FLIGHT_MAP_GRID_Z;
	DrawItems(&view, !above);
	DrawGrid(&view);
	DrawItems(&view, above);
	DrawEdgeTexts(&view);
	AeronDrawList_Render(map->list, cmd);
	return true;
}
