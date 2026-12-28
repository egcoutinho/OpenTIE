/*
 * Aeron text renderer.
 *
 * Storage: one sampled AeronTexture for the atlas, plus an in-memory
 * copy of the .fnt header + per-glyph records keyed by `first_char`.
 *
 * Draw: per active text record, walk the string, emit retained sprites
 * per glyph (and right + below shadow blits when the record has
 * shadow on) using Aeron's PMA sprite pipeline. No CPU-side glyph layout cache — typical UI
 * frame stays well under the GPU draw-call budget.
 */

#include "tie_remaster/scene2d/text.h"

#include "tie_remaster/scene2d/manifest_internal.h" /* TieScene2dViewportTransform + TieScene2dViewport_ComputeXform */
#include "tie_remaster/scene2d/srgb_math.h"
#include "tie_remaster/scene2d/text_layout.h"

#include "aeron/aeron.h"
#include "aeron/scene/font_atlas.h"
#include "aeron/scene/font_face.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* One font's data — texture + per-glyph metrics. Loading (TFNT v2 +
 * PNG → sampled texture + metrics) moved to aeron_scene (C3b). */
typedef AeronFontGlyph TieScene2dTextGlyphMetric;
typedef AeronFontAtlas TieScene2dTextFontAtlas;

/* The compose layer reads Aeron's glyph array as TieScene2dGlyphMetric. */
_Static_assert(sizeof(TieScene2dGlyphMetric) == sizeof(AeronFontGlyph), "glyph metric must mirror AeronFontGlyph");
_Static_assert(offsetof(TieScene2dGlyphMetric, advance) == offsetof(AeronFontGlyph, advance),
			   "glyph metric must mirror AeronFontGlyph");
_Static_assert(offsetof(TieScene2dGlyphMetric, offset_y) == offsetof(AeronFontGlyph, offset_y),
			   "glyph metric must mirror AeronFontGlyph");

#define MAX_FONTS 7 /* Landru 0..3, title 4, cockpit 5..6. */

/* Title-crawl per-line flat-render slot. Each visible crawl line gets
 * one slot in the offscreen text RT (`title_rt`). Glyphs render at
 * atlas-native size into the slot during the prep pass; the draw pass
 * blits each slot as a trapezoidal quad with projective UV, sampling
 * the slot's sub-rect through the trap shader. */
/* Title-crawl per-line slot in the offscreen text RT.
 * Captured once at scene start by prep_title_crawl; consumed every
 * frame by draw_title_crawl. The slot's `initial_y` is the line's
 * classic-coord starting position from the snapshot (constant for
 * the entire scene); current y at any time = initial_y - elapsed
 * engine frames since `crawl_start_us`. */
typedef struct TieScene2dTextTitleCrawlSlot {
	float initial_y;   /* line's start y in classic px (constant) */
	int pen_atlas_w;   /* used horizontal extent in atlas px */
	int strip_atlas_h; /* slot height in atlas px (== font cell_h) */
	int slot_y_atlas;  /* top of slot in offscreen RT (atlas px) */
	uint8_t font_id;
	uint8_t _pad[3];
} TieScene2dTextTitleCrawlSlot;

/* Sized for the worst-case crawl line: ~320 classic-px wide × 9 atlas
 * scale = 2880 atlas px + a cell-width tail margin (last glyph's cell
 * extends past its advance). 4096 covers all retail title paragraphs.
 * Vertical: 18 lines × ~150 atlas px (font8 cell_h) = 2700. */
#define TITLE_RT_W 4096
#define TITLE_RT_H 4096
#define TITLE_MAX_SLOTS TIE_MAX_TITLE_CRAWL_LINES
/* SCENE_TITLE always runs at frame_rate=20 (PIT ticks/frame, 4 ms
 * each → 80 ms per engine frame); the crawl scrolls 1 classic px
 * per engine frame. The application drives this from its own wall clock
 * for smooth motion regardless of host framerate. */
#define TITLE_FRAME_BUDGET_US 80000ull
/* The baked lines and smaller copies of them, each half as large as the one
 * before: a line that goes away shrinks to a small part of its size, and
 * would shimmer without them. */
#define TITLE_LEVELS 6

/* The font of the restored opening, close to the one of the Star Wars films.
 * The game's capitals are 15 rows tall and stand on row 15 of a cell of 20,
 * at 10.8 atlas pixels each. This font is wider, so its capitals get 82% of
 * that height, and the longest line still fits in the screen. */
#define TITLE_FONT_FILE "assets/fonts/LibreFranklin-Bold.ttf"
#define TITLE_FONT_SLOT 4
#define TITLE_FONT_EM 179.25f
#define TITLE_LINE_H 216
#define TITLE_LINE_BASELINE 162
#define TITLE_LINE_PAD 16 /* empty pixels at both ends, for smooth edges */
#define TITLE_PHRASE_LINES 2

struct TieScene2dTextRenderer {
	AeronTextureFormat target_format;
	TieScene2dTextFontAtlas fonts[MAX_FONTS];
	TieScene2dFontFit fits[MAX_FONTS];

	/* Offscreen text RT for the title crawl. Lazily created on
	 * first prep call. Format matches `target_format` so the same
	 * blit pipeline can sample it. */
	AeronRenderTarget* title_rt[TITLE_LEVELS];
	AeronDrawList2D* title_bake_list[TITLE_LEVELS];
	AeronTexture* title_texture; /* the finished targets, as its levels */
	/* The font of the restored opening, or NULL with the game's own. */
	AeronFontFace* title_face;
	int title_rt_w;
	int title_rt_h;

