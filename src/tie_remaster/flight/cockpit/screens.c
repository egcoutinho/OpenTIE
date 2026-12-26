#include "tie_remaster/flight/cockpit/screens.h"

#include "aeron/aeron.h"
#include "aeron/log.h"
#include "aeron/render.h"
#include "aeron/scene/font_atlas.h"
#include "aeron/scene/font_face.h"
#include "tie_remaster/flight/cockpit/common.h"
#include "tie_remaster/flight/cockpit/screen_sources.h"
#include "tie_remaster/flight/cockpit/screen_text.h"
#include "tie_remaster/flight/cockpit/target_screen.h"
#include "tie_remaster/flight/cockpit/text.h"
#include "tie_remaster/flight/cockpit/text_screens.h"
#include "tie_remaster/flight/cockpit3d.h"
#include "tie_remaster/flight/remastered_mode.h"
#include "tie_remaster/scene2d/srgb_math.h"
#include "tie_runtime/snapshot/snapshot.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Layout ---------------------------------------------------------------------------------------------------
 *
 * Each cell holds one HUD image, or a part of one, of OpenXWA's dynamic cockpit (its anchor, dc_anchor_records) at
 * CELL_SCALE target pixels to the classic pixel, so the rectangles of dc_sources[] apply to it as they are. A HUD
 * picture is drawn where hud_fixed.c emits it: its centre at the emitted classic position, its classic size, which
 * is the picture's own size. */

#define CELL_SCALE 3.0f

enum { CELL_LEFT_POWER, CELL_RIGHT_POWER, CELL_SHIELDS, CELL_BEAM, CELL_LASERS, CELL_TOP, CELL_COUNT };

typedef struct Cell {
	float anchor_x, anchor_y; /* classic position of the anchor image's centre */
	float image_w, image_h;   /* the anchor image's size */
	float origin_x, origin_y; /* where its top left corner falls in the target */
	float scale;              /* target pixels to the classic pixel */
	AeronRectI area;          /* the part of the target that the cell may draw to, 0 wide for all of it */
} Cell;

/* The classic position of each cell's anchor image: the centre of the image that dc_anchor_records names
 * (hud_fixed.c: left scope 55,433; right scope 585,433; shield base 38,338; beam base 602,338; target display
 * 320,62). y counts from the bottom of the 640 x 480 HUD, as hud_fixed.c's fixed_emit takes it. */
static const Cell kCells[CELL_COUNT] = {
	[CELL_LEFT_POWER] = { 55.0f, 433.0f, 128.0f, 128.0f, 0.0f, 256.0f, CELL_SCALE, { 0, 256, 384, 384 } },
	[CELL_RIGHT_POWER] = { 585.0f, 433.0f, 128.0f, 128.0f, 384.0f, 256.0f, CELL_SCALE, { 384, 256, 384, 384 } },
	[CELL_SHIELDS] = { 38.0f, 338.0f, 128.0f, 128.0f, 768.0f, 256.0f, CELL_SCALE, { 768, 256, 384, 384 } },
	[CELL_BEAM] = { 602.0f, 338.0f, 128.0f, 128.0f, 1152.0f, 256.0f, CELL_SCALE, { 1152, 256, 384, 384 } },
	[CELL_LASERS] = { 320.0f, 62.0f, 256.0f, 128.0f, -138.0f, 736.0f, CELL_SCALE, { 0, 640, 512, 128 } },
	/* The panel behind the top texts, which only the view without a cockpit has: no place in the atlas. */
	[CELL_TOP] = { 320.0f, 464.0f, 640.0f, 32.0f, 0.0f, 0.0f, CELL_SCALE, { 0, 0, 1, 1 } },
};

/* The text cells in the text target, in columns of two, next to nothing of the graphics (the radar slots take x < 512
 * of the atlas's top 256 pixels, the graphics cells are below them). */
#define TEXT_CELL_X 512
#define TEXT_CELL_W 384
#define TEXT_CELL_H 96
#define TEXT_EM_PIXELS 60.0f
#define TEXT_MARGIN 12.0f
#define TEXT_CELL_ROWS 2

enum { TEXT_SPEED, TEXT_CLOCK, TEXT_MISSILES_LEFT, TEXT_MISSILES_RIGHT, TEXT_CELLS };

/* The cells of the texts in the small font, side by side under the other text cells. */
#define SMALL_CELL_Y 192
#define SMALL_CELL_W 512
#define SMALL_CELL_H 64

enum { SMALL_NAME, SMALL_MISSILES, SMALL_CELLS };

/* dc_sources[] rectangles in the pixels of the image of the cell (dynamic_cockpit.c:75-125). */
typedef struct SourceRect {
	int cell;
	float x0, y0, x1, y1;
} SourceRect;

static const SourceRect kLaserRecharge = { CELL_LEFT_POWER, 9, 19, 15, 62 };
static const SourceRect kShieldRecharge = { CELL_LEFT_POWER, 9, 64, 15, 107 };
static const SourceRect kEnginePower = { CELL_RIGHT_POWER, 113, 19, 119, 62 };
static const SourceRect kBeamRecharge = { CELL_RIGHT_POWER, 113, 64, 119, 107 };
static const SourceRect kShields = { CELL_SHIELDS, 40.5f, 25.5f, 98.5f, 99.5f };
static const SourceRect kBeamLevel = { CELL_BEAM, 29.5f, 25.5f, 87.5f, 99.5f };
static const SourceRect kThrottleBar = { CELL_SHIELDS, 104, 20, 106, 108 };
static const SourceRect kDualLasersLeft = { CELL_LASERS, 60, -4, 127, 5 };
static const SourceRect kDualLasersRight = { CELL_LASERS, 135, -4, 202, 5 };
static const SourceRect kQuadLasersLeft = { CELL_LASERS, 60, -12, 127, 5 };
static const SourceRect kQuadLasersRight = { CELL_LASERS, 135, -12, 202, 5 };
static const SourceRect kSingleLaser = { CELL_LASERS, 55, -12, 202, 5 };
static const SourceRect kSixLasersLeft = { CELL_LASERS, 60, -22, 127, 5 };
static const SourceRect kSixLasersRight = { CELL_LASERS, 135, -22, 202, 5 };
static const SourceRect kShieldsFront = { CELL_SHIELDS, 34, 13, 63, 25 };
static const SourceRect kShieldsBack = { CELL_SHIELDS, 34, 99, 63, 115 };

/* The hull outline's classic size: its 256 pixels times HullIconScale 50 of TFTC-C's Hooks.ini, over 256, over the
 * 1080 / 600 of the HUD's height ratio. */
#define HULL_CLASSIC_SIZE (256.0f * 50.0f / 256.0f / (1080.0f / 600.0f))

#define MAX_PICTURES 64

/* The pictures' groups, and the segment of a laser's charge bar. */
#define HUD_GROUP 12000
#define HULL_GROUP 26000
#define LASER_SEGMENT 2400

/* The panels behind the instruments, in the view without a cockpit (hud_fixed.c:195-228, 419-503): the halves of the
 * top one with the warheads' icon, the scopes, the one on the right with and without a beam, the shield's, the beam's,
 * the target display's, and the box of a gun's bar. */
enum {
	PANEL_TOP_LEFT = 2700,
	PANEL_TOP_RIGHT = 2800,
	PANEL_WARHEADS = 4900,
	PANEL_LEFT_SCOPE = 4500,
	PANEL_RIGHT_SCOPE_BEAM = 4600,
	PANEL_RIGHT_SCOPE = 400,
	PANEL_SHIELDS = 4300,
	PANEL_BEAM = 4400,
	PANEL_TARGET = 1100,
	PANEL_LASER_BAR = 2300,
};
/* HUDInnerColor of TFTC-C's FlightModels ini files, 0.2, 0.2, 0.22, as the reticle's rings have it. */
#define PANEL_COLOR 0xff333338u

