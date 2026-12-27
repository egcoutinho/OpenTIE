#include "tie_remaster/flight/remastered_dust.h"

#include "aeron/asset/opt_model.h"
#include "aeron/log.h"
#include "aeron/render.h"
#include "aeron/scene/billboard.h"
#include "tie_remaster/flight/remastered_mode.h"
#include "tie_remaster/flight/render_math.h"
#include "tie_remaster/scene2d/srgb_math.h"
#include "tie_runtime/snapshot/snapshot.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

/* The numbers are OpenXWA's. A craft's speed has the same unit in both games. */
#define DUST_FULL_SPEED 35.0f /* the streaks have their full brightness from this speed */
/* What a craft moves in a second for each unit of speed: 4660 / 256 / 236 in each tick of 4 ms
 * (tie_runtime/timing/flight_integration.c). */
#define DUST_UNITS_PER_SECOND (4660.0f / 256.0f / 236.0f / 0.004f)
#define DUST_SHOWN_M_PER_SECOND 0.1423f /* what the dust seems to move for each unit of speed */
/* The dust passes at the craft's real speed, and all its distances are this many times the sizes below. So it looks the
 * same size and seems to pass at the shown speed, which is slower. About 3.3. */
#define DUST_SCALE (DUST_UNITS_PER_SECOND / AERON_OPT_UNITS_PER_METER / DUST_SHOWN_M_PER_SECOND)
#define DUST_BOX_M 50.0f
#define DUST_TRAIL_SECONDS 0.02f /* a streak is as long as what the dust moves in this time */
#define DUST_HALF_WIDTH_M 0.0075f
#define DUST_MIN_HALF_WIDTH_PX 0.75f /* thinner streaks are drawn this wide and dimmer, so they don't flicker */
#define DUST_NEAR_FADE_START_M 1.0f
#define DUST_NEAR_FADE_END_M 2.0f
#define DUST_FAR_FADE_START 0.6f /* of half the box: they fade out before they go to its other side */
/* OpenXWA gives the streaks its white (classic_lighting.image_radiance, in W/m2), and Aeron multiplies them by it
 * again, because they add light. Here white is 1, so the second one has to be put in. */
#define DUST_RADIANCE 59.2056f

#define DUST_TEXTURE_W 32
#define DUST_TEXTURE_H 16

static struct {
	TieRemasteredDustParams params;
	AeronTexture* texture;
	bool texture_tried;
	int32_t box;                              /* its size in world units; 0 until the places are made */
	float places[TIE_DUST_MAX_PARTICLES][3];  /* of each streak in the box, from 0 to its size */
} g_dust;

void TieRemasteredDust_SetParams(const TieRemasteredDustParams* params) { g_dust.params = *params; }

void TieRemasteredDust_Release(void) {
	if (g_dust.texture)
		Aeron_DestroyTexture(g_dust.texture);
	g_dust.texture = NULL;
	g_dust.texture_tried = false;
}

static float Dust_Smoothstep(float from, float to, float x) {
	float t = (x - from) / (to - from);
	t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
	return t * t * (3.0f - 2.0f * t);
}

/* The picture of a streak: bright near its head, on the left, and soft towards its tail and its sides. */
static bool Dust_Prepare(void) {
	if (g_dust.texture_tried)
		return g_dust.texture != NULL;
	g_dust.texture_tried = true;
	uint8_t texels[DUST_TEXTURE_H][DUST_TEXTURE_W][4];
	for (int y = 0; y < DUST_TEXTURE_H; ++y) {
		const float v = ((float)y + 0.5f) / (float)DUST_TEXTURE_H;
		const float across = 1.0f - Dust_Smoothstep(0.2f, 1.0f, fabsf(2.0f * v - 1.0f));
		for (int x = 0; x < DUST_TEXTURE_W; ++x) {
			const float u = ((float)x + 0.5f) / (float)DUST_TEXTURE_W;
			const float along = Dust_Smoothstep(0.0f, 0.25f, u) * (1.0f - Dust_Smoothstep(0.4f, 1.0f, u));
			memset(texels[y][x], (int)lroundf(along * across * 255.0f), 4);
		}
	}
	g_dust.texture = Aeron_CreateTexture(&(AeronTextureDesc) {
		.width = DUST_TEXTURE_W,
		.height = DUST_TEXTURE_H,
		.format = AERON_TEXTURE_FORMAT_RGBA8_UNORM,
		.usage = AERON_TEXTURE_USAGE_SAMPLED | AERON_TEXTURE_USAGE_TRANSFER_DST,
		.debug_name = "tie.remastered_dust",
	});
	if (g_dust.texture && !Aeron_UploadTextureData(&(AeronTextureUploadDesc) { .texture = g_dust.texture,
																			   .width = DUST_TEXTURE_W,
																			   .height = DUST_TEXTURE_H,
																			   .raw_data = texels,
																			   .raw_size = sizeof texels })) {
		Aeron_DestroyTexture(g_dust.texture);
		g_dust.texture = NULL;
	}
	if (!g_dust.texture)
		Aeron_LogWarn("tie.remastered", "Remastered dust: its picture could not be made");
	return g_dust.texture != NULL;
}