	/* Cached scene state. The application tracks the scene_tag of the
	 * last prepped scene; when prep is called with a different tag
	 * (or the snap has no crawl), slots are re-rendered (or cleared)
	 * and the start timestamp captured. Between transitions, prep
	 * is a no-op. */
	char cached_scene_tag[64];
	uint64_t crawl_start_us;
	TieScene2dTextTitleCrawlSlot slots[TITLE_MAX_SLOTS];
	int slot_count;
	/* "A long time ago...", which the game shows as a picture. */
	TieScene2dTextTitleCrawlSlot phrase[TITLE_PHRASE_LINES];

	/* Reused across submit() calls — the array lets the composition
	 * layer treat fonts as a flat TieScene2dFontAtlas[]. */
	TieScene2dFontAtlas compose_fonts[MAX_FONTS];

	/* Optional override for the title-crawl tint. When active, the
	 * binary's per-line palette ramp is bypassed and each line is
	 * tinted with (crawl_tint_r/g/b), which fades out in the distance. Channel values are linear-RGB in [0, 1]. */
	bool crawl_tint_override;
	float crawl_tint_r;
	float crawl_tint_g;
	float crawl_tint_b;
};

/* Returns the loaded atlas for `font_id`, falling back to font 0 if
 * the requested id isn't loaded. NULL only if no fonts are loaded. */
static int TieScene2dText_FontSlot(uint8_t domain, uint8_t font_id) {
	switch ((TieFontDomain)domain) {
		case TIE_FONT_DOMAIN_TITLE:
			return 4;
		case TIE_FONT_DOMAIN_COCKPIT:
			return font_id == 4 ? 6 : 5;
		case TIE_FONT_DOMAIN_LANDRU:
		default:
			return font_id;
	}
}

static const TieScene2dTextFontAtlas* TieScene2dTextRenderer_PickFont(const TieScene2dTextRenderer* g,
																	  uint8_t domain, uint8_t font_id) {
	int slot = TieScene2dText_FontSlot(domain, font_id);
	if (slot >= 0 && slot < MAX_FONTS && g->fonts[slot].loaded)
		return &g->fonts[slot];
	if (g->fonts[0].loaded)
		return &g->fonts[0];
	return NULL;
}

TieScene2dTextRenderer* TieScene2dTextRenderer_Init(AeronCommandBuffer* cmd, AeronTextureFormat target_format,
													const char* atlas_basename) {
	if (!cmd)
		return NULL;
	TieScene2dTextRenderer* g = (TieScene2dTextRenderer*)calloc(1, sizeof(TieScene2dTextRenderer));
	if (!g) {
		Aeron_RequestFatalRendererError("text renderer allocation");
		return NULL;
	}
	g->target_format = target_format;

	if (atlas_basename && !AeronFontAtlas_Load(&g->fonts[0], cmd, atlas_basename)) {
		free(g);
		return NULL;
	}

	for (int level = 0; level < TITLE_LEVELS; level++) {
		g->title_bake_list[level] = AeronDrawList_Create(
			level ? 1 : (TIE_MAX_TITLE_CRAWL_LINES + TITLE_PHRASE_LINES) * TIE_TITLE_CRAWL_MAX_CHARS);
		if (!g->title_bake_list[level]) {
			Aeron_RequestFatalRendererError("text renderer resource creation");
			TieScene2dTextRenderer_Shutdown(g);
			return NULL;
		}
	}
	return g;
}

bool TieScene2dTextRenderer_LoadFont(TieScene2dTextRenderer* g, AeronCommandBuffer* cmd, uint8_t font_id,
									 const char* atlas_basename) {
	if (!g || !cmd || font_id >= MAX_FONTS)
		return false;
	/* Caller already supplied a primary in init; if they re-supply
	 * the same slot here, free the previous load first. */
	TieScene2dTextFontAtlas* slot = &g->fonts[font_id];
	if (slot->loaded)
		AeronFontAtlas_Release(slot);
	return AeronFontAtlas_Load(slot, cmd, atlas_basename) != 0;
}

bool TieScene2dTextRenderer_LoadFontRgba8(TieScene2dTextRenderer* g, AeronCommandBuffer* cmd, uint8_t font_id,
										  const AeronFontAtlasRgba8Desc* desc) {
	if (!g || !cmd || font_id >= MAX_FONTS || !desc)
		return false;
	TieScene2dTextFontAtlas* slot = &g->fonts[font_id];
	if (slot->loaded)
		AeronFontAtlas_Release(slot);
	return AeronFontAtlas_InitRgba8(slot, cmd, desc);
}

bool TieScene2dTextRenderer_LoadFontVfs(TieScene2dTextRenderer* g, AeronCommandBuffer* cmd, uint8_t font_id,
										AeronVfs* vfs, AeronVfsRoot root, const char* atlas_basename,
										size_t maximum_file_size) {
	if (!g || !cmd || font_id >= MAX_FONTS || !vfs || !atlas_basename)
		return false;
	TieScene2dTextFontAtlas* slot = &g->fonts[font_id];
	if (slot->loaded)
		AeronFontAtlas_Release(slot);
	return AeronFontAtlas_LoadVfs(slot, cmd, vfs, root, atlas_basename, maximum_file_size) != 0;
}

bool TieScene2dTextRenderer_LoadMenuFont(TieScene2dTextRenderer* g, AeronCommandBuffer* cmd) {
	/* This font's capitals are 55 pixels tall and stand on row 56 of the cell. The game's are 7 rows tall, of 10.8
	 * pixels each in an extracted atlas. At 6 rows this font is as wide as the game's, so the lines still fit where the
	 * game breaks them. Both stand on the same row. */
	const float row = 10.8f, scale = 6.0f * row / 55.0f;
	if (!TieScene2dTextRenderer_LoadFontVfs(g, cmd, 0, Aeron_GetVfs(), AERON_VFS_ROOT_RESOURCE, "assets/fonts/menu",
											1u << 20))
		return false;
	g->fits[0] = (TieScene2dFontFit) { .scale = scale, .down = 7.0f * row - 56.0f * scale };
	return true;
}

