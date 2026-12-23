#include "tie_remaster/flight/cockpit/reticle.h"

#include "aeron/asset/opt_model.h"
#include "tie_remaster/flight/cockpit/screens.h"
#include "tie_remaster/flight/cockpit3d.h"
#include "tie_remaster/flight/render_math.h"
#include "tie_remaster/scene2d/srgb_math.h"
#include "tie_runtime/snapshot/snapshot.h"

#include <math.h>

/* The pictures of TieFighter.ini [Reticle] (Reticle_5 .. Reticle_10), ids in group 12000 of Hud_XWAU.dat. */
#define HUD_GROUP 12000
#define RETICLE_RING 5265
#define RETICLE_IN_RANGE 5266
#define RETICLE_PIP_READY 5269
#define RETICLE_PIP_RING 5270

/* HUDInnerColor = 0.2, 0.2, 0.22 of TieFighter.ini, as ARGB (craft_hud.c:425). The ring and the pip ring are
 * drawn with it, the in-range ring and the ready dot as they are (hud.c, hud_fixed.c:1004-1100). */
#define RETICLE_INNER_COLOR 0xff333338u
#define RETICLE_UNTINTED 0xffffffffu

/* The width that OpenXWA gives each picture before its HUD scale: the stock slots 5 to 10 are 64, 64, 64, 64, 8
 * and 8 pixels wide on the 640 x 480 HUD (hud_fixed.c:1029-1040). The HUD scale is the smaller of the target's
 * height over 600 and width over 800 (hud_layout.c:70, 150-154). */
#define RETICLE_RING_WIDTH 64.0f
#define RETICLE_PIP_WIDTH 8.0f

/* Where the pips sit: 40 reference pixels at the game's 1.44 scale on a 1080 pixel high screen, from the centre
 * (hud.c: g_reticleAimPointDistanceBias, g_flightHudScaleFactor). */
#define RETICLE_AIM_OFFSET (40.0f * 1.44f / 1080.0f)

/* The fire lever of each laser group, as the classic panel shows it (panel.c:1496-1525, panel_updatelever
 * g + 37): 3 the gun that fires next, ready; 2 that gun during the cooldown; 1 a gun that waits its turn; 0 off.
 * The pip shows the same three states: green, orange and blue. */
#define LASER_LEVER_WAITING 1
#define LASER_LEVER_COOLDOWN 2
#define LASER_LEVER_READY 3
/* The orange and blue lamps are the green dot drawn in one colour (monochrome): the shader gives every texel's
 * brightest channel (217 of 255 for the green dot, in sRGB) times the tint, and this list blends sRGB values
 * (scene_blit.frag.hlsl). The colours below are what the lamp shows on screen; the tint is divided by the dot's
 * 217/255 peak to get them. Both are the pixel of the TIE98 pip in a screenshot: blue (51, 165, 214), and the cooldown lamp (214, 186, 17). */
#define RETICLE_DOT_PEAK (217.0f / 255.0f)
#define RETICLE_COOLDOWN_COLOR 0xffd6ba11u /* (214, 186, 17) */
#define RETICLE_WAITING_COLOR 0xff33a5d6u /* blue */

static void DrawPicture(const TieCockpitScreens* screens, AeronDrawList2D* list, int id, float cx, float cy,
						float width, uint32_t argb, float monochrome) {
	AeronTexture* texture;
	float uv[4];
	if (!TieCockpitScreens_GetPicture(screens, HUD_GROUP, id, &texture, uv))
		return;
	float r, g, b;
	if (monochrome > 0.0f) {
		r = (float)((argb >> 16) & 255u) / 255.0f / RETICLE_DOT_PEAK;
		g = (float)((argb >> 8) & 255u) / 255.0f / RETICLE_DOT_PEAK;
		b = (float)(argb & 255u) / 255.0f / RETICLE_DOT_PEAK;
	} else {
		TieScene2dSrgb_PalToLinearRgb(argb, &r, &g, &b);
	}
	const float a = (float)((argb >> 24) & 255u) / 255.0f;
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
	sprite.tint[0] = r * a;
	sprite.tint[1] = g * a;
	sprite.tint[2] = b * a;
	sprite.tint[3] = a;
	/* 1 draws the picture in the one colour of its tint (the ready dot is green; this makes it yellow or orange). */
	sprite.monochrome = monochrome;
	sprite.blend = AERON_BLIT2D_BLEND_PMA;
	sprite.filter = AERON_BLIT2D_FILTER_LINEAR;
	AeronDrawList_AddSprite(list, &sprite);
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
	/* Missiles aren't drawn yet (the TIE Fighter has none). */
	if (hud->weapon_mode != 0)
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

	DrawPicture(screens, list, RETICLE_RING, cx, cy, ring_w, RETICLE_INNER_COLOR, 0.0f);
	/* In range of the target: the engine's own flag for it (a lock in laser mode, panel.c:1537-1544). */
	if (hud->lock_present)
		DrawPicture(screens, list, RETICLE_IN_RANGE, cx, cy, ring_w, RETICLE_UNTINTED, 0.0f);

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
	for (int g = 0; g < groups; ++g) {
		const float right = (float)hud->laser_hardpoint[g][0] * metres - eye[0];
		const float up = (float)hud->laser_hardpoint[g][1] * metres - eye[2];
		const float length = sqrtf(right * right + up * up);
		if (length < 1e-4f)
			continue;
		const float px = cx + right / length * offset;
		const float py = cy - up / length * offset;
		DrawPicture(screens, list, RETICLE_PIP_RING, px, py, pip_w, RETICLE_INNER_COLOR, 0.0f);
		const int index = TIE_HUDI_WEAPON_FIRE_FIRST + g;
		const int lever = index <= TIE_HUDI_WEAPON_FIRE_LAST ? hud->instruments[index].value : 0;
		if (lever == LASER_LEVER_READY)
			DrawPicture(screens, list, RETICLE_PIP_READY, px, py, pip_w, RETICLE_UNTINTED, 0.0f);
		else if (lever == LASER_LEVER_COOLDOWN)
			DrawPicture(screens, list, RETICLE_PIP_READY, px, py, pip_w, RETICLE_COOLDOWN_COLOR, 1.0f);
		else if (lever == LASER_LEVER_WAITING)
			DrawPicture(screens, list, RETICLE_PIP_READY, px, py, pip_w, RETICLE_WAITING_COLOR, 1.0f);
	}
}
