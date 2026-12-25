#include "tie_remaster/flight/cockpit/reticle.h"

#include "aeron/asset/opt_model.h"
#include "tie_remaster/flight/cockpit/common.h"
#include "tie_remaster/flight/cockpit/screens.h"
#include "tie_remaster/flight/cockpit3d.h"
#include "tie_remaster/flight/render_math.h"
#include "tie_remaster/scene2d/srgb_math.h"
#include "tie_runtime/snapshot/snapshot.h"

#include <math.h>
#include <stdio.h>

/* The pictures of TieFighter.ini [Reticle] (Reticle_5 .. Reticle_18), ids in group 12000 of Hud_XWAU.dat. */
#define HUD_GROUP 12000
#define RETICLE_RING 5265
#define RETICLE_IN_RANGE 5266
#define RETICLE_PIP_READY 5269
#define RETICLE_PIP_RING 5270
#define RETICLE_THREAT_FIRST 5271 /* four plates: outer left, inner left, inner right, outer right */
/* The same for the warheads (Reticle_7, Reticle_8 and Reticle_19 .. Reticle_22), counted from the ring's picture, which
 * depends on the craft (TieFlightCockpit3d_WarheadReticle). */
#define RETICLE_WARHEAD_LOCK 1
#define RETICLE_WARHEAD_THREAT_FIRST 8

/* HUDInnerColor = 0.2, 0.2, 0.22 of TieFighter.ini, as ARGB (craft_hud.c:425). The ring and the pip ring are
 * drawn with it, the in-range ring and the ready dot as they are (hud.c, hud_fixed.c:1004-1100). */
#define RETICLE_INNER_COLOR 0xff333338u
#define RETICLE_UNTINTED 0xffffffffu

/* The width that OpenXWA gives each picture before its HUD scale: the stock slots 5 to 10 are 64, 64, 64, 64, 8
 * and 8 pixels wide on the 640 x 480 HUD (hud_fixed.c:1029-1040). The HUD scale is the smaller of the target's
 * height over 600 and width over 800 (hud_layout.c:70, 150-154). */
#define RETICLE_RING_WIDTH 64.0f
#define RETICLE_PIP_WIDTH 8.0f
#define RETICLE_THREAT_WIDTH 16.0f /* the stock slots 15 to 18 */

/* The colours of a threat plate that is on (hud_fixed.c:1108-1114); off, it has the inner colour. */
#define RETICLE_THREAT_COLOR 0xff10bc00u  /* green */
#define RETICLE_LOCKING_COLOR 0xfffcd400u /* yellow */
#define RETICLE_LOCKED_COLOR 0xffff0000u  /* red */

/* The colours of the warheads that a launcher has left: the one that fires next, and the other one, as text
 * colours. */
#define RETICLE_NEXT_LAUNCHER_COLOR 0x52
#define RETICLE_LAUNCHER_COLOR 0x4A

/* The states of the warhead's lock (panel_updategunsight). */
#define GUNSIGHT_LOCKING 2
#define GUNSIGHT_LOCKED 3
/* The lever of a launcher that fires next (panel_updatehardpoint). */
#define LAUNCHER_LEVER_NEXT 2

/* Where the pips sit: 40 reference pixels at the game's 1.44 scale on a 1080 pixel high screen, from the centre
 * (hud.c: g_reticleAimPointDistanceBias, g_flightHudScaleFactor). */
#define RETICLE_AIM_OFFSET (40.0f * 1.44f / 1080.0f)

/* The fire lever of each laser group, as the classic panel shows it (panel.c:1496-1525, panel_updatelever
 * g + 37): 3 the gun that fires next, ready; 2 that gun during the cooldown; 1 a gun that waits its turn; 0 off.
 * The pip shows the same three states: green, orange and blue. */
#define LASER_LEVER_WAITING 1
#define LASER_LEVER_COOLDOWN 2
#define LASER_LEVER_READY 3
/* The orange and blue pips are the green dot drawn in one colour (monochrome): the shader multiplies the tint by
 * every texel's brightest channel, which is 217 at most in the green dot. All of it is linear light, because the
 * reticle is drawn into the HDR scene. */