bool TieScene2dTextRenderer_LoadTitleFont(TieScene2dTextRenderer* g, AeronCommandBuffer* cmd) {
	enum { FIRST = ' ', COUNT = '~' - ' ' + 1 };
	uint32_t codepoints[COUNT];
	if (!g || !cmd || g->title_face)
		return false;
	for (int i = 0; i < COUNT; i++)
		codepoints[i] = (uint32_t)(FIRST + i);
	g->title_face = AeronFontFace_LoadVfs(Aeron_GetVfs(), AERON_VFS_ROOT_RESOURCE, TITLE_FONT_FILE, 1u << 20);
	if (!g->title_face)
		return false;
	const AeronFontFaceAtlasDesc desc = {
		.em_pixels = TITLE_FONT_EM,
		.first_char = FIRST,
		.char_count = COUNT,
		.codepoints = codepoints,
		.debug_name = "opening text",
	};
	AeronFontAtlas_Release(&g->fonts[TITLE_FONT_SLOT]);
	if (!AeronFontFace_BuildAtlas(g->title_face, cmd, &desc, &g->fonts[TITLE_FONT_SLOT]))
		return false;
	/* The yellow of the films. */
	TieScene2dTextRenderer_SetCrawlTint(g, true, TieScene2dSrgb_ByteToLinear(255), TieScene2dSrgb_ByteToLinear(232),
										TieScene2dSrgb_ByteToLinear(31));
	return true;
}

void TieScene2dTextRenderer_SetCrawlTint(TieScene2dTextRenderer* g, bool active, float r, float green,
										 float b) {
	if (!g)
		return;
	g->crawl_tint_override = active;
	g->crawl_tint_r = r;
	g->crawl_tint_g = green;
	g->crawl_tint_b = b;
}

const TieScene2dFontAtlas* TieScene2dTextRenderer_ComposeFonts(const TieScene2dTextRenderer* g,
															   int* out_count) {
	if (out_count)
		*out_count = g ? MAX_FONTS : 0;
	return g ? g->compose_fonts : NULL;
}

static void TieScene2dText_PopulateComposeFonts(TieScene2dTextRenderer* g);

float TieScene2dTextRenderer_MeasureFestringClassic(TieScene2dTextRenderer* g, uint8_t font_domain,
													uint8_t font_id, const TieScene2dTextSpace* space,
													const char* text) {
	if (!g || !text || !text[0])
		return 0.0f;
	/* Refresh the compose view of the loaded fonts — populate is
	 * the same call sites use before emitting; cheap. */
	TieScene2dText_PopulateComposeFonts(g);
	const int slot = TieScene2dText_FontSlot(font_domain, font_id);
	if (slot < 0 || slot >= MAX_FONTS)
		return 0.0f;
	const TieScene2dFontAtlas* fa = &g->compose_fonts[slot];
	if (!fa->loaded)
		return 0.0f;
	return TieScene2dText_MeasureFestringClassic(fa, space, text);
}

static void TieScene2dText_ReleaseTitleTargets(TieScene2dTextRenderer* g) {
	for (int level = 0; level < TITLE_LEVELS; level++) {
		if (g->title_rt[level])
			Aeron_DestroyRenderTarget(g->title_rt[level]);
		g->title_rt[level] = NULL;
	}
}

void TieScene2dTextRenderer_Shutdown(TieScene2dTextRenderer* g) {
	if (!g)
		return;
	for (int i = 0; i < MAX_FONTS; i++)
		AeronFontAtlas_Release(&g->fonts[i]);
	TieScene2dText_ReleaseTitleTargets(g);
	Aeron_DestroyTexture(g->title_texture);
	for (int level = 0; level < TITLE_LEVELS; level++)
		AeronDrawList_Destroy(g->title_bake_list[level]);
	AeronFontFace_Release(g->title_face);
	free(g);
}

/* Build the compose-layer view of the loaded font slots. TieScene2dTextGlyphMetric
 * is layout-equivalent to TieScene2dGlyphMetric (same uint16_t fields in
 * the same order), so we can share the underlying array via a cast.
 * Cheap to rebuild every call; ~32 store instructions for 4 slots. */
static void TieScene2dText_PopulateComposeFonts(TieScene2dTextRenderer* g) {
	for (int i = 0; i < MAX_FONTS; i++) {
		const TieScene2dTextFontAtlas* src = &g->fonts[i];
		TieScene2dFontAtlas* dst = &g->compose_fonts[i];
		dst->texture = src->texture;
		dst->atlas_w = src->atlas_w;
		dst->atlas_h = src->atlas_h;
		dst->cell_w = src->cell_w;
		dst->cell_h = src->cell_h;
		dst->first_char = src->first_char;
		dst->num_chars = src->num_chars;
		dst->glyphs = (const TieScene2dGlyphMetric*)src->glyphs;
		dst->fit = g->fits[i];
		dst->loaded = src->loaded;
	}
}

/* ---------- Title crawl (Option B: flat-text RT + projective blit) ----------
 *
 * Each visible line is rendered FLAT into a slot of the offscreen
 * `title_rt` (one row of glyphs, no perspective, atlas-native size), and
 * copied to `title_texture` with smaller levels.
 * The cutscene RT pass then blits each slot as a single trapezoidal
 * quad with projective `position.w`, so the GPU's perspective-correct
 * varying interpolation produces hyperbolic UV sampling — matching
 * exactly what a tilted 3D plane projection would give.
 *
 * Single trilinear sample per fragment of fully-antialiased text =
 * cleaner than per-glyph trap from atlas. */
#define TITLE_CRAWL_STRIP_H_CLASSIC 20.0f

/* Allocate the offscreen text RTs and their texture on demand. Format matches
 * the host cutscene RT format so the same blit pipeline can sample it. */
