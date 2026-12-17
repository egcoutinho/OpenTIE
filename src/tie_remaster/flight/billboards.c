/*
 * flight_billboards — snapshot billboard sprites (explosions, debris,
 * lightning) as batched OVERLAY scene billboards.
 *
 * This module keeps the game-shaped CPU work — species→atlas
 * resolution, the classic size/rotation/anchor math (dual-FoV pixel
 * sizing, the rotscale reflection with its anchor wobble), the
 * flat-object depth bias, and the parent-displacement velocity — and
 * submits world-space quads via AeronScene_AddBillboard. The GPU
 * plumbing (batching, pipelines, the NDC-offset projection trick it
 * replaces, velocity stamping) lives in aeron_scene_billboards3d; the
 * NDC-offset construction is reproduced exactly by building corners
 * on the camera right/up axes at the sprite's eye depth.
 */

#include "tie_remaster/flight/billboards.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aeron/aeron.h"
#include "aeron/log.h"
#include "aeron/render.h"
#include "aeron/scene/billboard.h"
#include "aeron/scene/flipbook_pool.h"
#include "aeron/scene/sprites.h"
#include "aeron/scene/world.h"

#include "tie_remaster/flight/remastered_explosions.h"
#include "tie_remaster/flight/render_math.h"
#include "tie_remaster/flight/renderer_internal.h"
#include "tie_remaster/flight/sprite_cache.h"
#include "tie_remaster/scene2d/types.h"
#include "tie_runtime/snapshot/snapshot.h"


/* ---- Remastered explosions --------------------------------------------------
 *
 * With Remastered mode on and a flipbook for the species (remastered_explosions.h), a big explosion is drawn as
 * a flat sprite of an Aeron flipbook, in place of the original sprite; so are a hit's sparks (species 131 and 132). The engine's explosion is short (about
 * ten animation steps) while TFTC's clips last several seconds, so the clip plays on its own clock, from the
 * moment the explosion is first seen, and keeps playing after the engine ends the explosion: the state below is
 * its "ghost" until the clip is over. This is only a picture. The engine's timing, its lifetime and its point
 * light are not touched. */

#define TIE_EXPLOSION_STATES 256
#define TIE_EXPLOSION_EMISSIVE 2.0f
#define TIE_EXPLOSION_CRAFT_SCALE 4.5f /* OpenXWA uses 3.5556 (512 pixel pictures at 0.00694444 times the craft's length); a bit larger looks better here */
#define TIE_EXPLOSION_SIZE_MIN 0.25f      /* safety limits, as multiples of the size the explosion has without it */
#define TIE_EXPLOSION_SIZE_MAX 4.0f
#define TIE_SPECIES_FIRST_EFFECT TIE_SPECIES_BIG_EXPLOSION_1
#define TIE_SPECIES_LAST_EFFECT TIE_SPECIES_EMBER_2
#define TIE_ENGINE_TICKS_PER_S 236.0f
#define TIE_EMBER_DEFAULT_LIFE_S 2.5f /* when the engine gives no timer: the mean of its 1 to 4 s */

/* The fire trail of an ember, with OpenXWA's values (fragment_trail, effects.yaml). Sizes, speeds and distances are
 * in widths of the ember's picture: OpenXWA's metres divided by its burning fragment's 0.586 m. */
#define TIE_TRAIL_RATE_PER_S 156.25f
#define TIE_TRAIL_EMIT_S 1.576f /* the trail stops this long after the ember is first seen */
#define TIE_TRAIL_LIFE_S 0.312f
#define TIE_TRAIL_INHERIT 0.5f
#define TIE_TRAIL_DRAG 0.0211864f
#define TIE_TRAIL_SPEED_MIN 11.91f
#define TIE_TRAIL_SPEED_MAX 21.18f
#define TIE_TRAIL_DIST_MIN 0.375f
#define TIE_TRAIL_DIST_MAX 0.667f
#define TIE_TRAIL_SIZE_START 2.667f
#define TIE_TRAIL_SIZE_END 0.1333f
#define TIE_TRAIL_BIRTHS_PER_FRAME 512