typedef struct Picture {
	int group, id;
	int x, y, w, h; /* in the atlas texture */
} Picture;

struct TieCockpitScreens {
	const Cell* cells; /* where the instruments go: kCells, or hud_cells while RecordHud draws */
	Cell hud_cells[CELL_COUNT];
	bool tried, ready;
	unsigned generation; /* TieRemasteredMode_Generation when the pictures were loaded */
	AeronTexture* texture;
	int texture_w, texture_h;
	Picture pictures[MAX_PICTURES];
	int picture_count;
	AeronFontAtlas font;
	TieScreenFont small_font; /* the shields' percentages, the warheads next to the reticle, and the small cells */
	/* The box of each text cell, the small ones after the others. It only grows while the craft stays the same, as
	 * OpenXWA's does (dc_grow_auto), so that a number that loses a digit isn't stretched over the screen. */
	float text_box[TEXT_CELLS + SMALL_CELLS][4];
	bool text_box_valid[TEXT_CELLS + SMALL_CELLS];
	int text_box_craft; /* the hull icon of the craft that the boxes belong to */
	/* The source rows that the instruments fill. */
	int src_laser_recharge, src_shield_recharge, src_engine_power, src_beam_recharge, src_shields, src_beam_level,
		src_throttle_bar, src_dual_lasers_left, src_dual_lasers_right, src_quad_lasers_left, src_quad_lasers_right,
		src_six_lasers_left, src_six_lasers_right, src_shields_front, src_shields_back, src_autosize_speed,
		src_autosize_time, src_autosize_missiles_left, src_autosize_missiles_right, src_targeting_computer,
		src_text_screens[TIE_TEXT_SCREEN_COUNT], src_single_laser, src_autosize_name, src_autosize_missiles;
	TieTargetScreen* target_screen;
	TieTextScreens* text_screens;
};

TieCockpitScreens* TieCockpitScreens_Create(void) {
	TieCockpitScreens* screens = (TieCockpitScreens*)calloc(1, sizeof(TieCockpitScreens));
	if (screens) {
		screens->cells = kCells;
		screens->target_screen = TieTargetScreen_Create();
		screens->text_screens = TieTextScreens_Create();
	}
	return screens;
}

void TieCockpitScreens_Destroy(TieCockpitScreens* screens) {
	if (!screens)
		return;
	if (screens->texture)
		Aeron_DestroyTexture(screens->texture);
	AeronFontAtlas_Release(&screens->font);
	TieScreenFont_Release(&screens->small_font);
	TieTargetScreen_Destroy(screens->target_screen);
	TieTextScreens_Destroy(screens->text_screens);
	free(screens);
}

/* ---- Loading -------------------------------------------------------------------------------------------------- */

#define HUD_ATLAS_MAX_BYTES ((size_t)64 * 1024 * 1024)
#define FONT_MAX_BYTES ((size_t)8 * 1024 * 1024)
#define FONT_FILE "assets/fonts/DejaVuSans.ttf"

static bool LoadPictures(TieCockpitScreens* screens, AeronCommandBuffer* cmd) {
	uint8_t *list = NULL, *pixels = NULL;
	size_t list_size = 0, pixel_size = 0;
	bool ok = false;
	if (!TieFlightCockpit3d_ReadFile("cockpits/hud/hud.tsv", 1u << 16, &list, &list_size) ||
		!TieFlightCockpit3d_ReadFile("cockpits/hud/hud.rgba", HUD_ATLAS_MAX_BYTES, &pixels, &pixel_size))
		goto done;
	/* The list is text without a terminator: copy it. */
	char* text = (char*)malloc(list_size + 1);
	if (!text)
		goto done;
	memcpy(text, list, list_size);
	text[list_size] = '\0';
	int width = 0, height = 0, used = 0;
	if (sscanf(text, "%d %d%n", &width, &height, &used) != 2 || width <= 0 || height <= 0 ||
		(size_t)width * (size_t)height * 4u != pixel_size) {
		free(text);
		goto done;
	}
	const char* cursor = text + used;
	screens->picture_count = 0;
	while (screens->picture_count < MAX_PICTURES) {
		Picture p;
		int consumed = 0;
		if (sscanf(cursor, "%d %d %d %d %d %d%n", &p.group, &p.id, &p.x, &p.y, &p.w, &p.h, &consumed) != 6)
			break;
		cursor += consumed;
		if (p.x < 0 || p.y < 0 || p.w <= 0 || p.h <= 0 || p.x + p.w > width || p.y + p.h > height)
			continue;
		screens->pictures[screens->picture_count++] = p;
	}
	free(text);
	screens->texture = Aeron_CreateTexture(&(AeronTextureDesc) {
		.width = width,
		.height = height,
		.mip_count = 1,
		.format = AERON_TEXTURE_FORMAT_RGBA8_SRGB,
		.usage = AERON_TEXTURE_USAGE_SAMPLED | AERON_TEXTURE_USAGE_TRANSFER_DST,
	});
	if (!screens->texture)
		goto done;
	screens->texture_w = width;
	screens->texture_h = height;
	ok = Aeron_UploadTextureDataCmd(cmd, &(AeronTextureUploadDesc) {
											 .texture = screens->texture,
											 .width = width,
											 .height = height,
											 .pixels = pixels,
											 .pitch = (size_t)width * 4u,
											 .pixel_format = AERON_PIXEL_FORMAT_RGBA8888,
											 .color_space = AERON_COLOR_SPACE_SRGB,
											 .cycle = 1,
										 }) != 0;
done:
	free(list);
	free(pixels);
	return ok;
}

static const Picture* FindPicture(const TieCockpitScreens* screens, int group, int id) {
	for (int i = 0; i < screens->picture_count; ++i)
		if (screens->pictures[i].group == group && screens->pictures[i].id == id)
			return &screens->pictures[i];
	return NULL;
}

/* The digits and the colon are all that the text cells draw; the other texts have their own sizes. */
static bool LoadFont(TieCockpitScreens* screens, AeronCommandBuffer* cmd) {
	AeronFontFace* face =
		AeronFontFace_LoadVfs(Aeron_GetVfs(), AERON_VFS_ROOT_RESOURCE, FONT_FILE, FONT_MAX_BYTES);
	if (!face)
		return false;
	uint32_t codepoints[11];
	for (int i = 0; i < 11; ++i)
		codepoints[i] = (uint32_t)('0' + i); /* '0'..'9', then ':' */
	const AeronFontFaceAtlasDesc desc = {
		.em_pixels = TEXT_EM_PIXELS,
		.first_char = '0',
		.char_count = 11,
		.codepoints = codepoints,
		.debug_name = "cockpit screens",
	};
	const bool ok = AeronFontFace_BuildAtlas(face, cmd, &desc, &screens->font) != 0;
	/* 12 is the size of OpenXWA's small HUD font (FlightText_SetFontTier 0). */
	if (ok && !TieScreenFont_Load(&screens->small_font, 12, face, cmd, "cockpit small text"))
		Aeron_LogWarn("tie.cockpit3d", "cannot make the screens' small text; it stays blank");
	if (ok && !TieTargetScreen_LoadFont(screens->target_screen, face, cmd))
		Aeron_LogWarn("tie.cockpit3d", "cannot make the targeting computer's text; it stays blank");
	if (ok && !TieTextScreens_LoadFont(screens->text_screens, face, cmd))
		Aeron_LogWarn("tie.cockpit3d", "cannot make the side screens' text; they stay blank");
	AeronFontFace_Release(face);
	return ok;
}