static bool TieScene2dText_EnsureTitleTargets(TieScene2dTextRenderer* g) {
	bool ok = true;
	for (int level = 0; ok && level < TITLE_LEVELS; level++) {
		if (!g->title_rt[level])
			g->title_rt[level] = Aeron_CreateRenderTarget(&(AeronRenderTargetDesc) {
				.width = TITLE_RT_W >> level,
				.height = TITLE_RT_H >> level,
				.format = g->target_format,
				.sample_count = AERON_SAMPLE_COUNT_1,
			});
		ok = g->title_rt[level] != NULL;
	}
	if (ok && !g->title_texture)
		g->title_texture = Aeron_CreateTexture(&(AeronTextureDesc) {
			.width = TITLE_RT_W,
			.height = TITLE_RT_H,
			.mip_count = TITLE_LEVELS,
			.format = g->target_format,
			.usage = AERON_TEXTURE_USAGE_SAMPLED,
			.debug_name = "opening text",
		});
	if (!ok || !g->title_texture) {
		Aeron_RequestFatalRendererError("title crawl target creation");
		return false;
	}
	g->title_rt_w = TITLE_RT_W;
	g->title_rt_h = TITLE_RT_H;
	return true;
}

/* Draws the glyphs of a line left to right at atlas-native size, in the slot
 * whose top is `slot_y`. Returns the width it uses, or 0 without a glyph. */
static float TieScene2dText_BakeTitleLine(TieScene2dTextRenderer* g, const TieScene2dTextFontAtlas* fa,
										  const char* text, int slot_y) {
	/* The glyphs of the game's font fill whole cells. The ones of a font
	 * face are placed from a baseline, and have kerning. */
	const AeronFontFace* face = fa == &g->fonts[TITLE_FONT_SLOT] ? g->title_face : NULL;
	const float space_between_atlas = face ? 0.0f : 9.0f;
	const float top = (float)(slot_y + (face ? TITLE_LINE_BASELINE : 0));

	/* The binary-equivalent stride is `advance` (= widthArray*9), which is
	 * what lfont_Get_String_Width uses. Track right_edge_atlas as the
	 * position AFTER each glyph's advance — matches
	 * sum(widthArray)+(n-1)*spaceBetween of the FB path. Using cell_right
	 * (dx + atlas_w) instead would include the last glyph's trailing
	 * transparent pad and shift the centered trapezoid LEFT by half that
	 * pad. */
	float pen_x_atlas = face ? (float)TITLE_LINE_PAD : 0.0f;
	float right_edge_atlas = 0.0f;
	unsigned last = 0;
	for (const char* p = text; *p; p++) {
		unsigned ch = (unsigned char)*p;
		if (ch < fa->first_char || ch >= fa->first_char + fa->num_chars)
			continue;
		const TieScene2dTextGlyphMetric* gm = &fa->glyphs[ch - fa->first_char];
		if (gm->advance == 0) {
			pen_x_atlas += space_between_atlas;
			continue;
		}
		if (face && last)
			pen_x_atlas += roundf(AeronFontFace_Kerning(face, last, ch) * TITLE_FONT_EM);
		last = ch;
		if (gm->atlas_w > 0 && gm->atlas_h > 0) {
			float dx = pen_x_atlas + (float)gm->offset_x;
			float dw = (float)gm->atlas_w;

			/* Skip glyphs whose cell would overflow the RT — better to
			 * truncate the line than spill into the next slot. */
			if (dx + dw > (float)g->title_rt_w)
				break;

			AeronDrawList2DSprite sprite = { 0 };
			sprite.texture = fa->texture;
			sprite.dst_x = dx;
			sprite.dst_y = top + (float)gm->offset_y;
			sprite.dst_w = dw;
			sprite.dst_h = (float)gm->atlas_h;
			sprite.src_u0 = (float)gm->atlas_x / (float)fa->atlas_w;
			sprite.src_v0 = (float)gm->atlas_y / (float)fa->atlas_h;
			sprite.src_u1 = (float)(gm->atlas_x + gm->atlas_w) / (float)fa->atlas_w;
			sprite.src_v1 = (float)(gm->atlas_y + gm->atlas_h) / (float)fa->atlas_h;
			sprite.tint[0] = sprite.tint[1] = sprite.tint[2] = sprite.tint[3] = 1.0f;
			sprite.blend = AERON_BLIT2D_BLEND_PMA;
			sprite.filter = AERON_BLIT2D_FILTER_LINEAR;
			AeronDrawList_AddSprite(g->title_bake_list[0], &sprite);
		}
		pen_x_atlas += (float)gm->advance;
		right_edge_atlas = pen_x_atlas;
		pen_x_atlas += space_between_atlas;
	}
	if (right_edge_atlas > 0.0f && face)
		right_edge_atlas += (float)TITLE_LINE_PAD;
	return right_edge_atlas;
}

/* Renders the baked lines, then each smaller level from the one before it, and
 * copies them all to `title_texture`. */
static bool TieScene2dText_FinishTitleBake(TieScene2dTextRenderer* g, AeronCommandBuffer* cmd) {
	const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	for (int level = 0; level < TITLE_LEVELS; level++) {
		AeronDrawList2D* list = g->title_bake_list[level];
		const int width = TITLE_RT_W >> level, height = TITLE_RT_H >> level;
		if (level) {
			AeronDrawList_Begin(list, g->title_rt[level], width, height, AERON_DRAWLIST2D_CLEAR, clear);
			AeronDrawList_AddSprite(list, &(AeronDrawList2DSprite) {
											  .texture = Aeron_RenderTargetGetTexture(g->title_rt[level - 1]),
											  .dst_w = (float)width,
											  .dst_h = (float)height,
											  .src_u1 = 1.0f,
											  .src_v1 = 1.0f,
											  .tint = { 1.0f, 1.0f, 1.0f, 1.0f },
											  .blend = AERON_BLIT2D_BLEND_PMA,
											  .filter = AERON_BLIT2D_FILTER_LINEAR,
										  });
		}
		if (!AeronDrawList_Prepare(list, cmd))
			return false;
		AeronDrawList_Render(list, cmd);
		if (!Aeron_CopyTextureCmd(cmd, &(AeronTextureCopyDesc) {
										   .source = Aeron_RenderTargetGetTexture(g->title_rt[level]),
										   .destination = g->title_texture,
										   .destination_mip_level = (uint32_t)level,
										   .width = (uint32_t)width,
										   .height = (uint32_t)height,
									   }))
			return false;
	}
	return true;
}

