#include "tie_runtime/snapshot/snapshot_brief_map.h"

#include "tie/shellext.h"

#include "tie_runtime/snapshot/capture_views.h"
#include "tie_runtime/snapshot/snapshot_internal.h"
#include "tie_runtime/timing/sim_clock.h"

#include <landru/fade.h>
#include <landru/pal.h>
#include <landru/timer.h>
#include <landru/view.h>

#include <limits.h>
#include <stdbool.h>
#include <string.h>

static TieBriefMapState s_map;
static uint64_t s_drawn_us; /* when the game drew the step `now` */
static int s_brightness;	/* of the palette in the last tick, while the screen fades in */
static bool s_brightens;	/* the fade is past its darkest point */

void TieBriefMapSnapshot_Reset(void) {
	memset(&s_map, 0, sizeof s_map);
	s_brightness = INT_MAX;
	s_brightens = false;
}

void TieBriefMapSnapshot_Begin(const Rect* area) {
	s_map.left = area->left;
	s_map.top = area->top;
	s_map.right = area->right;
	s_map.bottom = area->bottom;
	s_map.first_z = TieSnapshotBuilder_NextEmitZ();
}

/* Whether the HD map has something to draw between the two steps. */
static bool Moves(const TieBriefMapStep* before, const TieBriefMapStep* now) {
	enum { HIGHLIGHT_STEPS = 12 }; /* player_Draw_Map_Zoom draws the same from this one on */
	if (before->time == now->time)
		return false;
	bool moves = before->center_x != now->center_x || before->center_y != now->center_y ||
				 before->scale_x != now->scale_x || before->scale_y != now->scale_y;
	for (int i = 0; i < TIE_BRIEF_MAP_SLOTS; ++i)
		moves = moves || (before->targets[i].state >= 0 && before->targets[i].state < HIGHLIGHT_STEPS);
	return moves;
}

void TieBriefMapSnapshot_End(void) {
	s_map.before = s_map.now;
	TieRecoveredMap_ReadBriefMap(&s_map);
	/* Each step adds 1 to the script's time. After a jump, or while the map is stopped, there is nothing between the two
	 * steps. The first step puts the map in its first place, wherever it was before. */
	if (!s_map.active || s_map.before.time < 1 || s_map.now.time != s_map.before.time + 1)
		s_map.before = s_map.now;
	s_map.moves = Moves(&s_map.before, &s_map.now);
	s_map.progress = 0.0f;
	s_map.end_z = TieSnapshotBuilder_NextEmitZ();
	s_map.active = s_map.drawn = 1;
	s_drawn_us = TieSimClock_NowUs();
}

void TieBriefMapSnapshot_Copy(TieBriefMapState* out) {
	if (!s_map.active)
		return;
	/* Counted from the drawing of the step. The game's own frame timer starts before it, by the wait for the screen, and
	 * would stop the map at each step. */
	const uint64_t passed = TieSimClock_NowUs() - s_drawn_us, period = xtimer_Frame_Period_Us();
	s_map.progress = passed < period ? (float)passed / (float)period : 1.0f;
	*out = s_map;
	s_map.drawn = 0;
}

/* Whether the fade between two scenes runs: the new one has not taken its first step. */
static bool SceneOpens(const TieFadeState* fade) {
	return fade->kind == TIE_FADE_ACTIVE && xview_Get_Current_View() && xview_Get_View_Time() == 0;
}

/* Whether one of the maps' screens fades in from the scene before it. The game has drawn it once, and draws it again only
 * after the fade. The combat simulator's map before a mission has a fade of its own. */
static bool FadesIn(const TieFadeState* fade) {
	if (!SceneOpens(fade))
		return false;
	const int16_t scene = shellext_Get_Cur_Scene();
	return scene == SCENE_BRIEF_MAP || scene == SCENE_TRAIN_MAP || scene == SCENE_COMBAT_MAP_B;
}

/* Whether the briefing's map fades out, back to the briefing room. */
static bool FadesToRoom(const TieFadeState* fade) {
	return SceneOpens(fade) && shellext_Get_Cur_Scene() == SCENE_BRIEF && shellext_Check_Last_Scene(SCENE_BRIEF_MAP);
}

static int Brightness(Palette* palette) {
	int sum = 0;
	for (int16_t i = 0; i < 256; ++i) {
		int16_t r, g, b;
		if (xpal_Get_Palette_Index_RGB(palette, &r, &g, &b, i))
			sum += r + g + b;
	}
	return sum;
}

/* The fade of the combat simulator's map, which brightens from a dark screen while it already moves, a step with each of
 * its drawings. The game does it with the palette, which says nothing of a fade here. */
static void CaptureCombatFade(TieFadeState* out) {
	enum { DARK = 24 }; /* the gray that map_Map starts from, 6 of 63 */
	const int32_t time = xview_Get_View_Time(), steps = xfade_Calc_Fade_Length(FADE_WIPE_SNAP_ON);
	if (time > steps)
		return;
	out->kind = TIE_FADE_ACTIVE;
	out->hd_factor = (uint8_t)(time > 0 ? (time - 1) * 255 / steps : 0);
	out->r = out->g = out->b = DARK;
	out->freeze_overlay = 0;
}

void TieBriefMapSnapshot_CaptureFade(TieFadeState* out) {
	if (xview_Get_Current_View() && shellext_Get_Cur_Scene() == SCENE_COMBAT_MAP_A) {
		CaptureCombatFade(out);
		return;
	}
	/* The briefing room has the map's palette. A fade between two equal palettes is taken for one to an empty screen,
	 * which would hide the HD map to the end, also on the way back to the room. The palette itself tells how dark the
	 * screen is, and the new scene shows from where it gets brighter again. */
	if (!(FadesIn(out) || FadesToRoom(out)) || !out->freeze_overlay || out->hd_factor != 0)
		return;
	const int now = Brightness(xpal_Get_Screen_Palette()), end = Brightness(xpal_Get_Dest_Palette());
	s_brightens = s_brightens || now == 0 || now > s_brightness;
	s_brightness = now;
	if (end > 0) {
		out->hd_factor = (uint8_t)(now < end ? now * 255 / end : 255);
		out->freeze_overlay = !s_brightens;
	}
}

void TieBriefMapSnapshot_CapturePalette(const TieFadeState* fade, const uint32_t palette[256], uint32_t out[256]) {
	memcpy(out, palette, 256 * sizeof *out);
	const bool combat = fade->kind == TIE_FADE_ACTIVE && shellext_Get_Cur_Scene() == SCENE_COMBAT_MAP_A;
	for (int16_t i = 0; (combat || FadesIn(fade)) && i < 256; ++i) {
		int16_t r, g, b; /* 0..63 */
		if (xpal_Get_Palette_Index_RGB(xpal_Get_Dest_Palette(), &r, &g, &b, i))
			out[i] = 0xFF000000u | (uint32_t)(r << 2 | r >> 4) << 16 | (uint32_t)(g << 2 | g >> 4) << 8 |
					 (uint32_t)(b << 2 | b >> 4);
	}
}