bool TieCockpitScreens_Prepare(TieCockpitScreens* screens, AeronCommandBuffer* cmd) {
	if (!screens)
		return false;
	/* A mode switch or a new import changes what the Remastered folder holds: load again. */
	if (screens->tried && screens->generation != TieRemasteredMode_Generation()) {
		if (screens->texture)
			Aeron_DestroyTexture(screens->texture);
		AeronFontAtlas_Release(&screens->font);
		screens->texture = NULL;
		screens->picture_count = 0;
		screens->tried = screens->ready = false;
	}
	if (screens->tried)
		return screens->ready;
	screens->tried = true;
	screens->generation = TieRemasteredMode_Generation();
	screens->src_laser_recharge = TieCockpitScreen_Find("laser_recharge");
	screens->src_shield_recharge = TieCockpitScreen_Find("shield_recharge");
	screens->src_engine_power = TieCockpitScreen_Find("engine_power");
	screens->src_beam_recharge = TieCockpitScreen_Find("beam_recharge");
	screens->src_shields = TieCockpitScreen_Find("shields");
	screens->src_beam_level = TieCockpitScreen_Find("beam_level");
	screens->src_throttle_bar = TieCockpitScreen_Find("throttle_bar");
	screens->src_dual_lasers_left = TieCockpitScreen_Find("dual_lasers_left");
	screens->src_dual_lasers_right = TieCockpitScreen_Find("dual_lasers_right");
	screens->src_quad_lasers_left = TieCockpitScreen_Find("quad_lasers_left");
	screens->src_quad_lasers_right = TieCockpitScreen_Find("quad_lasers_right");
	screens->src_six_lasers_left = TieCockpitScreen_Find("six_lasers_left");
	screens->src_six_lasers_right = TieCockpitScreen_Find("six_lasers_right");
	screens->src_shields_front = TieCockpitScreen_Find("shields_front");
	screens->src_shields_back = TieCockpitScreen_Find("shields_back");
	screens->src_autosize_speed = TieCockpitScreen_Find("autosize_speed");
	screens->src_autosize_time = TieCockpitScreen_Find("autosize_time");
	screens->src_autosize_missiles_left = TieCockpitScreen_Find("autosize_missiles_left");
	screens->src_autosize_missiles_right = TieCockpitScreen_Find("autosize_missiles_right");
	screens->src_single_laser = TieCockpitScreen_Find("b_wing_lasers");
	screens->src_autosize_name = TieCockpitScreen_Find("autosize_name");
	screens->src_autosize_missiles = TieCockpitScreen_Find("autosize_missiles_trimmed");
	screens->src_targeting_computer = TieCockpitScreen_Find("targeting_computer");
	screens->src_text_screens[TIE_TEXT_SCREEN_LEFT] = TieCockpitScreen_Find("left_text_box");
	screens->src_text_screens[TIE_TEXT_SCREEN_RIGHT] = TieCockpitScreen_Find("right_text_box");
	if (screens->src_laser_recharge < 0 || screens->src_shield_recharge < 0 || screens->src_engine_power < 0 ||
		screens->src_beam_recharge < 0 || screens->src_shields < 0 || screens->src_beam_level < 0 ||
		screens->src_throttle_bar < 0 || screens->src_dual_lasers_left < 0 || screens->src_dual_lasers_right < 0 ||
		screens->src_quad_lasers_left < 0 || screens->src_quad_lasers_right < 0 || screens->src_six_lasers_left < 0 ||
		screens->src_six_lasers_right < 0 || screens->src_shields_front < 0 || screens->src_shields_back < 0 ||
		screens->src_autosize_missiles_left < 0 || screens->src_autosize_missiles_right < 0 ||
		screens->src_single_laser < 0 || screens->src_autosize_name < 0 || screens->src_autosize_missiles < 0 ||
		screens->src_autosize_speed < 0 || screens->src_autosize_time < 0 || screens->src_targeting_computer < 0 ||
		screens->src_text_screens[TIE_TEXT_SCREEN_LEFT] < 0 || screens->src_text_screens[TIE_TEXT_SCREEN_RIGHT] < 0) {
		Aeron_LogWarn("tie.cockpit3d", "the screen source names changed; the instruments stay blank");
		return false;
	}
	if (!LoadPictures(screens, cmd)) {
		Aeron_LogWarn("tie.cockpit3d",
					  "cannot load cockpits/hud from the Remastered folder (import it again); the instruments stay blank");
		return false;
	}
	if (!LoadFont(screens, cmd)) {
		Aeron_LogWarn("tie.cockpit3d", "cannot load " FONT_FILE "; the instruments stay blank");
		return false;
	}
	if (!FindPicture(screens, HUD_GROUP, LASER_SEGMENT))
		Aeron_LogWarn("tie.cockpit3d", "the Remastered folder has no laser bar picture (import it again); the bars stay blank");
	if (!FindPicture(screens, HUD_GROUP, PANEL_LEFT_SCOPE))
		Aeron_LogWarn("tie.cockpit3d",
					  "the Remastered folder has no HUD panels (import it again); the view without a cockpit has none");
	screens->ready = true;
	return true;
}

/* ---- Drawing -------------------------------------------------------------------------------------------------- */

bool TieCockpitScreens_GetPicture(const TieCockpitScreens* screens, int group, int id, AeronTexture** texture,
								  float uv[4]) {
	if (!screens || !screens->ready)
		return false;
	const Picture* p = FindPicture(screens, group, id);
	if (!p)
		return false;
	*texture = screens->texture;
	uv[0] = ((float)p->x + 0.5f) / (float)screens->texture_w;
	uv[1] = ((float)p->y + 0.5f) / (float)screens->texture_h;
	uv[2] = ((float)(p->x + p->w) - 0.5f) / (float)screens->texture_w;
	uv[3] = ((float)(p->y + p->h) - 0.5f) / (float)screens->texture_h;
	return true;
}

/* Draws a picture of the HUD where hud_fixed.c emits it: `classic_x`, `classic_y` (from the bottom, as
 * fixed_emit takes it) is its centre; `classic_size` is its side, or 0 for its own size. `argb` is the colour
 * that multiplies it (hud_fixed.c:1378-1381: sRGB to linear, premultiplied by alpha). */
static void DrawHudPicture(const TieCockpitScreens* screens, AeronDrawList2D* list, int cell, int group, int id,
						   float classic_x, float classic_y, float classic_size, uint32_t argb) {
	const Picture* p = FindPicture(screens, group, id);
	if (!p)
		return;
	const Cell* c = &screens->cells[cell];
	const float w = classic_size > 0.0f ? classic_size : (float)p->w;
	const float h = classic_size > 0.0f ? classic_size : (float)p->h;
	/* The image's pixel of the classic point: the image's centre is the anchor. */
	const float image_x = c->image_w * 0.5f + (classic_x - c->anchor_x);
	const float image_y = c->image_h * 0.5f + (c->anchor_y - classic_y);
	const float a = (float)((argb >> 24) & 255u) / 255.0f;
	float r, g, b;
	TieScene2dSrgb_PalToLinearRgb(argb, &r, &g, &b);
	AeronDrawList2DSprite sprite = { 0 };
	sprite.texture = screens->texture;
	/* Half a texel in from the edge, so the linear filter never reads the neighbouring picture. */
	sprite.src_u0 = ((float)p->x + 0.5f) / (float)screens->texture_w;
	sprite.src_v0 = ((float)p->y + 0.5f) / (float)screens->texture_h;
	sprite.src_u1 = ((float)(p->x + p->w) - 0.5f) / (float)screens->texture_w;
	sprite.src_v1 = ((float)(p->y + p->h) - 0.5f) / (float)screens->texture_h;
	sprite.dst_w = w * c->scale;
	sprite.dst_h = h * c->scale;
	sprite.dst_x = c->origin_x + image_x * c->scale - sprite.dst_w * 0.5f;
	sprite.dst_y = c->origin_y + image_y * c->scale - sprite.dst_h * 0.5f;
	sprite.tint[0] = r * a;
	sprite.tint[1] = g * a;
	sprite.tint[2] = b * a;
	sprite.tint[3] = a;
	sprite.blend = AERON_BLIT2D_BLEND_PMA;
	sprite.filter = AERON_BLIT2D_FILTER_LINEAR;
	sprite.scissor = c->area;
	AeronDrawList_AddSprite(list, &sprite);
}