/* Scene-tag-driven one-shot prep. Re-rendering only happens on a
 * scene_tag change (or initial entry into a title scene); steady-
 * state calls are no-ops. Empty crawl on the snapshot clears the
 * cached state. */
bool TieScene2dTextRenderer_PrepTitleCrawl(TieScene2dTextRenderer* g, AeronCommandBuffer* cmd,
										   const TieSnapshot* snap) {
	if (!g || !cmd)
		return false;

	/* No crawl on snapshot → drop the texture and mark inactive so
	 * draw_title_crawl skips and the next entry into a title scene
	 * re-renders. */
	if (!snap || snap->title_crawl_count == 0) {
		g->slot_count = 0;
		g->cached_scene_tag[0] = '\0';
		TieScene2dText_ReleaseTitleTargets(g);
		Aeron_DestroyTexture(g->title_texture);
		g->title_texture = NULL;
		return true;
	}

	/* Steady state — same scene as last prep. */
	if (g->cached_scene_tag[0] != '\0' &&
		strncmp(g->cached_scene_tag, snap->scene_tag, sizeof g->cached_scene_tag) == 0) {
		TieScene2dText_ReleaseTitleTargets(g); /* the texture has all of it */
		return true;
	}

	/* Scene transition: re-render. */
	g->slot_count = 0;
	if (!TieScene2dText_EnsureTitleTargets(g))
		return false;
	const TieTitleCrawlLine* lines = snap->title_crawl_lines;
	int line_count = (int)snap->title_crawl_count;

	const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	AeronDrawList_Begin(g->title_bake_list[0], g->title_rt[0], g->title_rt_w, g->title_rt_h,
						AERON_DRAWLIST2D_CLEAR, clear);

	int slot = 0;
	int next_slot_y = 0; /* running cursor — slots vary in height per font */
	static const char* const phrase[TITLE_PHRASE_LINES] = { "A long time ago in a galaxy far,", "far away...." };
	memset(g->phrase, 0, sizeof g->phrase);
	for (int i = 0; i < TITLE_PHRASE_LINES && g->title_face; i++) {
		TieScene2dTextTitleCrawlSlot* s = &g->phrase[i];
		s->slot_y_atlas = next_slot_y;
		s->strip_atlas_h = TITLE_LINE_H;
		s->pen_atlas_w = (int)TieScene2dText_BakeTitleLine(g, &g->fonts[TITLE_FONT_SLOT], phrase[i], next_slot_y);
		next_slot_y += TITLE_LINE_H;
	}
	for (int li = 0; li < line_count && slot < TITLE_MAX_SLOTS; li++) {
		const TieTitleCrawlLine* L = &lines[li];
		if (L->text[0] == '\0')
			continue;

		const TieScene2dTextFontAtlas* fa = TieScene2dTextRenderer_PickFont(g, L->font_domain, L->font_id);
		if (!fa || fa->cell_h == 0)
			continue;

		/* Slot height matches the font's cell_h exactly so the rendered
		 * glyphs fill the slot vertically. The blit pass scales this
		 * cell_h to the strip's classic-coord 20 px height — which
		 * effectively magnifies font8 to the apparent height of the
		 * binary's helv-20, matching the original line density. */
		int strip_atlas_h =
			g->title_face && fa == &g->fonts[TITLE_FONT_SLOT] ? TITLE_LINE_H : (int)fa->cell_h;
		if (next_slot_y + strip_atlas_h > g->title_rt_h)
			break; /* RT vertical exhausted */

		const float right_edge_atlas = TieScene2dText_BakeTitleLine(g, fa, L->text, next_slot_y);
		if (right_edge_atlas <= 0.0f)
			continue; /* no glyphs rendered */

		TieScene2dTextTitleCrawlSlot* s = &g->slots[slot];
		s->initial_y = L->initial_y;
		s->pen_atlas_w = (int)(right_edge_atlas + 0.5f);
		if (s->pen_atlas_w > g->title_rt_w)
			s->pen_atlas_w = g->title_rt_w;
		s->strip_atlas_h = strip_atlas_h;
		s->slot_y_atlas = next_slot_y;
		s->font_id = L->font_id;
		s->_pad[0] = s->_pad[1] = s->_pad[2] = 0;
		next_slot_y += strip_atlas_h;
		slot++;
	}
	g->slot_count = slot;

	if (!TieScene2dText_FinishTitleBake(g, cmd)) {
		Aeron_RequestFatalRendererError("title crawl draw-list preparation");
		return false;
	}

	/* Capture scene identity + start time. From now on the application
	 * scrolls independently of tie_core. */
	size_t tag_len = 0;
	while (tag_len < sizeof g->cached_scene_tag - 1 && snap->scene_tag[tag_len])
		++tag_len;
	memcpy(g->cached_scene_tag, snap->scene_tag, tag_len);
	g->cached_scene_tag[tag_len] = '\0';
	g->crawl_start_us = snap->sim_time_us;
	return true;
}

/* Draws "A long time ago..." where the game shows its picture of it (DELT
 * `along`), as wide as that one, and with its lines on the same rows. */