#define RETICLE_DOT_PEAK 217
/* The light of the lamp next to the laser bars (picture 1-23 of TieFighterCockpit.dat, the mean of the round part
 * that the lamp shows) at a light gain of 1. The pip gets the same light, so both have the same orange. */
static const float k_cooldown_light[3] = { 1.025f, 0.101f, 0.0f };
#define RETICLE_WAITING_COLOR 0xff33a5d6u /* the blue pip of TIE98 */

/* Draws a picture centred on (cx, cy), multiplied by a linear colour. With `monochrome` 1 the picture only gives
 * the brightness, and the colour is `rgb`. */
static void DrawTinted(const TieCockpitScreens* screens, AeronDrawList2D* list, int id, float cx, float cy,
					   float width, const float rgb[3], float monochrome) {
	AeronTexture* texture;
	float uv[4];
	if (!TieCockpitScreens_GetPicture(screens, HUD_GROUP, id, &texture, uv))
		return;
	AeronDrawList2DSprite sprite = { 0 };
	sprite.texture = texture;
	sprite.src_u0 = uv[0];
	sprite.src_v0 = uv[1];
	sprite.src_u1 = uv[2];
	sprite.src_v1 = uv[3];
	sprite.dst_w = width;
	sprite.dst_h = width;
	sprite.dst_x = cx - width * 0.5f;
	sprite.dst_y = cy - width * 0.5f;
	sprite.tint[0] = rgb[0];
	sprite.tint[1] = rgb[1];
	sprite.tint[2] = rgb[2];
	sprite.tint[3] = 1.0f;
	sprite.monochrome = monochrome;
	sprite.blend = AERON_BLIT2D_BLEND_PMA;
	sprite.filter = AERON_BLIT2D_FILTER_LINEAR;
	AeronDrawList_AddSprite(list, &sprite);
}

static void DrawPicture(const TieCockpitScreens* screens, AeronDrawList2D* list, int id, float cx, float cy,
						float width, uint32_t argb) {
	float rgb[3];
	TieScene2dSrgb_PalToLinearRgb(argb, &rgb[0], &rgb[1], &rgb[2]);
	DrawTinted(screens, list, id, cx, cy, width, rgb, 0.0f);
}

/* The ready dot in another colour: `light` is the light of its brightest texels. */
static void DrawPip(const TieCockpitScreens* screens, AeronDrawList2D* list, float cx, float cy, float width,
					const float light[3]) {
	const float peak = TieScene2dSrgb_ByteToLinear(RETICLE_DOT_PEAK);
	const float rgb[3] = { light[0] / peak, light[1] / peak, light[2] / peak };
	DrawTinted(screens, list, RETICLE_PIP_READY, cx, cy, width, rgb, 1.0f);
}

/* The four plates above the ring: a fighter's lasers, a turret and a beam aimed at the player, and a missile being
 * locked or already locked (hud_fixed.c fixed_build_reticle_threats). `unit` is the HUD scale. A warheads' ring,
 * `warhead_ring`, has plates of its own; it is 0 for the lasers'. */
static void DrawThreats(const TieCockpitScreens* screens, AeronDrawList2D* list, const TieHudState* hud, float cx,
						float cy, float unit, int warhead_ring) {
	static const float laser_dx[4] = { -18.0f, -8.0f, 9.0f, 19.0f }, laser_dy[4] = { -28.0f, -33.0f, -33.0f, -28.0f };
	static const float warhead_dx[4] = { -19.0f, -6.0f, 7.0f, 19.0f },
					   warhead_dy[4] = { -34.0f, -32.0f, -32.0f, -34.0f };
	const float* dx = warhead_ring ? warhead_dx : laser_dx;
	const float* dy = warhead_ring ? warhead_dy : laser_dy;
	const int first = warhead_ring ? warhead_ring + RETICLE_WARHEAD_THREAT_FIRST : RETICLE_THREAT_FIRST;
	const int missile = hud->instruments[TIE_HUDI_WARN_IMPACT].value;
	const uint32_t colors[4] = {
		hud->instruments[TIE_HUDI_WARN_INCOMING].value > 0 ? RETICLE_THREAT_COLOR : RETICLE_INNER_COLOR,
		hud->instruments[TIE_HUDI_WARN_LOCK].value > 0 ? RETICLE_THREAT_COLOR : RETICLE_INNER_COLOR,
		RETICLE_INNER_COLOR, /* no craft in the game uses a beam on the player */
		missile > 1 ? RETICLE_LOCKED_COLOR : missile == 1 ? RETICLE_LOCKING_COLOR : RETICLE_INNER_COLOR,
	};
	for (int i = 0; i < 4; ++i)
		DrawPicture(screens, list, first + i, cx + dx[i] * unit, cy + dy[i] * unit,
					RETICLE_THREAT_WIDTH * unit, colors[i]);
}