/* Power marks and the reserve of power (hud_fixed.c:267-313). TIE's values are the same ones as XWA's: laser, shield
 * and beam power 0..4, neutral 2, with the same masks (panel_updatepower, panel.c:1868-1890). */
static void DrawPower(const TieCockpitScreens* screens, AeronDrawList2D* list, const TieHudState* hud) {
	static const uint32_t kLaserGreen = 0xff00fc0fu, kShieldYellow = 0xffffff00u, kBeamPurple = 0xffc600d7u,
						  kWhite = 0xffffffffu;
	const int laser_power = hud->laser_power > 4 ? 4 : hud->laser_power;
	const int shield_power = hud->shield_power > 4 ? 4 : hud->shield_power;
	const int beam_power = hud->beam_power > 4 ? 4 : hud->beam_power;
	if (hud->working_subsystems & 0x200u)
		for (int i = 0; i < laser_power; ++i)
			DrawHudPicture(screens, list, CELL_LEFT_POWER, HUD_GROUP, 1200, 3.0f, 442.0f + (float)i * 10.0f, 0.0f,
						   kLaserGreen);
	if ((hud->working_subsystems & 0x800u) && (hud->subsystem_active & 1u))
		for (int i = 0; i < shield_power; ++i)
			DrawHudPicture(screens, list, CELL_LEFT_POWER, HUD_GROUP, 1200, 3.0f, 397.0f + (float)i * 10.0f, 0.0f,
						   kShieldYellow);
	if (!(hud->working_subsystems & 0x400u))
		return;
	/* XWA picks the reserve's picture by whether the beam is installed (hud_fixed.c:293-309); TIE's balance counts
	 * the beam when it is on (subsystem_active & 0x100, panel.c:1885-1910). */
	const bool has_beam = (hud->subsystem_active & 0x100u) != 0;
	if (has_beam && (hud->working_subsystems & 0x1000u))
		for (int i = 0; i < beam_power; ++i)
			DrawHudPicture(screens, list, CELL_RIGHT_POWER, HUD_GROUP, 1200, 637.0f, 397.0f + (float)i * 10.0f,
						   0.0f, kBeamPurple);
	/* The reserve is what TIE's balance gauge shows (panel_updatepower: 8 - laser, plus 2 - shield and 2 - beam
	 * for the systems that are on). */
	int reserve = 8 - laser_power;
	if (hud->subsystem_active & 1u)
		reserve += 2 - shield_power;
	if (hud->subsystem_active & 0x100u)
		reserve += 2 - beam_power;
	if (reserve < 0)
		reserve = 0;
	if (reserve > 12)
		reserve = 12;
	for (int i = 0; i < reserve; ++i) {
		if (has_beam)
			DrawHudPicture(screens, list, CELL_RIGHT_POWER, HUD_GROUP, 1400, 637.0f,
						   (float)(int)(438.0 + i * 3.33), 0.0f, kWhite);
		else
			DrawHudPicture(screens, list, CELL_RIGHT_POWER, HUD_GROUP, 1300, 637.0f, 439.0f + (float)i * 5.0f,
						   0.0f, kWhite);
	}
}

/* The hull outline and the shield segments (hud_fixed.c:491-556). */
static void DrawShields(const TieCockpitScreens* screens, AeronDrawList2D* list, const TieHudState* hud,
						int hull_icon) {
	static const uint32_t kHull[4] = { 0xffff0000u, 0xffffff00u, 0xff00ff00u, 0xffffffffu };
	static const uint32_t kSegment[11] = { 0xff000000u, 0xff700000u, 0xffc00d0du, 0xffff1111u,
										   0xff888900u, 0xffc9b400u, 0xffffe603u, 0xff007c00u,
										   0xff00b80au, 0xff00f40du, 0xffffffffu };
	/* The colour by thirds of the hull, white while the shields overload (the hull lever's 3, panel.c:1702-1710). */
	int color_index = 2;
	if (hud->shield_overload)
		color_index = 3;
	else if (hud->hull_max / 3 > 0) {
		int level = hud->hull_damage / (hud->hull_max / 3);
		level = level < 0 ? 0 : level > 2 ? 2 : level;
		color_index = 2 - level;
	}
	/* hud_fixed.c:513-516: a craft whose shield generator is off does not show its outline. */
	const bool shield_off = (hud->subsystem_active & 1u) && !(hud->working_subsystems & 0x20u);
	if (hull_icon > 0 && !shield_off)
		DrawHudPicture(screens, list, CELL_SHIELDS, HULL_GROUP, hull_icon, 43.0f, 340.0f, HULL_CLASSIC_SIZE,
					   kHull[color_index]);
	if (!(hud->working_subsystems & 0x20u))
		return;
	const uint8_t* leds = hud->shield_leds; /* front lower, front upper, rear lower, rear upper */
	if (leds[1])
		DrawHudPicture(screens, list, CELL_SHIELDS, HUD_GROUP, 4100, 44.0f, 355.0f, 0.0f, kSegment[leds[1] > 10 ? 10 : leds[1]]);
	if (leds[0])
		DrawHudPicture(screens, list, CELL_SHIELDS, HUD_GROUP, 3900, 44.0f, 353.0f, 0.0f, kSegment[leds[0] > 10 ? 10 : leds[0]]);
	if (leds[3])
		DrawHudPicture(screens, list, CELL_SHIELDS, HUD_GROUP, 4200, 44.0f, 323.0f, 0.0f, kSegment[leds[3] > 10 ? 10 : leds[3]]);
	if (leds[2])
		DrawHudPicture(screens, list, CELL_SHIELDS, HUD_GROUP, 4000, 44.0f, 325.0f, 0.0f, kSegment[leds[2] > 10 ? 10 : leds[2]]);
}

/* The beam icon and its nine charge segments (hud_fixed.c:557-589), by TIE's own charge levels (panel_updatebeam). */
static void DrawBeam(const TieCockpitScreens* screens, AeronDrawList2D* list, const TieHudState* hud) {
	if (!(hud->working_subsystems & 0x10u))
		return;
	DrawHudPicture(screens, list, CELL_BEAM, HUD_GROUP, 2900, 597.0f, 339.0f, 0.0f,
				   hud->beam_firing ? 0xffff0000u : 0xff730000u);
	static const int kOffsets[8] = { 3, 4, 2, 3, 5, 5, 6, 7 };
	float y = 317.0f;
	for (int segment = 0; segment < 9; ++segment) {
		const int level = hud->beam_arc_levels[segment];
		if (level > 0) {
			const uint32_t color = level == 1 ? 0xff2e13c3u : level == 2 ? 0xff557fd7u : 0xff6fb1dbu;
			DrawHudPicture(screens, list, CELL_BEAM, HUD_GROUP, 3000 + segment * 100, 597.0f, y, 0.0f, color);
		}
		if (segment < 8)
			y += (float)kOffsets[segment];
	}
}

/* The charge bar of one gun (hud_fixed.c:419-475): `x` is the bar's place and `y` its line, `high` and `low` the colours
 * of a strong and of a weak charge. TIE's charge is the same number as XWA's, 0..127 with the strong shot from 64 up. */