static void TieScene2dText_RecordTitlePhrase(const TieScene2dTextRenderer* g, AeronDrawList2D* list,
											 const TieScene2dViewportTransform* vx, const TieSnapshot* snap) {
	static const float baselines[TITLE_PHRASE_LINES] = { 16.0f, 48.0f };
	const TieActor2DState* picture = NULL;
	for (int i = 0; i < (int)snap->actor_2D_count && !picture; i++) {
		const TieActor2DState* a = &snap->actors_2D[i];
		if ((a->flags & ACTOR2D_VISIBLE) && strncmp(a->res_name, "along", 8) == 0)
			picture = a;
	}
	if (!picture || g->phrase[0].pen_atlas_w <= 2 * TITLE_LINE_PAD)
		return;
	const float scale = (float)picture->w * 9.0f / (float)(g->phrase[0].pen_atlas_w - 2 * TITLE_LINE_PAD);
	for (int i = 0; i < TITLE_PHRASE_LINES; i++) {
		const TieScene2dTextTitleCrawlSlot* s = &g->phrase[i];
		const float x = (float)picture->x - (float)TITLE_LINE_PAD / 9.0f * scale;
		const float y = (float)picture->y + baselines[i] - (float)TITLE_LINE_BASELINE / 10.8f * scale;
		AeronDrawList_AddSprite(list, &(AeronDrawList2DSprite) {
										  .texture = g->title_texture,
										  .dst_x = (float)vx->region_x + x * vx->scale_x,
										  .dst_y = (float)vx->region_y + y * vx->scale_y,
										  .dst_w = (float)s->pen_atlas_w / 9.0f * scale * vx->scale_x,
										  .dst_h = (float)s->strip_atlas_h / 10.8f * scale * vx->scale_y,
										  .src_v0 = (float)s->slot_y_atlas / (float)g->title_rt_h,
										  .src_u1 = (float)s->pen_atlas_w / (float)g->title_rt_w,
										  .src_v1 = (float)(s->slot_y_atlas + s->strip_atlas_h) / (float)g->title_rt_h,
										  .tint = { TieScene2dSrgb_ByteToLinear(75), TieScene2dSrgb_ByteToLinear(178),
													TieScene2dSrgb_ByteToLinear(215), 1.0f },
										  .blend = AERON_BLIT2D_BLEND_PMA,
										  .filter = AERON_BLIT2D_FILTER_LINEAR,
									  });
	}
}