/* Spreads the dust in its box, always in the same way. */
static void Dust_MakePlaces(void) {
	if (g_dust.box > 0)
		return;
	g_dust.box = (int32_t)lroundf(DUST_BOX_M * DUST_SCALE * AERON_OPT_UNITS_PER_METER);
	uint32_t state = 0x9e3779b9u;
	for (int i = 0; i < TIE_DUST_MAX_PARTICLES; ++i)
		for (int k = 0; k < 3; ++k) {
			state ^= state << 13;
			state ^= state >> 17;
			state ^= state << 5;
			g_dust.places[i][k] = (float)(state >> 8) * ((float)g_dust.box / 16777216.0f);
		}
}

static const TieFlightObjectState* Dust_ViewedCraft(const TieSnapshot* snap) {
	for (uint16_t i = 0; i < snap->flight_count; ++i)
		if (snap->flights[i].slot == snap->camera.target_obj_slot)
			return &snap->flights[i];
	return NULL;
}

/* How the camera sees a point. */
typedef struct DustView {
	float axes[9];            /* right, down and forward, in the world */
	float focal_x, focal_y;   /* in pixels */
	const float* pos;         /* the camera's place in the scene */
} DustView;

static void Dust_ToEye(const DustView* view, const float world[3], float eye[3]) {
	for (int r = 0; r < 3; ++r)
		eye[r] = view->axes[3 * r] * world[0] + view->axes[3 * r + 1] * world[1] + view->axes[3 * r + 2] * world[2];
}

/* A corner of a streak: `eye` moved by px and py pixels on the screen, back in the scene. */
static void Dust_Corner(const DustView* view, const float eye[3], float px, float py, float out[3]) {
	const float x = eye[0] + px * eye[2] / view->focal_x;
	const float y = eye[1] + py * eye[2] / view->focal_y;
	for (int k = 0; k < 3; ++k)
		out[k] = view->pos[k] + view->axes[k] * x + view->axes[3 + k] * y + view->axes[6 + k] * eye[2];
}