static void DrawChargeBar(const TieCockpitScreens* screens, AeronDrawList2D* list, int charge, float x, float y,
						  uint32_t high, uint32_t low) {
	enum { HIGH_CHARGE = 64, SEGMENTS = 6 };
	if (charge <= 0)
		return;
	++charge;
	const bool strong = charge > HIGH_CHARGE;
	int filled = (strong ? charge - HIGH_CHARGE : charge) / 10;
	filled = filled < 1 ? 1 : filled > SEGMENTS ? SEGMENTS : filled;
	/* A strong charge fills over a full bar of the weak one. */
	const int drawn = strong ? SEGMENTS : filled;
	/* 15, not the picture's 16 pixels: DrawHudPicture leaves out half a texel on each side, and the lit parts of the
	 * segments, 10 pixels wide, must meet at the 10 pixel step. */
	for (int i = 0; i < drawn; ++i)
		DrawHudPicture(screens, list, CELL_LASERS, HUD_GROUP, LASER_SEGMENT, x - 24.0f + (float)i * 10.0f, y, 15.0f,
					   strong && i < filled ? high : low);
}

static int GunCount(const TieHudState* hud) {
	return hud->weapon_group_cnt < TIE_MAX_WEAPON_GROUPS ? hud->weapon_group_cnt : TIE_MAX_WEAPON_GROUPS;
}

/* The place of a gun's charge bar, where hud_fixed.c:326-417 puts it: the left guns' on the left and the right ones' on
 * the right, and a single one's in the middle; two lasers on one line, four on two, with the upper guns' on top; the ion
 * cannons' line above the lasers'. */
static void ChargeBarPlace(const TieHudState* hud, int gun, float* x, float* y) {
	int lasers = 0;
	for (int g = 0; g < GunCount(hud); ++g)
		lasers += !hud->laser_is_ion[g];
	const bool ion = hud->laser_is_ion[gun] != 0;
	const float side_x = TieCockpitCommon_LaserIsRight(hud, gun) ? 358.0f : 284.0f;
	*x = lasers == 1 && !ion ? 320.0f : side_x;
	if (ion)
		*y = lasers == 4 ? 140.0f : 133.0f;
	else
		*y = lasers == 4 && TieCockpitCommon_LaserIsUpper(hud, gun) ? 133.0f : 126.0f;
}

/* The charge bars of the guns. */
static void DrawLasers(const TieCockpitScreens* screens, AeronDrawList2D* list, const TieHudState* hud) {
	/* EnergyBarColorLaserHigh, LaserLow, IonHigh and IonLow of TFTC-C's FlightModels ini files. */
	static const uint32_t kLaserHigh = 0xff00ff00u, kLaserLow = 0xff009e00u;
	static const uint32_t kIonHigh = 0xff5034fcu, kIonLow = 0xff3b29adu;
	/* The masks are XWA's too. */
	if (!(hud->working_subsystems & 2u) || !(hud->working_subsystems & 4u) || !(hud->status_flags & 0x10u))
		return;
	for (int g = 0; g < GunCount(hud); ++g) {
		const bool ion = hud->laser_is_ion[g] != 0;
		float x, y;
		ChargeBarPlace(hud, g, &x, &y);
		DrawChargeBar(screens, list, (int8_t)hud->laser_charge[g], x, y, ion ? kIonHigh : kLaserHigh,
					  ion ? kIonLow : kLaserLow);
	}
}

/* Sets a source to a rectangle of the atlas in pixels: x0, y0, x1, y1. */
static void SetPixelSource(AeronSceneScreenFrame* frame, int source, const float rect[4]) {
	if (source < 0 || source >= AERON_GLTF_SCREEN_MAX_SOURCES)
		return;
	frame->valid[source >> 5] |= 1u << (source & 31);
	frame->source[source][0] = rect[0] / (float)TIE_COCKPIT_SCREENS_ATLAS_W;
	frame->source[source][1] = rect[1] / (float)TIE_COCKPIT_SCREENS_ATLAS_H;
	frame->source[source][2] = rect[2] / (float)TIE_COCKPIT_SCREENS_ATLAS_W;
	frame->source[source][3] = rect[3] / (float)TIE_COCKPIT_SCREENS_ATLAS_H;
}

static void SetSource(AeronSceneScreenFrame* frame, int source, const SourceRect* rect) {
	if (source < 0 || source >= AERON_GLTF_SCREEN_MAX_SOURCES)
		return;
	const Cell* c = &kCells[rect->cell];
	frame->valid[source >> 5] |= 1u << (source & 31);
	frame->source[source][0] = (c->origin_x + rect->x0 * CELL_SCALE) / (float)TIE_COCKPIT_SCREENS_ATLAS_W;
	frame->source[source][1] = (c->origin_y + rect->y0 * CELL_SCALE) / (float)TIE_COCKPIT_SCREENS_ATLAS_H;
	frame->source[source][2] = (c->origin_x + rect->x1 * CELL_SCALE) / (float)TIE_COCKPIT_SCREENS_ATLAS_W;
	frame->source[source][3] = (c->origin_y + rect->y1 * CELL_SCALE) / (float)TIE_COCKPIT_SCREENS_ATLAS_H;
}

static bool Wants(uint64_t want, int source) {
	return source >= 0 && (want >> source) & 1u;
}

/* Gives the screen its rectangle when the model has a screen that shows it. */
static void SetWantedSource(AeronSceneScreenFrame* frame, uint64_t want, int source, const SourceRect* rect) {
	if (Wants(want, source))
		SetSource(frame, source, rect);
}

void TieCockpitScreens_RecordGraphics(TieCockpitScreens* screens, AeronDrawList2D* list,
									  const TieSnapshot* snap, uint64_t want, AeronSceneScreenFrame* frame) {
	if (!screens || !screens->ready || !list || !snap || !frame)
		return;
	const TieHudState* hud = &snap->hud;
	const bool power = Wants(want, screens->src_laser_recharge) || Wants(want, screens->src_shield_recharge) ||
					   Wants(want, screens->src_engine_power) || Wants(want, screens->src_beam_recharge);
	const bool shields = Wants(want, screens->src_shields) || Wants(want, screens->src_throttle_bar);
	if (power)
		DrawPower(screens, list, hud);
	if (shields)
		DrawShields(screens, list, hud, TieFlightCockpit3d_HullIcon(snap));
	if (Wants(want, screens->src_beam_level))
		DrawBeam(screens, list, hud);
	if (Wants(want, screens->src_dual_lasers_left) || Wants(want, screens->src_dual_lasers_right) ||
		Wants(want, screens->src_quad_lasers_left) || Wants(want, screens->src_quad_lasers_right) ||
		Wants(want, screens->src_six_lasers_left) || Wants(want, screens->src_six_lasers_right) ||
		Wants(want, screens->src_single_laser))
		DrawLasers(screens, list, hud);

	SetWantedSource(frame, want, screens->src_laser_recharge, &kLaserRecharge);
	SetWantedSource(frame, want, screens->src_shield_recharge, &kShieldRecharge);
	SetWantedSource(frame, want, screens->src_engine_power, &kEnginePower);
	SetWantedSource(frame, want, screens->src_beam_recharge, &kBeamRecharge);
	SetWantedSource(frame, want, screens->src_shields, &kShields);
	SetWantedSource(frame, want, screens->src_beam_level, &kBeamLevel);
	SetWantedSource(frame, want, screens->src_dual_lasers_left, &kDualLasersLeft);
	SetWantedSource(frame, want, screens->src_dual_lasers_right, &kDualLasersRight);
	SetWantedSource(frame, want, screens->src_quad_lasers_left, &kQuadLasersLeft);
	SetWantedSource(frame, want, screens->src_quad_lasers_right, &kQuadLasersRight);
	SetWantedSource(frame, want, screens->src_six_lasers_left, &kSixLasersLeft);
	SetWantedSource(frame, want, screens->src_six_lasers_right, &kSixLasersRight);
	SetWantedSource(frame, want, screens->src_single_laser, &kSingleLaser);
	SetWantedSource(frame, want, screens->src_shields_front, &kShieldsFront);
	SetWantedSource(frame, want, screens->src_shields_back, &kShieldsBack);
	if (Wants(want, screens->src_targeting_computer)) {
		float rect[4];
		TieTargetScreen_RecordGraphics(screens->target_screen, list, snap, &kTieTargetScreenCell);
		TieTargetScreen_SourceRect(rect);
		SetPixelSource(frame, screens->src_targeting_computer, rect);
	}
	for (int side = 0; side < TIE_TEXT_SCREEN_COUNT; ++side)
		if (Wants(want, screens->src_text_screens[side]))
			TieTextScreens_RecordBackground(screens->text_screens, (TieTextScreenSide)side, list);
	/* The bar is drawn by the scene from bar_level; it needs a rectangle in the shield image, the one that
	 * OpenXWA gives it (THROTTLE_BAR_SRC). CraftData.throttleSpeed is 0..65535 (dynamic_cockpit.c:612). */
	if (Wants(want, screens->src_throttle_bar)) {
		SetSource(frame, screens->src_throttle_bar, &kThrottleBar);
		/* TIE shows the throttle doubled while the slam is off, so that its maximum still reads 100
		 * (panel_updatethrottle, panel.c:1824-1827); the bar follows the readout. */
		const float level = (float)hud->throttle_speed * (hud->slam_active ? 1.0f : 2.0f) / 65535.0f;
		frame->bar_level = level > 1.0f ? 1.0f : level;
		frame->flags |= AERON_SCENE_SCREEN_BAR_VISIBLE;
	}
}