typedef struct TieExplosionState {
	bool active;
	bool seen;                /* the engine drew it in this Submit */
	bool attached;            /* the engine still draws it; a ghost is not */
	uint8_t species, parent_kind, last_idx;
	uint16_t parent_slot;
	bool sized;               /* its size comes from the craft that blew up, fixed at its start */
	bool ember;               /* a flying burning fragment: its clip spans its life and it has no ghost */
	float life_s;             /* an ember's life from its first sight, in seconds */
	uint16_t last_ticks;      /* an ember's death_ticks at the last sighting */
	float trail_carry;        /* the fraction of a trail puff not born yet */
	int flipbook;             /* in the explosion pool */
	uint64_t start_us;        /* render clock when it was first seen */
	uint64_t seen_us;         /* render clock when it was last seen */
	uint64_t pos_us;          /* render clock when its position last changed */
	int32_t pos[3];           /* absolute native world position at the last sighting */
	float vel[3];             /* scene units per second, from the last two positions */
	float kx, ky;             /* scene units per classic pixel across and down the view plane */
	float quad_w, quad_h;     /* the picture's size in classic pixels */
	float bias_world;         /* the flat-object depth bias of the original sprite */
	int16_t rotation_bam;
} TieExplosionState;

/* An explosion queued for this frame. */
typedef struct TieExplosionDraw {
	TieExplosionState* s;
	float z, t, pos[3];
	float burn; /* 0..1 along an ember's life; 0 for the others */
} TieExplosionDraw;

static bool TieExplosion_IsEmber(uint8_t species) {
	return species == TIE_SPECIES_EMBER_1 || species == TIE_SPECIES_EMBER_2;
}

#define TIE_EXPLOSION_FPS 15.625f /* the clips' frame rate, as the importer bakes them (TIE_REMASTER_EXPLOSION_FPS) */

/* The first picture of each big explosion clip (groups 2000 to 2006) is a soft, low-detail glow. The clips start
 * at their second picture, the small white flash. The sparks and embers play from their first picture. */
static float TieExplosion_StartOffset(uint8_t species) {
	return species >= TIE_SPECIES_BIG_EXPLOSION_1 && species <= TIE_SPECIES_BIG_EXPLOSION_4 ? 1.0f / TIE_EXPLOSION_FPS
																						  : 0.0f;
}

struct TieFlightBillboards {
	/* Borrowed from TieFlightRenderer and shared with the backdrop pass. */
	TieFlightSpriteCache* sprites;
	/* The render clock of the last Submit, and the Remastered explosions that are playing. */
	uint64_t clock_us;
	TieExplosionState explosions[TIE_EXPLOSION_STATES];
	/* The embers' trail: its ring's origin in the world (set when the ring is empty), the clock of the last
	 * frame, and its random generator. */
	bool trail_anchored;
	int32_t trail_anchor[3];
	double trail_prev_s;
	uint32_t trail_rng;
};

/* Per-quad HDR emissive multiplier for billboards. Lightning is
 * discriminated via parent_kind (it carries genus = 0 from the
 * craft-anchored capture path); explosions via the parent object's
 * genus; debris and everything else stays at 1.0. Mirrors
 * TieFlightMesh_EmissiveforMesh. */
static inline float TieFlightBillboards_EmissiveForBillboard(uint8_t parent_kind, uint8_t genus) {
	if (parent_kind == TIE_BILLBOARD_LIGHTNING)
		return 2.0f;
	if (genus == TIE_GENUS_EXPLOSION)
		return 2.0f;
	return 1.0f;
}

TieFlightBillboards* TieFlightBillboards_Create(TieFlightSpriteCache* sprites) {
	if (!sprites)
		return NULL;
	TieFlightBillboards* fb = (TieFlightBillboards*)calloc(1, sizeof *fb);
	if (!fb)
		return NULL;
	fb->sprites = sprites;
	return fb;
}

void TieFlightBillboards_Destroy(TieFlightBillboards* fb) {
	if (!fb)
		return;
	free(fb);
}


static float TieExplosion_MaxFrameSize(const AeronSpriteAtlas* atlas, int axis) {
	float largest = 1.0f;
	for (int f = 0; f < atlas->frame_count; ++f) {
		const float size = TieFlightSprite_ClassicSize(atlas, f, axis);
		if (size > largest)
			largest = size;
	}
	return largest;
}

/* The state of a billboard's explosion: the one the engine has been drawing in its slot, or a new one. A
 * state that the engine no longer draws is a ghost and is never taken over, so the next explosion in the same
 * slot, such as the next laser hit, doesn't cut its clip short. When the pool is full the oldest is replaced. */