/* The colour of the lock while it builds up, from yellow to red (hud_fixed.c:1080-1090). OpenXWA counts 708 ticks and
 * takes a step off the green every 3 of them; TIE's lock takes longer, so the same steps are spread over its time. */
static uint32_t LockingColor(const TieHudState* hud) {
	enum { STEPS = 708 / 3 };
	if (hud->missile_lock_ticks == 0 || hud->missile_lock_total == 0)
		return 0xffc8ff00u;
	const uint32_t step = (uint32_t)hud->missile_lock_ticks * STEPS / hud->missile_lock_total;
	return 0xffff0000u | (255u - (step > STEPS ? STEPS : step)) << 8;
}

/* The reticle with a warhead selected: its ring, the ring of the lock, and what the two launchers of the bank have left
 * (hud_fixed.c:1073-1091; Hud_UpdateWarheadCnt, hud.c). An older import doesn't have these rings, so the lasers' ring
 * stands in for them. */
static void DrawWarheads(const TieCockpitScreens* screens, AeronDrawList2D* list, const TieSnapshot* snap, float cx,
						 float cy, float unit) {
	enum { LEFT_X = -28, RIGHT_X = 21, COUNT_Y = 43 }; /* 20, 15 and 30 HUD pixels in the text panes' pixels */
	const TieHudState* hud = &snap->hud;
	const float ring_w = RETICLE_RING_WIDTH * unit;
	AeronTexture* texture;
	float uv[4];
	int ring = TieFlightCockpit3d_WarheadReticle(snap);
	if (!TieCockpitScreens_GetPicture(screens, HUD_GROUP, ring, &texture, uv))
		ring = 0;
	DrawPicture(screens, list, ring ? ring : RETICLE_RING, cx, cy, ring_w, RETICLE_INNER_COLOR);
	const int gunsight = hud->instruments[TIE_HUDI_GUNSIGHT].value;
	if (gunsight == GUNSIGHT_LOCKING || gunsight == GUNSIGHT_LOCKED)
		DrawPicture(screens, list, ring ? ring + RETICLE_WARHEAD_LOCK : RETICLE_IN_RANGE, cx, cy, ring_w,
					gunsight == GUNSIGHT_LOCKED ? RETICLE_LOCKED_COLOR : LockingColor(hud));
	DrawThreats(screens, list, hud, cx, cy, unit, ring);

	const int bank = hud->missile_bank;
	if (!TieCockpitCommon_MissileHardpointVisible(hud, bank * 2) || bank >= hud->missile_bank_count)
		return;
	for (int side = 0; side < 2; ++side) {
		const int launcher = bank * 2 + side;
		const unsigned left = hud->missile_ammo[launcher];
		if (!left)
			continue;
		char text[8];
		snprintf(text, sizeof text, "%u", left);
		const bool next = hud->instruments[TIE_HUDI_MISSILE_HP_FIRST + launcher].value == LAUNCHER_LEVER_NEXT;
		TieCockpitScreens_DrawReticleText(screens, list, snap, cx, cy, unit, side ? RIGHT_X : LEFT_X, COUNT_Y, text,
										  next ? RETICLE_NEXT_LAUNCHER_COLOR : RETICLE_LAUNCHER_COLOR);
	}
}