void TieScene2dTextRenderer_RecordTitleCrawl(TieScene2dTextRenderer* g, AeronDrawList2D* list, int viewport_w,
											 int viewport_h, const TieSnapshot* snap,
											 const uint32_t* palette) {
	/* Crawl prep already rendered all 18 lines into `title_rt` slots
	 * at scene start. Each frame this call computes per-line current
	 * y from elapsed wall time (independent of tie_core's per-frame
	 * state) and blits each visible slot as a single trapezoidal
	 * quad with projective `position.w`. */
	if (!g || !list || !palette || !snap || !g->title_texture || g->slot_count <= 0)
		return;
	if (viewport_w <= 0 || viewport_h <= 0)
		return;

	/* Engine-frame scroll clock — driven by the engine's own logical
	 * time (view_gbl->time + frame_progress) instead of wall time.
	 * The engine commits at slightly more than 80 ms per frame on a
	 * 60-fps host because of host quantization (commits happen at the
	 * first host tick where elapsed >= budget, not exactly at budget),
	 * so wall-time-derived elapsed_frames was running ~4% ahead of
	 * the engine's actual rate. Using the engine clock makes the
	 * scroll exactly track the binary's pacing. */
	float elapsed_frames = (float)snap->scene_clock.engine_frame + snap->scene_clock.frame_progress;
	/* crawl_start_us is captured at the FIRST emit after scene
	 * transition; that already corresponded to engine_frame=0 for
	 * the new scene because lview_Get_View_Time resets per scene. */
	(void)g->crawl_start_us; /* still tracked but not consulted */

	TieScene2dViewportTransform vx;
	TieScene2dViewport_ComputeXform(viewport_w, viewport_h, &vx);
	TieScene2dText_RecordTitlePhrase(g, list, &vx, snap);

	const float atlas_scale_x = 9.0f;
	const float inv_rt_w = 1.0f / (float)g->title_rt_w;
	const float inv_rt_h = 1.0f / (float)g->title_rt_h;

	/* Three-phase scroll. Phases 1 and 2a mirror the binary's
	 * title_user_Title (title.c): linear scroll at 1 classic px / engine
	 * frame while off-screen below, then linear deceleration
	 *   v(t2) = 1 - t2/256,  y(t2) = 200 - t2 + t2²/512
	 * once past y=200 (line_yvf decays from 4080 in steps of 16).
	 *
	 * The binary stops the line at t2=256 (y=72, v=0) and clears
	 * line_used. At VGA the strip is tiny by then so the dead-stop
	 * is invisible, but at HD scale the line visibly freezes near
	 * the top of the screen for ~30 frames before the scene-end
	 * fade. To preserve the binary's apparent speed everywhere it's
	 * actually visible while avoiding that frozen tail, hand off at
	 * t2=192 to an exponential approach toward the y=40 vanishing
	 * point. The handoff is C¹ smooth — at t2=192 the linear-decel
	 * curve has y=80 and v=-0.25, which is exactly what -(y-40)/160
	 * gives, so neither position nor velocity jumps at the seam. */
	const float kPhase2bStart_t2 = 192.0f;
	const float kPhase2bStart_y = 80.0f;
	const float kVanishingY = 40.0f;
	const float kInvAccel = 1.0f / 512.0f;     /* phase-2a: 0.5 / 256 */
	const float kPhase2bDecay = 1.0f / 160.0f; /* phase-2b: v=-(y-40)/160 */

	for (int si = 0; si < g->slot_count; si++) {
		const TieScene2dTextTitleCrawlSlot* s = &g->slots[si];
		if (s->pen_atlas_w <= 0)
			continue;

		/* Phase 1 (line_y >= 200): linear scroll at 1 classic px per
		 * engine frame. Consecutive lines enter the visible region
		 * 28 frames apart, matching the binary's `28*i` initial offset. */
		float entry_t = s->initial_y - 200.0f;
		float top_y_c;
		if (elapsed_frames < entry_t) {
			top_y_c = s->initial_y - elapsed_frames;
		} else {
			float t2 = elapsed_frames - entry_t;
			if (t2 < kPhase2bStart_t2) {
				top_y_c = 200.0f - t2 + t2 * t2 * kInvAccel;
			} else {
				float dt = t2 - kPhase2bStart_t2;
				top_y_c = kVanishingY + (kPhase2bStart_y - kVanishingY) * expf(-dt * kPhase2bDecay);
			}
		}
		if (top_y_c >= 200.0f)
			continue; /* still off-screen below */

		/* Perspective stretch matches the binary's title_draw_Title:
		 *   stretch(y) = (y - 40) / 160; vanishing point at y=40,
		 *   full natural scale at y=200. */
		float top_stretch = (top_y_c - 40.0f) / 160.0f;
		if (top_stretch <= 0.0f)
			continue; /* past the vanishing point */
		if (top_stretch > 1.0f)
			top_stretch = 1.0f;

		/* Strip vertical foreshortening: same factor as horizontal,
		 * so the line projects as if from a uniformly-tilted plane.
		 * The strip's classic-coord height tracks the binary's helv-20
		 * cell (20 classic px) — this magnifies the font8 atlas (which
		 * has a smaller native cell) up to helv-20 apparent size and
		 * keeps line spacing density visually equivalent.
		 *
		 * No clamp on bot_stretch: when the trapezoid's bottom edge
		 * extends below the screen (bot_y_c > 200, common for the few
		 * frames right after a line enters from the bottom), the
		 * unclamped value keeps top_w = bot_stretch/top_stretch fixed
		 * at 9/8. Clamping bot_stretch to 1.0 would degenerate the
		 * trapezoid to a rectangle at entry then "snap" back to the
		 * tilted shape as the line moves up — visible as a perspective
		 * jump. The off-screen part of the quad is GPU-clipped. */
		float strip_h_c = TITLE_CRAWL_STRIP_H_CLASSIC * top_stretch;
		float bot_y_c = top_y_c + strip_h_c;
		float bot_stretch = (bot_y_c - 40.0f) / 160.0f;

		/* Natural classic-coord text width: convert the slot's used
		 * atlas extent through atlas_scale_x and apply the same
		 * cell_h→strip-h vertical magnification factor so X and Y
		 * scale uniformly. The font appears at strip_h_c / cell_h_c
		 * times its native width. */
		float cell_h_c = (float)s->strip_atlas_h / 10.8f; /* atlas_scale_y */
		float font_magnify = (cell_h_c > 0.0f) ? TITLE_CRAWL_STRIP_H_CLASSIC / cell_h_c : 1.0f;
		float natural_w_c = ((float)s->pen_atlas_w / atlas_scale_x) * font_magnify;
		float text_top_w_c = natural_w_c * top_stretch;
		float text_bot_w_c = natural_w_c * bot_stretch;

		/* Trapezoid corners in classic px, centered on x=160. */
		float top_left_c = 160.0f - 0.5f * text_top_w_c;
		float top_right_c = 160.0f + 0.5f * text_top_w_c;
		float bot_left_c = 160.0f - 0.5f * text_bot_w_c;
		float bot_right_c = 160.0f + 0.5f * text_bot_w_c;

		/* Convert to viewport px. */
		float top_left_vp = (float)vx.region_x + top_left_c * vx.scale_x;
		float top_right_vp = (float)vx.region_x + top_right_c * vx.scale_x;
		float bot_left_vp = (float)vx.region_x + bot_left_c * vx.scale_x;
		float bot_right_vp = (float)vx.region_x + bot_right_c * vx.scale_x;
		float top_y_vp = (float)vx.region_y + top_y_c * vx.scale_y;
		float strip_h_vp = strip_h_c * vx.scale_y;

		/* Source UV — the line's slot in title_rt. (u0, v0) = top-left
		 * of the rendered text region; (u1, v1) = bottom-right. */
		float u0 = 0.0f;
		float v0 = (float)s->slot_y_atlas * inv_rt_h;
		float u1 = (float)s->pen_atlas_w * inv_rt_w;
		float v1 = (float)(s->slot_y_atlas + s->strip_atlas_h) * inv_rt_h;

		/* Projective `w` ratio: bot_stretch / top_stretch ≥ 1. The
		 * GPU rasterizer uses this for hyperbolic varying interpolation,
		 * giving proper perspective text sampling across the trap. */
		float top_w = bot_stretch / top_stretch;

		/* Build the trap blit uniforms. dst_rect describes the BOTTOM
		 * rectangle (full bottom width × strip height); top corners
		 * shift inward via trap. */
		AeronDrawList2DSprite sprite = { 0 };
		sprite.texture = g->title_texture;
		sprite.dst_x = bot_left_vp;
		sprite.dst_y = top_y_vp;
		sprite.dst_w = bot_right_vp - bot_left_vp;
		sprite.dst_h = strip_h_vp;
		sprite.src_u0 = u0;
		sprite.src_v0 = v0;
		sprite.src_u1 = u1;
		sprite.src_v1 = v1;

		/* Per-line tint. Default path replicates the binary's palette
		 * ramp at the strip mid-row: color_index = ((mid_y-40)>>1)+96,
		 * clamped to >= 96, minus the engine's end-of-scene fade.
		 * Override path uses the application-supplied (r,g,b). */
		float mid_y_c = top_y_c + 0.5f * strip_h_c;
		float tr, tg, tb;
		float ta = 1.0f;
		if (g->crawl_tint_override) {
			/* As in the films, a line keeps its full color on most of
			 * its way and fades out near the y=40 vanishing point. At
			 * the end of the scene the engine darkens the lines by 34
			 * steps before it clears them. */
			const float left = 1.0f - (float)snap->title_crawl_fade / 34.0f;
			float k = (mid_y_c - 40.0f) / 70.0f;
			if (k < 0.0f)
				k = 0.0f;
			if (k > 1.0f)
				k = 1.0f;
			/* The line turns transparent, so the stars behind it show. */
			ta = k * TieScene2dSrgb_ToLinear(left > 0.0f ? left : 0.0f);
			tr = g->crawl_tint_r;
			tg = g->crawl_tint_g;
			tb = g->crawl_tint_b;
		} else {
			int color = ((int)(mid_y_c - 40.0f) >> 1) + 96 - (int)snap->title_crawl_fade;
			if (color < 96)
				color = 96;
			if (color > 255)
				color = 255;
			uint32_t argb = palette[(uint8_t)color];
			TieScene2dSrgb_PalToLinearRgb(argb, &tr, &tg, &tb);
		}
		sprite.tint[0] = tr * ta;
		sprite.tint[1] = tg * ta;
		sprite.tint[2] = tb * ta;
		sprite.tint[3] = ta;
		sprite.blend = AERON_BLIT2D_BLEND_PMA;
		sprite.filter = AERON_BLIT2D_FILTER_LINEAR;
		sprite.trap_top_dx_left_px = top_left_vp - bot_left_vp;
		sprite.trap_top_dx_right_px = top_right_vp - bot_right_vp;
		sprite.trap_top_w = top_w;
		AeronDrawList_AddSprite(list, &sprite);
	}
}