void TieRemasteredDust_Submit(AeronScene3D* scene, const TieSnapshot* snap, const TieFlightCamera* fcam) {
	int count = g_dust.params.particles;
	if (count > TIE_DUST_MAX_PARTICLES)
		count = TIE_DUST_MAX_PARTICLES;
	/* The replay's own cameras don't say which craft they follow. */
	if (!scene || count <= 0 || !snap->space_debris || snap->replay_mode == 2 || !TieRemasteredMode_Active())
		return;
	const TieFlightObjectState* craft = Dust_ViewedCraft(snap);
	if (!craft)
		return;
	/* The brightness also scales the light. So a brightness of 0.1 or less shows nothing. */
	const float speed = (float)craft->current_speed;
	const float level = g_dust.params.brightness * fminf(speed / DUST_FULL_SPEED, 1.0f) - 0.1f;
	if (level <= 0.0f || !Dust_Prepare())
		return;
	const float radiance = TieScene2dSrgb_ToLinear(level * g_dust.params.brightness) * DUST_RADIANCE;
	Dust_MakePlaces();

	DustView view;
	TieRenderMath_QuaternionToMat3(snap->camera.ori, view.axes);
	view.focal_x = 0.5f * (float)fcam->rt_w / tanf(fcam->h_half_rad);
	view.focal_y = 0.5f * (float)fcam->rt_h / tanf(fcam->v_half_rad);
	view.pos = fcam->camera.pos;

	/* The dust comes from ahead of the craft, so a streak's tail is ahead of its head. */
	float body[9], trail_world[3], trail[3];
	TieRenderMath_QuaternionToMat3(craft->ori, body); /* its columns: side, forward and up */
	const float length = speed * DUST_UNITS_PER_SECOND * DUST_TRAIL_SECONDS;
	for (int k = 0; k < 3; ++k)
		trail_world[k] = body[3 * k + 1] * length;
	Dust_ToEye(&view, trail_world, trail);

	/* The camera's place in the box. The origin is in whole units, so nothing is lost far from the centre. */
	float camera_in_box[3];
	for (int k = 0; k < 3; ++k) {
		const int32_t part = fcam->origin_world[k] % g_dust.box;
		camera_in_box[k] = (float)(part < 0 ? part + g_dust.box : part) + view.pos[k];
	}

	const float box = (float)g_dust.box;
	const float metre = DUST_SCALE * AERON_OPT_UNITS_PER_METER;
	const float near_start = DUST_NEAR_FADE_START_M * metre;
	const float half_width = DUST_HALF_WIDTH_M * metre;
	static const float uvs[4][2] = { { 0, 0 }, { 0, 1 }, { 1, 1 }, { 1, 0 } };

	for (int i = 0; i < count; ++i) {
		float offset[3];
		for (int k = 0; k < 3; ++k) {
			const float d = g_dust.places[i][k] - camera_in_box[k];
			offset[k] = d - box * floorf(d / box + 0.5f);
		}
		const float distance = sqrtf(offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]);
		const float fade = Dust_Smoothstep(near_start, DUST_NEAR_FADE_END_M * metre, distance) *
						   (1.0f - Dust_Smoothstep(DUST_FAR_FADE_START * 0.5f * box, 0.5f * box, distance));
		if (fade <= 0.0f)
			continue;
		float head[3], tail[3];
		Dust_ToEye(&view, offset, head);
		for (int r = 0; r < 3; ++r)
			tail[r] = head[r] + trail[r];
		if (head[2] < near_start || tail[2] < near_start)
			continue;

		/* The streak's direction on the screen. One seen end on is a dot. */
		float dx = view.focal_x * (tail[0] / tail[2] - head[0] / head[2]);
		float dy = view.focal_y * (tail[1] / tail[2] - head[1] / head[2]);
		const float on_screen = sqrtf(dx * dx + dy * dy);
		dx = on_screen > 1e-4f ? dx / on_screen : 1.0f;
		dy = on_screen > 1e-4f ? dy / on_screen : 0.0f;
		const float head_px = half_width * view.focal_y / head[2];
		const float tail_px = half_width * view.focal_y / tail[2];
		const float hw = fmaxf(head_px, DUST_MIN_HALF_WIDTH_PX);
		const float tw = fmaxf(tail_px, DUST_MIN_HALF_WIDTH_PX);

		AeronSceneBillboardDesc d;
		memset(&d, 0, sizeof d);
		d.texture = g_dust.texture;
		d.blend = AERON_SCENE_BILLBOARD_BLEND_ADDITIVE;
		d.stage = AERON_SCENE_BILLBOARD_STAGE_OVERLAY;
		/* Each end goes half a width past the streak, so the ends are round and a dot has a size. */
		Dust_Corner(&view, head, (-dx - dy) * hw, (-dy + dx) * hw, d.corners[0]);
		Dust_Corner(&view, head, (-dx + dy) * hw, (-dy - dx) * hw, d.corners[1]);
		Dust_Corner(&view, tail, (dx + dy) * tw, (dy - dx) * tw, d.corners[2]);
		Dust_Corner(&view, tail, (dx - dy) * tw, (dy + dx) * tw, d.corners[3]);
		memcpy(d.uv, uvs, sizeof d.uv);
		for (int c = 0; c < 4; ++c) {
			d.colors[c][0] = radiance * fade * (c < 2 ? head_px / hw : tail_px / tw);
			d.colors[c][1] = d.colors[c][2] = d.colors[c][0];
			d.colors[c][3] = 1.0f;
		}
		AeronScene_AddBillboard(scene, &d);
	}
}