/* Draws `text` (digits, ':' and spaces) in white on a text cell and gives the box of its glyph cells, a glyph's advance
 * wide and a line high, the way OpenXWA's AUTOSIZE sources are the union of the glyph cells of the pane (dc_visit_glyph,
 * hud_text.c:903-908). Spaces take part in the layout but not in the box. OpenXWA paints all of these texts in one
 * colour, palette 0x43 (hud.c:9338), which shows white on the screens. */
static bool DrawText(const TieCockpitScreens* screens, AeronDrawList2D* list, int cell_index, const char* text,
					 float box[4]) {
	const AeronFontAtlas* font = &screens->font;
	const float cell_x = (float)(TEXT_CELL_X + cell_index / TEXT_CELL_ROWS * TEXT_CELL_W);
	const float cell_y = (float)(cell_index % TEXT_CELL_ROWS * TEXT_CELL_H);
	const float line_top = cell_y + TEXT_MARGIN;
	const float baseline = line_top + (float)font->baseline;
	float pen = cell_x + TEXT_MARGIN;
	bool any = false;
	for (const char* c = text; *c; ++c) {
		const int index = (int)(unsigned char)*c - (int)font->first_char;
		if (*c == ' ') {
			/* A digit's room, so that the digits stay in place when a number gets shorter. */
			pen += (float)font->glyphs[0].advance;
			continue;
		}
		if (index < 0 || index >= (int)font->num_chars)
			continue;
		const AeronFontGlyph* g = &font->glyphs[index];
		if (g->atlas_w > 0 && g->atlas_h > 0) {
			AeronDrawList2DSprite sprite = { 0 };
			sprite.texture = font->texture;
			sprite.src_u0 = (float)g->atlas_x / (float)font->atlas_w;
			sprite.src_v0 = (float)g->atlas_y / (float)font->atlas_h;
			sprite.src_u1 = (float)(g->atlas_x + g->atlas_w) / (float)font->atlas_w;
			sprite.src_v1 = (float)(g->atlas_y + g->atlas_h) / (float)font->atlas_h;
			sprite.dst_x = pen + (float)g->offset_x;
			sprite.dst_y = baseline + (float)g->offset_y;
			sprite.dst_w = (float)g->atlas_w;
			sprite.dst_h = (float)g->atlas_h;
			sprite.tint[0] = sprite.tint[1] = sprite.tint[2] = sprite.tint[3] = 1.0f;
			sprite.blend = AERON_BLIT2D_BLEND_PMA;
			sprite.filter = AERON_BLIT2D_FILTER_LINEAR;
			sprite.scissor = (AeronRectI) { (int)cell_x, (int)cell_y, TEXT_CELL_W, TEXT_CELL_H };
			AeronDrawList_AddSprite(list, &sprite);
		}
		const float x1 = pen + (float)g->advance, y1 = line_top + (float)font->cell_h;
		if (!any) {
			box[0] = pen;
			box[1] = line_top;
			box[2] = x1;
			box[3] = y1;
			any = true;
		} else {
			box[0] = fminf(box[0], pen);
			box[1] = fminf(box[1], line_top);
			box[2] = fmaxf(box[2], x1);
			box[3] = fmaxf(box[3], y1);
		}
		pen += (float)g->advance;
	}
	return any;
}

/* Adds `box` to the box of a text cell, which only grows. */
static void GrowTextBox(TieCockpitScreens* screens, int cell, const float box[4]) {
	float* grown = screens->text_box[cell];
	if (!screens->text_box_valid[cell]) {
		memcpy(grown, box, 4 * sizeof *box);
		screens->text_box_valid[cell] = true;
	}
	for (int i = 0; i < 2; ++i) {
		grown[i] = fminf(grown[i], box[i]);
		grown[i + 2] = fmaxf(grown[i + 2], box[i + 2]);
	}
}

/* Draws a text cell and gives the screen the cell's box. */
static void DrawTextSource(TieCockpitScreens* screens, AeronDrawList2D* list, AeronSceneScreenFrame* frame, int source,
						   int cell, const char* text) {
	float box[4];
	if (!DrawText(screens, list, cell, text, box))
		return;
	GrowTextBox(screens, cell, box);
	SetPixelSource(frame, source, screens->text_box[cell]);
}

/* The game's text colour of the name, the numbers and their labels. */
#define COLOR_TEXT 0x43

static TieScreenTextOutput SmallCell(AeronDrawList2D* list, const TieSnapshot* snap, int cell) {
	const int cell_x = TEXT_CELL_X + cell * SMALL_CELL_W;
	const TieScreenTextOutput out = {
		.list = list,
		.snap = snap,
		.x = (float)cell_x + TEXT_MARGIN,
		.y = (float)SMALL_CELL_Y + TEXT_MARGIN,
		.area = { cell_x, SMALL_CELL_Y, SMALL_CELL_W, SMALL_CELL_H },
	};
	return out;
}

/* Adds a text of a small cell, from `x` to `end` in text pane pixels, to the cell's box. */
static void GrowSmallBox(TieCockpitScreens* screens, const TieScreenTextOutput* out, int cell, int x, int end) {
	const float scale = TIE_SCREEN_TEXT_IMAGE_SCALE / TIE_SCREEN_TEXT_PANE_SCALE;
	const float limit = (float)(out->area.x + out->area.width);
	const float box[4] = { out->x + (float)x * scale, out->y, fminf(out->x + (float)end * scale, limit),
						   out->y + (float)screens->small_font.atlas.cell_h };
	if (end > x)
		GrowTextBox(screens, TEXT_CELLS + cell, box);
}

static int DrawSmallText(const TieCockpitScreens* screens, const TieScreenTextOutput* out, int x, const char* text) {
	return TieScreenText_Draw(out, &screens->small_font, x, 0, text, TieCockpitText_RemapColor(COLOR_TEXT));
}

static void SetSmallSource(const TieCockpitScreens* screens, AeronSceneScreenFrame* frame, int source, int cell) {
	if (screens->text_box_valid[TEXT_CELLS + cell])
		SetPixelSource(frame, source, screens->text_box[TEXT_CELLS + cell]);
}

/* What is left in the launchers of every bank on one line, "20:20 20:20" (hud.c:12150-12290). A number has the room of
 * two digits and starts at its first one. One bank has a space around the colon; between two there is the room of a
 * dash. Gives where the text starts and ends. */