void TieScene2dTextRenderer_RecordInSpace(TieScene2dTextRenderer* g, AeronDrawList2D* list, int viewport_w,
										  int viewport_h, const TieScene2dTextSpace* space,
										  const TieUIText* texts, int text_count, const uint32_t* palette) {
	if (!g || !list || !texts || text_count <= 0 || !palette)
		return;
	if (viewport_w <= 0 || viewport_h <= 0)
		return;
	if (!space)
		space = &TIE_SCENE2D_TEXT_SPACE_CLASSIC_VGA;

	TieScene2dText_PopulateComposeFonts(g);
	TieScene2dCanvas canvas;
	TieScene2dCanvas_Begin(&canvas, list, viewport_w, viewport_h);
	TieScene2dText_RecordUiText(&canvas, g->compose_fonts, MAX_FONTS, space, texts, text_count, palette);
}

void TieScene2dTextRenderer_RecordFestringInSpace(TieScene2dTextRenderer* g, AeronDrawList2D* list,
												  int viewport_w, int viewport_h,
												  const TieScene2dTextSpace* space, const TieUIText* texts,
												  int text_count, const uint32_t* palette) {
	/* Flight-sim text path — see text_layout.h above
	 * `TieScene2dText_RecordFestringUiText`. Routes through the
	 * festring/rtsvga2 emit (handles `[`/`]`/0xFE color escapes,
	 * ignores 0x01/0x02 landru toggles, no neighbour-pair shadow).
	 *
	 * `pass_depth_format` selects the depth-aware pipeline variant
	 * — required when this draws inside the flight-main pass (which
	 * has D32_FLOAT depth bound) instead of cockpit's own no-depth
	 * pass. INVALID for the legacy no-depth case. */
	if (!g || !list || !texts || text_count <= 0 || !palette)
		return;
	if (viewport_w <= 0 || viewport_h <= 0)
		return;
	if (!space)
		space = &TIE_SCENE2D_TEXT_SPACE_CLASSIC_VGA;

	TieScene2dText_PopulateComposeFonts(g);
	TieScene2dCanvas canvas;
	TieScene2dCanvas_Begin(&canvas, list, viewport_w, viewport_h);
	TieScene2dText_RecordFestringUiText(&canvas, g->compose_fonts, MAX_FONTS, space, texts, text_count,
										palette);
}

void TieScene2dTextRenderer_RecordFestringScaled(TieScene2dTextRenderer* g, AeronDrawList2D* list,
												 int viewport_w, int viewport_h,
												 const TieScene2dTextSpace* space, const TieUIText* texts,
												 int text_count, const uint32_t* palette, float offset_x,
												 float offset_y, float scale_x, float scale_y, int target_w,
												 int target_h) {
	if (!g || !list || !texts || text_count <= 0 || !palette || viewport_w <= 0 || viewport_h <= 0)
		return;
	if (!space)
		space = &TIE_SCENE2D_TEXT_SPACE_CLASSIC_VGA;

	TieScene2dText_PopulateComposeFonts(g);
	TieScene2dCanvas canvas;
	TieScene2dCanvas_Begin(&canvas, list, viewport_w, viewport_h);
	TieScene2dCanvas_SetOutputTransform(&canvas, offset_x, offset_y, scale_x, scale_y, target_w, target_h);
	TieScene2dText_RecordFestringUiText(&canvas, g->compose_fonts, MAX_FONTS, space, texts, text_count,
										palette);
}

void TieScene2dTextRenderer_Record(TieScene2dTextRenderer* g, AeronDrawList2D* list, int viewport_w,
								   int viewport_h, const TieUIText* texts, int text_count,
								   const uint32_t* palette) {
	/* Canonical VGA layout. */
	TieScene2dTextRenderer_RecordInSpace(g, list, viewport_w, viewport_h, &TIE_SCENE2D_TEXT_SPACE_CLASSIC_VGA,
										 texts, text_count, palette);
}