static TieExplosionState* TieExplosion_StateFor(TieFlightBillboards* fb, const TieBillboardState* b, bool* is_new) {
	TieExplosionState* free_state = NULL;
	TieExplosionState* oldest = NULL;
	for (int i = 0; i < TIE_EXPLOSION_STATES; ++i) {
		TieExplosionState* s = &fb->explosions[i];
		if (!s->active) {
			if (!free_state)
				free_state = s;
			continue;
		}
		if (s->attached && s->species == b->species_idx && s->parent_kind == b->parent_kind &&
			s->parent_slot == b->parent_slot && b->bitmap_idx >= s->last_idx &&
			(!s->ember || b->death_ticks <= s->last_ticks)) {
			*is_new = false;
			return s;
		}
		if (!oldest || s->start_us < oldest->start_us)
			oldest = s;
	}
	*is_new = true;
	return free_state ? free_state : oldest;
}

/* Called for each big-explosion or sparks billboard of the snapshot that has a flipbook, in place of queueing it. */
static void TieExplosion_Touch(TieFlightBillboards* fb, const TieBillboardState* b, int flipbook, float scale,
							   const TieFlightSpriteEntry* entry, float kx, float ky, float bias_world) {
	bool is_new;
	TieExplosionState* s = TieExplosion_StateFor(fb, b, &is_new);
	if (is_new) { /* a new explosion */
		memset(s, 0, sizeof *s);
		s->active = true;
		s->species = b->species_idx;
		s->parent_kind = b->parent_kind;
		s->parent_slot = b->parent_slot;
		s->ember = TieExplosion_IsEmber(b->species_idx);
		s->life_s = b->death_ticks ? (float)b->death_ticks / TIE_ENGINE_TICKS_PER_S : TIE_EMBER_DEFAULT_LIFE_S;
		s->start_us = fb->clock_us;
		s->pos_us = fb->clock_us;
		memcpy(s->pos, b->world_pos, sizeof s->pos);
		if (b->source_extent && b->species_idx >= TIE_SPECIES_BIG_EXPLOSION_1 &&
			b->species_idx <= TIE_SPECIES_BIG_EXPLOSION_4) {
			/* The width is a multiple of the exploding craft's length, in scene units (kx and ky are 1). */
			const float now_w = TieExplosion_MaxFrameSize(entry->atlas, 0) * scale * kx;
			float w = TIE_EXPLOSION_CRAFT_SCALE * (float)b->source_extent * TIE_CLASSIC_VERTEX_TO_WORLD_UNITS;
			w = fminf(fmaxf(w, TIE_EXPLOSION_SIZE_MIN * now_w), TIE_EXPLOSION_SIZE_MAX * now_w);
			s->sized = true;
			s->quad_w = w;
			s->quad_h = w;
			s->kx = 1.0f;
			s->ky = 1.0f;
		}
	} else if (memcmp(s->pos, b->world_pos, sizeof s->pos) != 0) {
		/* The position changes once for each engine tick, while this runs every frame. */
		const float dt = (float)(fb->clock_us - s->pos_us) * 1e-6f;
		if (dt > 1e-4f) {
			float d[3];
			AeronWorld_DeltaI32(b->world_pos, s->pos, d);
			for (int j = 0; j < 3; ++j)
				s->vel[j] = d[j] / dt;
		}
		memcpy(s->pos, b->world_pos, sizeof s->pos);
		s->pos_us = fb->clock_us;
	}
	s->attached = true;
	s->seen = true;
	s->seen_us = fb->clock_us;
	s->flipbook = flipbook;
	s->last_idx = b->bitmap_idx;
	s->last_ticks = b->death_ticks;
	s->rotation_bam = b->rotation_bam;
	s->bias_world = bias_world;
	if (!s->sized) {
		s->kx = kx;
		s->ky = ky;
		s->quad_w = TieExplosion_MaxFrameSize(entry->atlas, 0) * scale;
		s->quad_h = TieExplosion_MaxFrameSize(entry->atlas, 1) * scale;
	}
}

static bool TieExplosion_AnyActive(const TieFlightBillboards* fb) {
	for (int i = 0; i < TIE_EXPLOSION_STATES; ++i)
		if (fb->explosions[i].active)
			return true;
	return false;
}

void TieFlightBillboards_ResetExplosions(TieFlightBillboards* fb) {
	if (!fb)
		return;
	memset(fb->explosions, 0, sizeof fb->explosions);
	AeronParticleRing* ring = TieRemasteredExplosions_TrailRing();
	if (ring)
		AeronParticleRing_Clear(ring);
	fb->trail_anchored = false;
}

/* The picture's corners (top left, top right, bottom right, bottom left) in the scene, facing the camera, upright
 * and turned by the engine's roll. They are moved toward the camera by the original sprite's depth bias and
 * kept the same size on screen. `pw` is the centre. */