static void DrawAllMissiles(const TieCockpitScreens* screens, const TieScreenTextOutput* out, int* start, int* end) {
	const TieHudState* hud = &out->snap->hud;
	const TieScreenFont* font = &screens->small_font;
	const int digit = TieScreenText_Advance(font, '0');
	const int banks = hud->missile_bank_count < 2 ? hud->missile_bank_count : 2;
	const int space = banks == 1 ? TieScreenText_Advance(font, ' ') : 0;
	*start = banks == 0 || hud->missile_ammo[0] < 10 ? digit : 0;
	*end = 2 * digit;
	if (banks == 0)
		DrawSmallText(screens, out, digit, "0");
	int x = 0;
	for (int launcher = 0; launcher < banks * 2; ++launcher) {
		const unsigned left = hud->missile_ammo[launcher];
		char text[8];
		snprintf(text, sizeof text, "%u", left);
		*end = DrawSmallText(screens, out, left < 10 ? x + digit : x, text);
		x += 2 * digit;
		if (launcher % 2 == 0)
			x = DrawSmallText(screens, out, x + space, ":") + space;
		else
			x += TieScreenText_Advance(font, '-');
	}
}

/* The percentages of the front and the rear shield, right aligned in the panes that OpenXWA has for them in the shield
 * image (Hud_UpdateShieldPercentLabels, hud.c). Blank without a shield generator, or while it is broken. */
static void DrawShieldPercents(const TieCockpitScreens* screens, AeronDrawList2D* list, const TieSnapshot* snap) {
	enum { PANE_X = 10, PANE_W = 43, FRONT_Y = 131, BACK_Y = 257 };
	const TieHudState* hud = &snap->hud;
	if (!(hud->installed_subsystems & 0x800u) || !(hud->working_subsystems & 0x20u) || !screens->small_font.size)
		return;
	const Cell* c = &screens->cells[CELL_SHIELDS];
	/* The panes count from the HUD's top left corner. */
	const TieScreenTextOutput out = {
		.list = list,
		.snap = snap,
		.x = c->origin_x + (c->image_w * 0.5f - c->anchor_x) * c->scale,
		.y = c->origin_y + (c->image_h * 0.5f - (480.0f - c->anchor_y)) * c->scale,
		.area = c->area,
		.zoom = c->scale / TIE_SCREEN_TEXT_IMAGE_SCALE,
	};
	for (int half = 0; half < 2; ++half) {
		char text[8];
		snprintf(text, sizeof text, "%u%%", (unsigned)hud->shield_percent[half]);
		TieScreenText_Draw(&out, &screens->small_font,
						   PANE_X + PANE_W - TieScreenText_Width(&screens->small_font, text), half ? BACK_Y : FRONT_Y,
						   text, TieCockpitText_RemapColor(COLOR_TEXT));
	}
}

void TieCockpitScreens_DrawReticleText(const TieCockpitScreens* screens, AeronDrawList2D* list, const TieSnapshot* snap,
									   float cx, float cy, float unit, int x, int y, const char* text, uint8_t color) {
	if (!screens || !screens->ready || !screens->small_font.size)
		return;
	const TieScreenTextOutput out = {
		.list = list,
		.snap = snap,
		.x = cx,
		.y = cy,
		.zoom = unit / TIE_SCREEN_TEXT_IMAGE_SCALE,
	};
	TieScreenText_Draw(&out, &screens->small_font, x, y, text, TieCockpitText_RemapColor(color));
}

void TieCockpitScreens_RecordText(TieCockpitScreens* screens, AeronDrawList2D* list, const TieSnapshot* snap,
								  uint64_t want, AeronSceneScreenFrame* frame) {
	if (!screens || !screens->ready || !list || !snap || !frame)
		return;
	const TieHudState* hud = &snap->hud;
	float box[4];
	char text[8];
	const int craft = TieFlightCockpit3d_HullIcon(snap);
	if (screens->text_box_craft != craft) {
		memset(screens->text_box_valid, 0, sizeof screens->text_box_valid);
		screens->text_box_craft = craft;
	}
	if (Wants(want, screens->src_targeting_computer))
		TieTargetScreen_RecordText(screens->target_screen, list, snap, &kTieTargetScreenCell);
	for (int side = 0; side < TIE_TEXT_SCREEN_COUNT; ++side) {
		const int source = screens->src_text_screens[side];
		if (!Wants(want, source))
			continue;
		TieTextScreens_Record(screens->text_screens, (TieTextScreenSide)side, list, snap);
		TieTextScreens_SourceRect((TieTextScreenSide)side, box);
		SetPixelSource(frame, source, box);
	}
	if (Wants(want, screens->src_shields_front) || Wants(want, screens->src_shields_back))
		DrawShieldPercents(screens, list, snap);
	/* The speed, as TIE shows it (panel_updatespeed, a percentage). */
	const TieHudInstrument* speed = &hud->instruments[TIE_HUDI_SPEED_DIGITS];
	if (Wants(want, screens->src_autosize_speed) && TieCockpitCommon_InstrumentActive(speed) && speed->value >= 0) {
		snprintf(text, sizeof text, "%3u", (unsigned)(uint16_t)speed->value);
		DrawTextSource(screens, list, frame, screens->src_autosize_speed, TEXT_SPEED, text);
	}
	/* The mission clock (panel_updateclock), "MM:SS". */
	const TieHudInstrument* clock = &hud->instruments[TIE_HUDI_CLOCK_DIGITS];
	if (Wants(want, screens->src_autosize_time) && TieCockpitCommon_InstrumentActive(clock) &&
		hud->mission_clock_text[0])
		DrawTextSource(screens, list, frame, screens->src_autosize_time, TEXT_CLOCK, hud->mission_clock_text);
	/* The warheads left in the first bank's two launchers. Without warheads there is a single 0, which OpenXWA shows on
	 * the left screen (hud.c:12150-12215). */
	if (Wants(want, screens->src_autosize_missiles_left)) {
		snprintf(text, sizeof text, "%2u", hud->missile_bank_count ? (unsigned)hud->missile_ammo[0] : 0u);
		DrawTextSource(screens, list, frame, screens->src_autosize_missiles_left, TEXT_MISSILES_LEFT, text);
	}
	if (Wants(want, screens->src_autosize_missiles_right) && hud->missile_bank_count) {
		snprintf(text, sizeof text, "%2u", (unsigned)hud->missile_ammo[1]);
		DrawTextSource(screens, list, frame, screens->src_autosize_missiles_right, TEXT_MISSILES_RIGHT, text);
	}
	if (!screens->small_font.size)
		return;
	if (Wants(want, screens->src_autosize_missiles)) {
		const TieScreenTextOutput out = SmallCell(list, snap, SMALL_MISSILES);
		int start, end;
		DrawAllMissiles(screens, &out, &start, &end);
		GrowSmallBox(screens, &out, SMALL_MISSILES, start, end);
		SetSmallSource(screens, frame, screens->src_autosize_missiles, SMALL_MISSILES);
	}
	if (Wants(want, screens->src_autosize_name)) {
		const TieScreenTextOutput out = SmallCell(list, snap, SMALL_NAME);
		GrowSmallBox(screens, &out, SMALL_NAME, 0, DrawSmallText(screens, &out, 0, hud->player_name));
		SetSmallSource(screens, frame, screens->src_autosize_name, SMALL_NAME);
	}
}

/* ---- The view without a cockpit ------------------------------------------------------------------------------- */

