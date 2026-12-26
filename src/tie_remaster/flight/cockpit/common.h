#ifndef TIE_COCKPIT_COMMON_H
#define TIE_COCKPIT_COMMON_H

/*
 * Small cockpit predicates and coordinate rules shared by the renderer.
 * Inline-only — no .c file, no link-time symbol. Text-specific helpers
 * (TieCockpitText_RemapColor, font IDs) live in cockpit_text.h.
 */

#include <stdbool.h>
#include <stdint.h>

#include "tie_runtime/snapshot/snapshot_types.h"

/* "Is this instrument used at all on this view?" — layout marks unused
 * slots with (x, y) == (0, 0). */
static inline bool TieCockpitCommon_InstrumentActive(const TieHudInstrument* ins) {
	return (ins->x != 0) || (ins->y != 0);
}

/* panel_updateweapons gates both hardpoint sprites and ammunition text. */
static inline bool TieCockpitCommon_MissileHardpointVisible(const TieHudState* hud, int hardpoint) {
	return (hud->working_subsystems & 0x08u) != 0 && hardpoint >= 0 &&
		   hardpoint < hud->missile_hardpoint_count;
}

static inline bool TieCockpitCommon_RadarWorking(const TieHudState* hud) {
	return (hud->working_subsystems & 0x180u) == 0x180u;
}

/* Whether a gun is on the right of the craft. */
static inline bool TieCockpitCommon_LaserIsRight(const TieHudState* hud, int gun) {
	return hud->laser_hardpoint[gun][0] > 0;
}

/* Whether a gun is the highest one of its side among the lasers, or among the ion cannons. The guns' numbers don't tell:
 * the 1995 and the 1998 editions have them in different orders. */
static inline bool TieCockpitCommon_LaserIsUpper(const TieHudState* hud, int gun) {
	for (int i = 0; i < hud->weapon_group_cnt && i < TIE_MAX_WEAPON_GROUPS; ++i)
		if (hud->laser_is_ion[i] == hud->laser_is_ion[gun] &&
			TieCockpitCommon_LaserIsRight(hud, i) == TieCockpitCommon_LaserIsRight(hud, gun) &&
			hud->laser_hardpoint[i][1] > hud->laser_hardpoint[gun][1])
			return false;
	return true;
}

/* Whether the pilot flies the craft: the modern HUD shows only then. */
static inline bool TieCockpitCommon_Flying(const TieSnapshot* snap) {
	return snap->scene_kind == TIE_SCENE_FLIGHT && snap->flight_screen == TIE_FLIGHT_SCREEN_NORMAL &&
		   !snap->replay_pod.active && snap->hyperspace.phase == 0 && snap->hud.hull_max > 0 &&
		   snap->hud.hull_damage < snap->hud.hull_max;
}

/* The pixels of the target to a pixel of OpenXWA's 640 x 480 HUD (hud_layout.c:70, 150-154). */
static inline float TieCockpitCommon_HudUnit(int rt_w, int rt_h) {
	const float unit_h = (float)rt_h / 600.0f, unit_w = (float)rt_w / 800.0f;
	return unit_h < unit_w ? unit_h : unit_w;
}

/* panel.c branches layout widths on TIE_FLIGHT_RES_VGA vs SVGA. */
static inline bool TieCockpitCommon_IsSvga(const TieSnapshot* snap) { return snap->cockpit.classic_w >= 600; }

static inline bool TieCockpitCommon_IsClassic4x3(int coord_w, int coord_h) {
	return (coord_w == 320 && coord_h == 200) || (coord_w == 640 && coord_h == 480);
}

/* Classic VGA pixels are 1:1.2 on display, so 320x200 and 640x480
 * cockpit coordinate frames both occupy a 4:3 presentation region. */
static inline float TieCockpitCommon_DisplayAspect(int coord_w, int coord_h) {
	if (TieCockpitCommon_IsClassic4x3(coord_w, coord_h))
		return 4.0f / 3.0f;
	if (coord_w <= 0 || coord_h <= 0)
		return 4.0f / 3.0f;
	return (float)coord_w / (float)coord_h;
}

#endif