static void TieExplosion_Corners(const TieExplosionState* s, const float pw[3], float z_eye, const float cam_rows[9],
								 float out[4][3]) {
	float bias = s->bias_world;
	if (bias > 0.5f * z_eye)
		bias = 0.5f * z_eye;
	const float shrink = (z_eye - bias) / z_eye;
	const float angle = (float)s->rotation_bam * (2.0f * 3.14159265358979f / 65536.0f);
	const float ca = cosf(angle), sa = sinf(angle);
	const float hw = 0.5f * s->quad_w, hh = 0.5f * s->quad_h;
	static const float cx[4] = { -1.0f, 1.0f, 1.0f, -1.0f }, cy[4] = { 1.0f, 1.0f, -1.0f, -1.0f };
	for (int c = 0; c < 4; ++c) {
		const float x = cx[c] * hw, y = cy[c] * hh; /* screen up is +y */
		const float rx = ca * x - sa * y;
		const float ry = sa * x + ca * y;
		const float ex = rx * s->kx * shrink;
		const float ey = -ry * s->ky * shrink; /* the camera's second row points down */
		for (int j = 0; j < 3; ++j)
			out[c][j] = pw[j] - cam_rows[6 + j] * bias + cam_rows[j] * ex + cam_rows[3 + j] * ey;
	}
}

/* The trail has its own small random generator: the engine's must not be used, or the game would change. */
static float TieTrail_Random(TieFlightBillboards* fb) {
	uint32_t x = fb->trail_rng ? fb->trail_rng : 0x9E3779B9u;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	fb->trail_rng = x;
	return (float)(x >> 8) * (1.0f / 16777216.0f);
}

/* Whether any puff of the trail may still be alive. */
static bool TieTrail_Alive(const TieFlightBillboards* fb) {
	AeronParticleRing* ring = TieRemasteredExplosions_TrailRing();
	return ring && AeronParticleRing_Count(ring, (double)fb->clock_us * 1e-6) > 0;
}

/* The puffs of one live ember for the frame from prev_s to now_s: writes up to `room` births to `out` and returns
 * how many. */
static int TieTrail_Emit(TieFlightBillboards* fb, TieExplosionState* s, double prev_s, double now_s,
						 AeronParticleBirth* out, int room) {
	const float u = s->quad_w * s->kx; /* the ember's picture width in the scene */
	if (u <= 0.0f)
		return 0;
	s->trail_carry += TIE_TRAIL_RATE_PER_S * (float)(now_s - prev_s);
	int n = (int)s->trail_carry;
	s->trail_carry -= (float)n;
	if (n > room)
		n = room;
	float base[3];
	AeronWorld_DeltaI32(s->pos, fb->trail_anchor, base);
	for (int k = 0; k < n; ++k) {
		AeronParticleBirth* b = &out[k];
		memset(b, 0, sizeof *b);
		b->time = prev_s + (now_s - prev_s) * ((double)k + 0.5) / (double)n;
		const float z = 2.0f * TieTrail_Random(fb) - 1.0f;
		const float a = 6.2831853f * TieTrail_Random(fb);
		const float r = sqrtf(1.0f - z * z);
		const float dir[3] = { r * cosf(a), r * sinf(a), z };
		const float speed =
			u * (TIE_TRAIL_SPEED_MIN + TieTrail_Random(fb) * (TIE_TRAIL_SPEED_MAX - TIE_TRAIL_SPEED_MIN));
		const float dist = u * (TIE_TRAIL_DIST_MIN + TieTrail_Random(fb) * (TIE_TRAIL_DIST_MAX - TIE_TRAIL_DIST_MIN));
		const float back = (float)(now_s - b->time); /* the ember has moved on since this puff's moment */
		for (int j = 0; j < 3; ++j) {
			b->position[j] = base[j] - s->vel[j] * back + dir[j] * dist;
			b->velocity[j] = s->vel[j] * TIE_TRAIL_INHERIT + dir[j] * speed;
		}
		b->drag = TIE_TRAIL_DRAG;
		b->lifetime = TIE_TRAIL_LIFE_S;
		b->size_start = TIE_TRAIL_SIZE_START * u;
		b->size_end = TIE_TRAIL_SIZE_END * u;
		b->size_power = 2.0f;
		b->opacity_start = 1.0f;
		b->opacity_end = 0.1f;
		const float e = TIE_EXPLOSION_EMISSIVE; /* orange to dark red */
		b->color_start[0] = e;
		b->color_start[1] = 0.447988f * e;
		b->color_start[2] = 0.0331048f * e;
		b->color_end[0] = 0.214041f * e;
	}
	return n;
}