/* The panels, all in the same colour: the instruments are drawn on them. */
static void DrawPanels(const TieCockpitScreens* screens, AeronDrawList2D* list, const TieHudState* hud) {
	/* As DrawPower tells whether there is a beam (hud_fixed.c:219). */
	const int right_scope = hud->subsystem_active & 0x100u ? PANEL_RIGHT_SCOPE_BEAM : PANEL_RIGHT_SCOPE;
	DrawHudPicture(screens, list, CELL_TOP, HUD_GROUP, PANEL_TOP_LEFT, 206.0f, 464.0f, 0.0f, PANEL_COLOR);
	DrawHudPicture(screens, list, CELL_TOP, HUD_GROUP, PANEL_TOP_RIGHT, 434.0f, 464.0f, 0.0f, PANEL_COLOR);
	/* The place that OpenXWA's importer gives it for TFTC (xwau_craft.c:1775-1783). */
	if (!hud->training.active)
		DrawHudPicture(screens, list, CELL_TOP, HUD_GROUP, PANEL_WARHEADS, 320.0f - 48.0f / 1.44f,
					   480.0f - 16.0f / 1.44f, 0.0f, 0xffffffffu);
	DrawHudPicture(screens, list, CELL_LEFT_POWER, HUD_GROUP, PANEL_LEFT_SCOPE, 55.0f, 433.0f, 0.0f, PANEL_COLOR);
	DrawHudPicture(screens, list, CELL_RIGHT_POWER, HUD_GROUP, right_scope, 585.0f, 433.0f, 0.0f, PANEL_COLOR);
	DrawHudPicture(screens, list, CELL_SHIELDS, HUD_GROUP, PANEL_SHIELDS, 38.0f, 338.0f, 0.0f, PANEL_COLOR);
	if (hud->installed_subsystems & 0x10u)
		DrawHudPicture(screens, list, CELL_BEAM, HUD_GROUP, PANEL_BEAM, 602.0f, 338.0f, 0.0f, PANEL_COLOR);
	DrawHudPicture(screens, list, CELL_LASERS, HUD_GROUP, PANEL_TARGET, 320.0f, 62.0f, 0.0f, PANEL_COLOR);
	if (!(hud->installed_subsystems & 2u) || !(hud->installed_subsystems & 4u))
		return;
	for (int g = 0; g < GunCount(hud); ++g) {
		float x, y;
		ChargeBarPlace(hud, g, &x, &y);
		DrawHudPicture(screens, list, CELL_LASERS, HUD_GROUP, PANEL_LASER_BAR, x, y, 0.0f, PANEL_COLOR);
	}
}

/* A number with the room of three digits, aligned to the right. Returns the x after it. */
static int DrawThreeDigits(const TieCockpitScreens* screens, const TieScreenTextOutput* out, int x, int value) {
	char text[8];
	const int end = x + 3 * TieScreenText_Advance(&screens->small_font, '0');
	if (value < 0)
		return end; /* the game hasn't shown it yet */
	snprintf(text, sizeof text, "%d", value > 999 ? 999 : value);
	return DrawSmallText(screens, out, end - TieScreenText_Width(&screens->small_font, text), text);
}

/* The texts at the top (Hud_InitHUD for their places, Hud_UpdateHUDText for what they say): the speed over the throttle,
 * the warheads, the craft's name over the mission's clock. The labels are TFTC-C's (STRINGS.TXT). */
static void DrawTopTexts(const TieCockpitScreens* screens, AeronDrawList2D* list, const TieSnapshot* snap,
						 float centre_x, float unit) {
	enum { LEFT_X = -160, RIGHT_X = 100, UPPER_Y = 2, LOWER_Y = 11, ONE_BANK_X = -25, TWO_BANKS_X = -35 };
	const TieHudState* hud = &snap->hud;
	const TieScreenFont* font = &screens->small_font;
	TieScreenTextOutput out = {
		.list = list,
		.snap = snap,
		.x = centre_x + LEFT_X * unit,
		.y = UPPER_Y * unit,
		.zoom = unit / TIE_SCREEN_TEXT_IMAGE_SCALE,
	};
	/* The two values are in one column. The game stops updating them while the engines are broken. */
	if (hud->working_subsystems & 0x40u) {
		const int value_x = TieScreenText_Width(font, "Throttle ");
		DrawSmallText(screens, &out, 0, "Speed");
		DrawThreeDigits(screens, &out, value_x, hud->instruments[TIE_HUDI_SPEED_DIGITS].value);
		out.y = LOWER_Y * unit;
		DrawSmallText(screens, &out, 0, "Throttle");
		DrawSmallText(screens, &out,
					  DrawThreeDigits(screens, &out, value_x, hud->instruments[TIE_HUDI_THROTTLE_DIGITS].value), "%");
	}
	out.x = centre_x + RIGHT_X * unit;
	out.y = UPPER_Y * unit;
	DrawSmallText(screens, &out, 0, hud->player_name);
	out.y = LOWER_Y * unit;
	DrawSmallText(screens, &out, DrawSmallText(screens, &out, 0, "Time "), hud->mission_clock_text);
	/* A training course has no warheads. */
	if (hud->training.active)
		return;
	int start, end;
	out.x = centre_x + (hud->missile_bank_count >= 2 ? TWO_BANKS_X : ONE_BANK_X) * unit;
	DrawAllMissiles(screens, &out, &start, &end);
}

/* The letters of the four power gauges: lasers, shields, engines and beam, for the systems that the craft has
 * (Hud_UpdateLeftSubsystemLabels, Hud_UpdateRightSubsystemLabels). */
static void DrawPowerLetters(const TieCockpitScreens* screens, AeronDrawList2D* list, const TieSnapshot* snap,
							 float right_x, float unit) {
	static const struct {
		uint16_t system;
		bool right;
		float y;
		const char* text;
	} kLetters[4] = { { 0x10u, false, 6.0f, "L" }, { 1u, false, 80.0f, "S" }, { 0x40u, true, 6.0f, "E" }, { 0x100u, true, 80.0f, "B" } };
	enum { COLOR_LETTER = 0x42 };
	for (int i = 0; i < 4; ++i)
		if (snap->hud.subsystem_active & kLetters[i].system)
			TieCockpitScreens_DrawReticleText(screens, list, snap, kLetters[i].right ? right_x - 14.0f * unit : 9.0f * unit,
											  kLetters[i].y * unit, unit, 0, 0, kLetters[i].text, COLOR_LETTER);
}

void TieCockpitScreens_RecordHud(TieCockpitScreens* screens, AeronDrawList2D* list, const TieSnapshot* snap, int rt_w,
								 int rt_h, float unit) {
	if (!screens || !screens->ready || !list || !snap)
		return;
	/* The instruments keep their distance from the nearest corner, or from the middle of the edge (hud_layout.c). */
	for (int i = 0; i < CELL_COUNT; ++i) {
		Cell* c = &screens->hud_cells[i];
		*c = kCells[i];
		c->scale = unit;
		c->area = (AeronRectI) { 0 };
		const float x = c->anchor_x == 320.0f ? (float)rt_w * 0.5f
						: c->anchor_x < 320.0f ? c->anchor_x * unit
											   : (float)rt_w - (640.0f - c->anchor_x) * unit;
		const float y = c->anchor_y < 240.0f ? (float)rt_h - c->anchor_y * unit : (480.0f - c->anchor_y) * unit;
		c->origin_x = x - c->image_w * 0.5f * unit;
		c->origin_y = y - c->image_h * 0.5f * unit;
	}
	screens->cells = screens->hud_cells;
	DrawPanels(screens, list, &snap->hud);
	DrawPower(screens, list, &snap->hud);
	DrawShields(screens, list, &snap->hud, TieFlightCockpit3d_HullIcon(snap));
	DrawShieldPercents(screens, list, snap);
	DrawBeam(screens, list, &snap->hud);
	DrawLasers(screens, list, &snap->hud);
	if (screens->small_font.size) {
		DrawTopTexts(screens, list, snap, (float)rt_w * 0.5f, unit);
		DrawPowerLetters(screens, list, snap, (float)rt_w, unit);
	}
	/* The lasers' cell is the target display's image. */
	const Cell* target = &screens->hud_cells[CELL_LASERS];
	const TieTargetScreenPlace place = { target->origin_x, target->origin_y, unit, { 0 } };
	TieTargetScreen_RecordGraphics(screens->target_screen, list, snap, &place);
	TieTargetScreen_RecordText(screens->target_screen, list, snap, &place);
	screens->cells = kCells;
}