void TieCockpitReticle_Record(const TieCockpitScreens* screens, AeronDrawList2D* list, const TieSnapshot* snap,
							  int rt_w, int rt_h) {
	if (!screens || !list || !snap || rt_w <= 0 || rt_h <= 0)
		return;
	/* Flying, in the cockpit view, outside hyperspace and alive. The Remastered mode draws the 3D cockpit in the
	 * cockpit view only, so the camera looks along the craft's forward axis. */
	if (snap->scene_kind != TIE_SCENE_FLIGHT || snap->flight_screen != TIE_FLIGHT_SCREEN_NORMAL ||
		snap->replay_pod.active || snap->hyperspace.phase != 0)
		return;
	const TieHudState* hud = &snap->hud;
	if (hud->hull_max <= 0 || hud->hull_damage >= hud->hull_max)
		return;

	/* The centre is where the craft's forward axis crosses the screen: the camera's projection offsets, as the
	 * target box takes them (renderer.c, DrawMainTargetBox). */
	TieFlightCamera fcam;
	TieCameraState camera = snap->camera;
	TieFlightCockpit3d_AdjustCamera(snap, &camera);
	TieRenderMath_BuildCamera(&fcam, &camera, rt_w, rt_h);
	if (fcam.flight_vp_w <= 0.0f || fcam.flight_vp_h <= 0.0f)
		return;
	const float cx = fcam.flight_vp_x + (fcam.proj_x_offset + 1.0f) * 0.5f * fcam.flight_vp_w;
	const float cy = fcam.flight_vp_y + (1.0f - fcam.proj_y_offset) * 0.5f * fcam.flight_vp_h;

	const float scale_h = (float)rt_h / 600.0f, scale_w = (float)rt_w / 800.0f;
	const float unit = scale_h < scale_w ? scale_h : scale_w;
	const float ring_w = RETICLE_RING_WIDTH * unit, pip_w = RETICLE_PIP_WIDTH * unit;

	if (hud->weapon_mode != 0) {
		DrawWarheads(screens, list, snap, cx, cy, unit);
		return;
	}

	DrawPicture(screens, list, RETICLE_RING, cx, cy, ring_w, RETICLE_INNER_COLOR);
	/* In range of the target: the engine's own flag for it (a lock in laser mode, panel.c:1537-1544). */
	if (hud->lock_present)
		DrawPicture(screens, list, RETICLE_IN_RANGE, cx, cy, ring_w, RETICLE_UNTINTED);

	DrawThreats(screens, list, hud, cx, cy, unit, 0);

	/* One pip per laser, towards its hardpoint as seen from the pilot's eye (hud.c:3440-3470): the direction in
	 * the screen's right and up plane, normalized, at a fixed distance from the centre. */
	float eye[3];
	if (!TieFlightCockpit3d_EyeMeters(snap, eye))
		return;
	const float metres = 1.0f / AERON_OPT_UNITS_PER_METER;
	const float offset = RETICLE_AIM_OFFSET * (float)rt_h;
	int groups = hud->weapon_group_cnt;
	if (groups > TIE_MAX_WEAPON_GROUPS)
		groups = TIE_MAX_WEAPON_GROUPS;
	const float gain = TieFlightCockpit3d_LightGain(); /* the lamp's light follows it too */
	const float cooldown[3] = { k_cooldown_light[0] * gain, k_cooldown_light[1] * gain, k_cooldown_light[2] * gain };
	float waiting[3];
	TieScene2dSrgb_PalToLinearRgb(RETICLE_WAITING_COLOR, &waiting[0], &waiting[1], &waiting[2]);
	for (int g = 0; g < groups; ++g) {
		const float right = (float)hud->laser_hardpoint[g][0] * metres - eye[0];
		const float up = (float)hud->laser_hardpoint[g][1] * metres - eye[2];
		const float length = sqrtf(right * right + up * up);
		if (length < 1e-4f)
			continue;
		const float px = cx + right / length * offset;
		const float py = cy - up / length * offset;
		DrawPicture(screens, list, RETICLE_PIP_RING, px, py, pip_w, RETICLE_INNER_COLOR);
		const int index = TIE_HUDI_WEAPON_FIRE_FIRST + g;
		const int lever = index <= TIE_HUDI_WEAPON_FIRE_LAST ? hud->instruments[index].value : 0;
		if (lever == LASER_LEVER_READY)
			DrawPicture(screens, list, RETICLE_PIP_READY, px, py, pip_w, RETICLE_UNTINTED);
		else if (lever == LASER_LEVER_COOLDOWN)
			DrawPip(screens, list, px, py, pip_w, cooldown);
		else if (lever == LASER_LEVER_WAITING)
			DrawPip(screens, list, px, py, pip_w, waiting);
	}
}