/* Queues every active explosion: those the engine drew this frame at their position, the others (ghosts) at
 * their last position moved on at their last velocity. Flat sprites draw in the order they are added, so they
 * go farthest first. Returns how many were queued. */
static int TieExplosion_SubmitAll(TieFlightBillboards* fb, AeronScene3D* scene, const float cam_rows[9],
								  const float* campos, const int32_t origin[3]) {
	const AeronFlipbookPool* pool = TieRemasteredExplosions_Pool();
	TieExplosionDraw q[TIE_EXPLOSION_STATES];
	int n = 0;
	AeronParticleRing* ring = pool ? TieRemasteredExplosions_TrailRing() : NULL;
	const double now_s = (double)fb->clock_us * 1e-6;
	double dt_s = now_s - fb->trail_prev_s;
	if (dt_s < 0.0) { /* the clock went back */
		if (ring)
			AeronParticleRing_Clear(ring);
		dt_s = 0.0;
	} else if (dt_s > 0.25) {
		dt_s = 0.25;
	}
	if (ring && AeronParticleRing_Count(ring, now_s) == 0)
		fb->trail_anchored = false; /* an empty ring starts near the next puff, so the places stay precise */
	AeronParticleBirth births[TIE_TRAIL_BIRTHS_PER_FRAME];
	int nb = 0;
	for (int i = 0; pool && i < TIE_EXPLOSION_STATES; ++i) {
		TieExplosionState* s = &fb->explosions[i];
		if (!s->active)
			continue;
		const bool live = s->seen;
		s->seen = false;
		s->attached = live; /* not drawn by the engine any more: a ghost, until its clip is over */
		if (s->ember && !live) { /* the engine removes an ember without a trace: no ghost */
			s->active = false;
			continue;
		}
		const float elapsed = (float)(fb->clock_us - s->start_us) * 1e-6f;
		const float duration = AeronFlipbookPool_Duration(pool, s->flipbook);
		float t = elapsed, burn = 0.0f;
		if (s->ember) { /* the whole clip plays across the ember's life, then holds its last picture */
			burn = fminf(elapsed / s->life_s, 1.0f);
			t = fminf(burn, 0.999f) * duration;
		} else {
			t = elapsed + TieExplosion_StartOffset(s->species); /* skips the first picture of a big explosion */
			if (t >= duration) { /* the clip is over */
				s->active = false;
				continue;
			}
		}
		const double edt = fmin(dt_s, (double)elapsed); /* a young ember has no puffs from before it existed */
		if (ring && s->ember && live && edt > 0.0 && elapsed < TIE_TRAIL_EMIT_S && nb < TIE_TRAIL_BIRTHS_PER_FRAME) {
			if (!fb->trail_anchored) {
				memcpy(fb->trail_anchor, s->pos, sizeof fb->trail_anchor);
				fb->trail_anchored = true;
			}
			nb += TieTrail_Emit(fb, s, now_s - edt, now_s, births + nb, TIE_TRAIL_BIRTHS_PER_FRAME - nb);
		}
		float pw[3];
		AeronWorld_LocalI32(origin, s->pos, pw);
		if (!live) {
			const float age = (float)(fb->clock_us - s->seen_us) * 1e-6f;
			for (int j = 0; j < 3; ++j)
				pw[j] += s->vel[j] * age;
		}
		const float dp[3] = { pw[0] - campos[0], pw[1] - campos[1], pw[2] - campos[2] };
		const float z = cam_rows[6] * dp[0] + cam_rows[7] * dp[1] + cam_rows[8] * dp[2];
		if (z <= 1e-4f)
			continue; /* behind the camera */
		q[n].s = s;
		q[n].z = z;
		q[n].t = t;
		q[n].burn = burn;
		memcpy(q[n].pos, pw, sizeof pw);
		++n;
	}
	for (int a = 1; a < n; ++a) { /* insertion sort, farthest first */
		const TieExplosionDraw key = q[a];
		int b = a - 1;
		while (b >= 0 && q[b].z < key.z) {
			q[b + 1] = q[b];
			--b;
		}
		q[b + 1] = key;
	}
	int added = 0;
	for (int i = 0; i < n; ++i) {
		AeronSceneFlatSpriteDesc d;
		memset(&d, 0, sizeof d);
		d.pool = pool;
		d.flipbook = q[i].s->flipbook;
		d.time = q[i].t;
		d.view_mask = 0; /* every view */
		/* An ember goes from yellow-orange to black over its life, like OpenXWA's burning_fragment. */
		const float e = TIE_EXPLOSION_EMISSIVE * (1.0f - q[i].burn);
		d.color[0] = e;
		d.color[1] = q[i].s->ember ? e * 0.7f : e;
		d.color[2] = q[i].s->ember ? 0.0f : e;
		d.color[3] = 1.0f;
		TieExplosion_Corners(q[i].s, q[i].pos, q[i].z, cam_rows, d.corners);
		added += AeronScene_AddFlatSprite(scene, &d) ? 1 : 0;
	}
	if (ring && fb->trail_anchored) {
		for (int a = 1; a < nb; ++a) { /* insertion sort by birth time: the puffs of several embers interleave */
			const AeronParticleBirth key = births[a];
			int b = a - 1;
			while (b >= 0 && births[b].time > key.time) {
				births[b + 1] = births[b];
				--b;
			}
			births[b + 1] = key;
		}
		if (nb > 0 && !AeronParticleRing_Add(ring, births, (uint32_t)nb))
			Aeron_LogWarn("tie.remastered", "Remastered explosions: the trail ring refused a frame's puffs");
		if (AeronParticleRing_Count(ring, now_s) > 0) {
			AeronSceneParticlesDesc d;
			memset(&d, 0, sizeof d);
			d.ring = ring;
			d.time = now_s;
			d.prev_time = fb->trail_prev_s < now_s ? fb->trail_prev_s : now_s;
			AeronWorld_LocalI32(origin, fb->trail_anchor, d.origin);
			added += AeronScene_AddParticles(scene, &d);
		}
	}
	fb->trail_prev_s = now_s;
	return added;
}

bool TieFlightBillboards_Submit(TieFlightBillboards* fb, AeronScene3D* scene, AeronCommandBuffer* cmd,
								const TieSnapshot* snap, const TieFlightCamera* fcam,
								const TieFlightMotionBlurPrevious* mb,
								TieFlightLegacyRenderConvention convention, uint64_t clock_us) {
	if (!fb || !scene || !cmd || !snap || !fcam)
		return false;
	fb->clock_us = clock_us;
	if (!snap->billboard_count && !TieExplosion_AnyActive(fb) && !TieTrail_Alive(fb))
		return false;

	/* Convert engine-pixel sizes from the captured classic aperture to
	 * the full-output projection used by the mesh pass. */
	const float tan_h_classic = tanf(snap->camera.fov_h_half_rad);
	const float tan_v_classic = tanf(snap->camera.fov_v_half_rad);
	const float tan_h_hd = tanf(fcam->h_half_rad);
	const float tan_v_hd = tanf(fcam->v_half_rad);
	const float classic_frame_w = (snap->classic_w > 0) ? (float)snap->classic_w : 320.0f;
	const float classic_frame_h = (snap->classic_h > 0) ? (float)snap->classic_h : 200.0f;
	const float classic_viewport_w = snap->camera.viewport_frac_w * classic_frame_w;
	const float classic_viewport_h = snap->camera.viewport_frac_h * classic_frame_h;

	if (tan_h_hd <= 0.0f || tan_v_hd <= 0.0f || tan_h_classic <= 0.0f || tan_v_classic <= 0.0f ||
		classic_viewport_w <= 0.0f || classic_viewport_h <= 0.0f)
		return false;
	const bool d3d_sprite_convention = convention == TIE_FLIGHT_LEGACY_RENDER_TIE98_D3D;

	/* Construct world corners from the camera's right/down basis at a
	 * constant eye depth. */
	float cam_rows[9]; /* world→eye rows: 0 = right, 1 = down, 2 = fwd */
	TieRenderMath_QuaternionToMat3(snap->camera.ori, cam_rows);
	const float* campos = fcam->camera.pos;

	/* Counting-sort the billboard indices by species_idx so same-atlas
	 * quads submit consecutively — the scene batches consecutive
	 * (texture, blend) runs into one draw. */
	uint8_t sorted_idx[TIE_MAX_BILLBOARDS];
	{
		uint16_t bucket_count[256] = { 0 };
		for (uint16_t i = 0; i < snap->billboard_count; ++i)
			++bucket_count[snap->billboards[i].species_idx];
		uint16_t bucket_pos[256];
		uint16_t running = 0;
		for (int sp = 0; sp < 256; ++sp) {
			bucket_pos[sp] = running;
			running = (uint16_t)(running + bucket_count[sp]);
		}
		for (uint16_t i = 0; i < snap->billboard_count; ++i) {
			uint8_t sp = snap->billboards[i].species_idx;
			sorted_idx[bucket_pos[sp]++] = (uint8_t)i;
		}
	}

	/* Motion-blur velocity context: each quad's previous-frame corners
	 * shift by its PARENT flight object's frame displacement (the
	 * sprite rides its parent rigidly). Unmatched parents keep prev =
	 * current — the velocity prepass then stamps pure camera-induced
	 * motion, same as before. The camera_blur cur/prev projection
	 * choice moved into the scene's velocity VS (post.mb_camera_blur). */
	const bool vel_on = mb && mb->enabled && mb->prev && mb->prev_index;
	static int slot_to_flight[TIE_MAX_FLIGHT_OBJECTS];
	if (vel_on) {
		for (int sl = 0; sl < TIE_MAX_FLIGHT_OBJECTS; ++sl)
			slot_to_flight[sl] = -1;
		for (uint16_t i = 0; i < snap->flight_count; ++i) {
			uint16_t sl = snap->flights[i].slot;
			if (sl < TIE_MAX_FLIGHT_OBJECTS)
				slot_to_flight[sl] = (int)i;
		}
	}

	int submitted = 0;

	for (uint16_t k = 0; k < snap->billboard_count; ++k) {
		const TieBillboardState* b = &snap->billboards[sorted_idx[k]];
		if (b->species_idx == 0)
			continue;

		const TieFlightSpriteEntry* cache = TieFlightSpriteCache_Resolve(fb->sprites, b->species_idx);
		if (!cache)
			return false;

		if (b->bitmap_idx >= cache->atlas->frame_count) {
			Aeron_RequestFatalError("Flight Asset Error",
									"billboard bitmap index exceeds its selected sprite atlas");
			return false;
		}
		const TieScene2dRect* frame = &cache->atlas->frames[b->bitmap_idx];

		int page_w = 0, page_h = 0;
		if (!TieFlightSpriteEntry_PageSize(cache, b->bitmap_idx, &page_w, &page_h)) {
			Aeron_RequestFatalError("Flight Asset Error", "billboard frame refers to an invalid atlas page");
			return false;
		}
		const float atlas_w = (float)page_w;
		const float atlas_h = (float)page_h;
		const float u0 = frame->x / atlas_w;
		const float v0 = frame->y / atlas_h;
		const float u1 = (frame->x + frame->w) / atlas_w;
		const float v1 = (frame->y + frame->h) / atlas_h;

		/* Classic sprite_w/sprite_h: the atlas's per-frame size, which
		 * stays in classic pixels when the atlas is upscaled. */
		const float sprite_native_w = TieFlightSprite_ClassicSize(cache->atlas, b->bitmap_idx, 0);
		const float sprite_native_h = TieFlightSprite_ClassicSize(cache->atlas, b->bitmap_idx, 1);

		/* Engine BAM is a 16-bit binary angle (full circle = 2^16). */
		const float angle = (float)b->rotation_bam * (2.0f * 3.14159265358979f / 65536.0f);
		const float ca = cosf(angle);
		const float sa = sinf(angle);

		/* Software ROTSCALE rotates around the authored XACT anchor.
		 * TIE98 D3D ignores XACT and centers its generated quad. */
		const float cox =
			d3d_sprite_convention ? -0.5f * sprite_native_w : TieFlightSprite_Anchor(cache->atlas, b->bitmap_idx, 0);
		const float coy0 =
			d3d_sprite_convention ? 0.5f * sprite_native_h : TieFlightSprite_Anchor(cache->atlas, b->bitmap_idx, 1);

		/* Image-space corners around the anchor (classic pixels, math
		 * +Y up): TL, TR, BR, BL — a perimeter loop for the fan. */
		const float img_x[4] = { cox, cox + sprite_native_w, cox + sprite_native_w, cox };
		const float img_y[4] = { coy0, coy0, coy0 - sprite_native_h, coy0 - sprite_native_h };
		const float left_u = d3d_sprite_convention ? u1 : u0;
		const float right_u = d3d_sprite_convention ? u0 : u1;
		const float cuv[4][2] = { { left_u, v0 }, { right_u, v0 }, { right_u, v1 }, { left_u, v1 } };

		/* Per-classic-pixel → HD-NDC factor (dual-FoV) at the engine's
		 * calcscale-derived sprite size (pixel_scale_q8 / 256). */
		const float pixel_scale = (float)b->pixel_scale_q8;
		const float pix2ndc_x = pixel_scale * 2.0f * tan_h_classic / (256.0f * classic_viewport_w * tan_h_hd);
		const float pix2ndc_y = pixel_scale * 2.0f * tan_v_classic / (256.0f * classic_viewport_h * tan_v_hd);

		float pw[3];
		AeronWorld_LocalI32(fcam->origin_world, b->world_pos, pw);

		/* Sprite eye depth (camera-forward row); NDC offsets convert
		 * to world offsets at this depth. Behind-camera sprites were
		 * clipped by the old path; skip them. */
		const float dp[3] = { pw[0] - campos[0], pw[1] - campos[1], pw[2] - campos[2] };
		const float z_eye = cam_rows[6] * dp[0] + cam_rows[7] * dp[1] + cam_rows[8] * dp[2];
		if (z_eye <= 1e-4f)
			continue;

		/* Flat-object depth bias — forward by ~the parent's bounding-
		 * sphere radius, replicating classic's flat-inside-mesh-bbox
		 * rule (xtrans2.c:488). bound_hwidth is engine raw units;
		 * the classic half scale converts it to native view units. */
		const float bias_world = (float)b->bound_hwidth * TIE_CLASSIC_VERTEX_TO_WORLD_UNITS;

		/* Remastered explosions are drawn from their state after this loop (TieExplosion_SubmitAll). */
		if (b->species_idx >= TIE_SPECIES_FIRST_EFFECT && b->species_idx <= TIE_SPECIES_LAST_EFFECT) {
			float explosion_scale = 1.0f;
			const int flipbook = TieRemasteredExplosions_Flipbook(b->species_idx, &explosion_scale);
			if (flipbook >= 0) {
				TieExplosion_Touch(fb, b, flipbook, explosion_scale, cache, pix2ndc_x * tan_h_hd * z_eye,
								   pix2ndc_y * tan_v_hd * z_eye, bias_world);
				continue;
			}
		}

		/* Previous-frame displacement from the parent object. */
		float prev_delta[3] = { 0.0f, 0.0f, 0.0f };
		if (vel_on) {
			const int ci = (b->parent_slot < TIE_MAX_FLIGHT_OBJECTS) ? slot_to_flight[b->parent_slot] : -1;
			if (ci >= 0) {
				const int pj = mb->prev_index[ci];
				if (pj >= 0) {
					AeronWorld_DeltaI32(mb->prev->flights[pj].world_pos, snap->flights[ci].world_pos,
										prev_delta);
				}
			}
		}

		const float e = TieFlightBillboards_EmissiveForBillboard(b->parent_kind, b->genus);

		AeronSceneBillboardDesc d;
		memset(&d, 0, sizeof d);
		d.texture = TieFlightSpriteEntry_Texture(cache, b->bitmap_idx);
		d.blend = AERON_SCENE_BILLBOARD_BLEND_ALPHA;
		d.stage = AERON_SCENE_BILLBOARD_STAGE_OVERLAY;
		d.depth_bias_view = bias_world;
		if (!d.texture) {
			Aeron_RequestFatalError("Flight Asset Error", "billboard frame refers to an invalid atlas page");
			return false;
		}

		float prev_corners[4][3];
		for (int c = 0; c < 4; ++c) {
			/* Reflection matrix, then classic px → NDC, then NDC → eye
			 * offsets on the camera right/down rows at z_eye (eye
			 * y-down: ndc_y = −eye_y / (tan_v·z)). */
			const float rx = ca * img_x[c] + sa * img_y[c];
			const float ry = sa * img_x[c] - ca * img_y[c];
			const float ndc_x = rx * pix2ndc_x;
			const float ndc_y = ry * pix2ndc_y;
			const float ex = ndc_x * tan_h_hd * z_eye;
			const float ey = -ndc_y * tan_v_hd * z_eye;
			for (int j = 0; j < 3; ++j) {
				d.corners[c][j] = pw[j] + cam_rows[0 * 3 + j] * ex + cam_rows[1 * 3 + j] * ey;
				prev_corners[c][j] = d.corners[c][j] + prev_delta[j];
			}
			d.uv[c][0] = cuv[c][0];
			d.uv[c][1] = cuv[c][1];
			d.colors[c][0] = d.colors[c][1] = d.colors[c][2] = e;
			d.colors[c][3] = 1.0f;
		}
		d.prev_corners = prev_corners;
		AeronScene_AddBillboard(scene, &d);
		++submitted;
	}

	submitted += TieExplosion_SubmitAll(fb, scene, cam_rows, campos, fcam->origin_world);
	return submitted > 0;
}
