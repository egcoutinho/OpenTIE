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
#include "aeron/asset/opt_model.h"
#include "aeron/log.h"
#include "aeron/render.h"
#include "aeron/scene/billboard.h"
#include "aeron/scene/flipbook_pool.h"
#include "aeron/scene/present.h"
#include "aeron/scene/sprites.h"
#include "aeron/scene/world.h"

#include "tie_remaster/flight/cockpit3d.h"
#include "tie_remaster/flight/point_lights.h"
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

/* Puffs of fire are born by a small emitter. Its values are OpenXWA's (effects.yaml: fragment_trail for an ember,
 * breach_fire for a hull breach). Lengths, speeds and sizes are multiples of a unit, which is the scene length the
 * caller gives with each call: an ember's picture width, or a metre of OpenXWA's world. */
typedef struct TieEmitterParams {
	float rate_per_s, life_s;
	float inherit;                 /* the share of the source's velocity the puffs take */
	float drag;
	float cone_rad;                /* half angle around the axis; used when the emitter has an axis */
	float speed_min, speed_max;
	float dist_min, dist_max;      /* the distance from the source where a puff is born, along its direction */
	float spread;                  /* the radius of the disc across the axis where a puff is born */
	float size_start, size_end;
	float opacity_start_min, opacity_start_max, opacity_end;
	float color_start_min[3], color_start_max[3], color_end[3];
} TieEmitterParams;

/* The fire trail of an ember: its unit is the ember's picture width, OpenXWA's metres divided by its burning
 * fragment's 0.586 m. It goes in every direction. */
static const TieEmitterParams k_ember_trail = {
	156.25f, 0.312f, 0.5f, 0.0211864f, 0.0f, 11.91f, 21.18f, 0.375f, 0.667f, 0.0f, 2.667f, 0.1333f,
	1.0f, 1.0f, 0.1f, { 1.0f, 0.447988f, 0.0331048f }, { 1.0f, 0.447988f, 0.0331048f }, { 0.214041f, 0.0f, 0.0f }
};
#define TIE_TRAIL_EMIT_S 1.576f /* the trail stops this long after the ember is first seen */
#define TIE_TRAIL_BIRTHS_PER_FRAME 512

/* The fire jet of a hull breach: its unit is a metre of OpenXWA's world in scene units. It flies in a 10 degree
 * cone around the direction of the breach. */
static const TieEmitterParams k_fire_jet = {
	156.25f, 0.628f, 1.0f, 0.0f, 0.174533f, 7.75871f, 38.7935f, 0.244141f, 1.2207f, 0.610352f, 0.53125f, 5.67658f,
	0.65f, 0.95f, 0.0f, { 0.603827f, 0.100482f, 0.00393594f }, { 1.0f, 0.692071f, 0.100482f },
	{ 0.0331048f, 0.0331048f, 0.0331048f }
};
#define TIE_JET_EMIT_MIN_S 0.944f /* how long a jet runs: OpenXWA picks a time between these */
#define TIE_JET_EMIT_MAX_S 2.204f
#define TIE_JET_SIZE_SCALE 1.0f /* the jet's size, as a multiple of OpenXWA's metres; tune here */

typedef struct TieExplosionState {
	bool active;
	bool seen;                /* the engine drew it in this Submit */
	bool attached;            /* the engine still draws it; a ghost is not */
	uint8_t species, parent_kind, last_idx;
	uint16_t parent_slot;
	bool sized;               /* its size comes from the craft that blew up, fixed at its start */
	float light_scale;        /* how many times brighter a large craft's explosion is */
	bool ember;               /* a flying burning fragment: its clip spans its life and it has no ghost */
	float life_s;             /* an ember's life from its first sight, in seconds */
	uint16_t last_ticks;      /* an ember's death_ticks at the last sighting */
	float emit_carry;         /* the fraction of a puff not born yet */
	bool jet;                 /* a hull breach: the spark also gives a jet of fire */
	bool jet_has_axis;
	uint16_t jet_slot, jet_id; /* the craft that was hit */
	float jet_off[3];         /* the breach, in the craft's frame, scene units from its centre */
	float jet_dir[3];         /* outward direction in the craft's frame, a unit vector */
	int32_t jet_craft_pos[3]; /* the craft's position at its last change */
	uint64_t jet_pos_us;      /* render clock when it last changed */
	float jet_vel[3];         /* the craft's velocity, scene units per second */
	float jet_emit_s;         /* how long the jet runs, from the spark's first sight */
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
	const TieExplosionState* s;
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

static void TieJet_Begin(TieFlightBillboards* fb, TieExplosionState* s, const TieSnapshot* snap, uint32_t packed);

/* How many times brighter the engine makes the light of a large explosion (TIE98's local lights, tie.c:2622). */
static float TieExplosion_LightScale(const TieSnapshot* snap, const TieBillboardState* b) {
	if (b->parent_kind != TIE_BILLBOARD_FLIGHT)
		return 1.0f;
	for (uint16_t i = 0; i < snap->flight_count; ++i) {
		const TieFlightObjectState* flight = &snap->flights[i];
		if (flight->slot == b->parent_slot)
			return flight->damage_state >= 4 ? (float)((flight->damage_state + 4) >> 2) : 1.0f;
	}
	return 1.0f;
}

/* Called for each big-explosion or sparks billboard of the snapshot that has a flipbook, in place of queueing it. */
static void TieExplosion_Touch(TieFlightBillboards* fb, const TieSnapshot* snap, const TieBillboardState* b,
							   int flipbook, float scale, const TieFlightSpriteEntry* entry, float kx, float ky,
							   float bias_world) {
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
		s->light_scale = TieExplosion_LightScale(snap, b);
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
		if (b->species_idx == TIE_SPECIES_DEFLECTOR_SPARKLE && (b->source_extent >> 24) != 0)
			TieJet_Begin(fb, s, snap, b->source_extent);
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
	if (b->drawn) /* outside the view the engine gives no roll: keep the last one */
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

/* The craft a jet follows, if it is still there and alive. Once it blows up the engine turns its slot into the
 * explosion sprite with the same id, so an explosion, debris or a running death timer ends the jet. */
static const TieFlightObjectState* TieJet_Craft(const TieSnapshot* snap, const TieExplosionState* s) {
	for (uint16_t i = 0; i < snap->flight_count; ++i) {
		const TieFlightObjectState* f = &snap->flights[i];
		if (f->slot != s->jet_slot || (uint16_t)f->id != s->jet_id)
			continue;
		if (f->genus == TIE_GENUS_EXPLOSION || f->genus == TIE_GENUS_DEBRIS || f->death_timer > 0)
			return NULL;
		return f;
	}
	return NULL;
}

/* The jet of a spark that opened a hull (the packed value is the capture's source_extent): the craft that was
 * hit, where on it, how long the jet runs and which way it points. The place and the direction are kept in the
 * craft's own frame, so the jet turns with the craft. No craft found: no jet. */
static void TieJet_Begin(TieFlightBillboards* fb, TieExplosionState* s, const TieSnapshot* snap, uint32_t packed) {
	s->jet_slot = (uint16_t)((packed >> 16) & 255u);
	s->jet_id = (uint16_t)(packed & 0xFFFFu);
	const TieFlightObjectState* craft = TieJet_Craft(snap, s);
	if (!craft)
		return;
	s->jet = true;
	s->jet_emit_s = TIE_JET_EMIT_MIN_S + TieTrail_Random(fb) * (TIE_JET_EMIT_MAX_S - TIE_JET_EMIT_MIN_S);
	float r[9], d[3];
	TieRenderMath_QuaternionToMat3(craft->ori, r); /* craft to world: the columns are the craft's axes */
	AeronWorld_DeltaI32(s->pos, craft->world_pos, d);
	for (int c = 0; c < 3; ++c)
		s->jet_off[c] = r[c] * d[0] + r[3 + c] * d[1] + r[6 + c] * d[2];
	const float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
	s->jet_has_axis = len > 1.0f;
	for (int c = 0; c < 3; ++c)
		s->jet_dir[c] = s->jet_has_axis ? s->jet_off[c] / len : 0.0f;
	memcpy(s->jet_craft_pos, craft->world_pos, sizeof s->jet_craft_pos);
	s->jet_pos_us = fb->clock_us;
}

/* The jet's source this frame: where the breach is on the moving craft (relative to the ring's anchor), which way
 * it points, and the craft's velocity, measured as a spark's is. */
static void TieJet_Source(const TieFlightBillboards* fb, TieExplosionState* s, const TieFlightObjectState* craft,
						  const int32_t anchor[3], float base[3], float axis[3]) {
	if (memcmp(s->jet_craft_pos, craft->world_pos, sizeof s->jet_craft_pos) != 0) {
		const float dt = (float)(fb->clock_us - s->jet_pos_us) * 1e-6f;
		if (dt > 1e-4f) {
			float d[3];
			AeronWorld_DeltaI32(craft->world_pos, s->jet_craft_pos, d);
			for (int j = 0; j < 3; ++j)
				s->jet_vel[j] = d[j] / dt;
		}
		memcpy(s->jet_craft_pos, craft->world_pos, sizeof s->jet_craft_pos);
		s->jet_pos_us = fb->clock_us;
	}
	float r[9];
	TieRenderMath_QuaternionToMat3(craft->ori, r);
	AeronWorld_DeltaI32(craft->world_pos, anchor, base);
	for (int j = 0; j < 3; ++j) {
		base[j] += r[3 * j] * s->jet_off[0] + r[3 * j + 1] * s->jet_off[1] + r[3 * j + 2] * s->jet_off[2];
		axis[j] = r[3 * j] * s->jet_dir[0] + r[3 * j + 1] * s->jet_dir[1] + r[3 * j + 2] * s->jet_dir[2];
	}
}

/* The puffs of one source for the frame from prev_s to now_s: writes up to `room` births to `out` and returns
 * how many. `base` is the source's place relative to the ring's origin, `vel` its velocity, `axis` the direction
 * of a cone (NULL = every direction), `carry` the fraction of a puff not born yet. */
static int TieEmitter_Emit(TieFlightBillboards* fb, const TieEmitterParams* p, float unit, const float base[3],
						   const float vel[3], const float axis[3], float* carry, double prev_s, double now_s,
						   AeronParticleBirth* out, int room) {
	if (unit <= 0.0f)
		return 0;
	*carry += p->rate_per_s * (float)(now_s - prev_s);
	int n = (int)*carry;
	*carry -= (float)n;
	if (n > room)
		n = room;
	float t1[3] = { 0.0f, 0.0f, 0.0f }, t2[3] = { 0.0f, 0.0f, 0.0f };
	if (axis) { /* two axes across the cone's axis */
		const bool x_small = fabsf(axis[0]) < 0.9f;
		const float h[3] = { x_small ? 1.0f : 0.0f, x_small ? 0.0f : 1.0f, 0.0f };
		t1[0] = axis[1] * h[2] - axis[2] * h[1];
		t1[1] = axis[2] * h[0] - axis[0] * h[2];
		t1[2] = axis[0] * h[1] - axis[1] * h[0];
		const float l = sqrtf(t1[0] * t1[0] + t1[1] * t1[1] + t1[2] * t1[2]);
		for (int j = 0; j < 3; ++j)
			t1[j] /= l;
		t2[0] = axis[1] * t1[2] - axis[2] * t1[1];
		t2[1] = axis[2] * t1[0] - axis[0] * t1[2];
		t2[2] = axis[0] * t1[1] - axis[1] * t1[0];
	}
	const float e = TIE_EXPLOSION_EMISSIVE;
	for (int k = 0; k < n; ++k) {
		AeronParticleBirth* b = &out[k];
		memset(b, 0, sizeof *b);
		b->time = prev_s + (now_s - prev_s) * ((double)k + 0.5) / (double)n;
		float dir[3];
		float cone_cos = 0.0f, cone_phi = 0.0f;
		if (axis) {
			cone_cos = 1.0f - TieTrail_Random(fb) * (1.0f - cosf(p->cone_rad)); /* even over the cone's cap */
			cone_phi = 6.2831853f * TieTrail_Random(fb);
			const float sn = sqrtf(1.0f - cone_cos * cone_cos);
			for (int j = 0; j < 3; ++j)
				dir[j] = axis[j] * cone_cos + (t1[j] * cosf(cone_phi) + t2[j] * sinf(cone_phi)) * sn;
		} else {
			const float z = 2.0f * TieTrail_Random(fb) - 1.0f;
			const float a = 6.2831853f * TieTrail_Random(fb);
			const float r = sqrtf(1.0f - z * z);
			dir[0] = r * cosf(a);
			dir[1] = r * sinf(a);
			dir[2] = z;
		}
		const float speed = unit * (p->speed_min + TieTrail_Random(fb) * (p->speed_max - p->speed_min));
		const float dist = unit * (p->dist_min + TieTrail_Random(fb) * (p->dist_max - p->dist_min));
		float off[3] = { 0.0f, 0.0f, 0.0f };
		if (axis && p->spread > 0.0f) { /* born across a disc, not at a point */
			const float da = 6.2831853f * TieTrail_Random(fb);
			const float dr = unit * p->spread * sqrtf(TieTrail_Random(fb));
			for (int j = 0; j < 3; ++j)
				off[j] = (t1[j] * cosf(da) + t2[j] * sinf(da)) * dr;
		}
		const float back = (float)(now_s - b->time); /* the source has moved on since this puff's moment */
		for (int j = 0; j < 3; ++j) {
			b->position[j] = base[j] - vel[j] * back + off[j] + dir[j] * dist;
			b->velocity[j] = vel[j] * p->inherit + dir[j] * speed;
		}
		b->drag = p->drag;
		b->lifetime = p->life_s;
		b->size_start = p->size_start * unit;
		b->size_end = p->size_end * unit;
		b->size_power = 2.0f;
		b->opacity_start = p->opacity_start_min;
		if (p->opacity_start_max != p->opacity_start_min)
			b->opacity_start += TieTrail_Random(fb) * (p->opacity_start_max - p->opacity_start_min);
		b->opacity_end = p->opacity_end;
		for (int j = 0; j < 3; ++j) {
			float c = p->color_start_min[j];
			if (p->color_start_max[j] != c)
				c += TieTrail_Random(fb) * (p->color_start_max[j] - c);
			b->color_start[j] = c * e;
			b->color_end[j] = p->color_end[j] * e;
		}
	}
	return n;
}

/* Where an explosion is in a scene whose origin is `origin`: its last position, moved on at its last velocity since
 * the engine stopped drawing it. */
static void TieExplosion_Position(const TieFlightBillboards* fb, const TieExplosionState* s, bool live,
								  const int32_t origin[3], float out[3]) {
	AeronWorld_LocalI32(origin, s->pos, out);
	if (!live) {
		const float age = (float)(fb->clock_us - s->seen_us) * 1e-6f;
		for (int j = 0; j < 3; ++j)
			out[j] += s->vel[j] * age;
	}
}

/* Its position and its depth for the camera. False when it is behind the camera. */
static bool TieExplosion_Place(const TieFlightBillboards* fb, const TieExplosionState* s, bool live,
							   const int32_t origin[3], const float cam_rows[9], const float* campos,
							   TieExplosionDraw* out) {
	TieExplosion_Position(fb, s, live, origin, out->pos);
	const float dp[3] = { out->pos[0] - campos[0], out->pos[1] - campos[1], out->pos[2] - campos[2] };
	out->z = cam_rows[6] * dp[0] + cam_rows[7] * dp[1] + cam_rows[8] * dp[2];
	return out->z > 1e-4f;
}

/* Adds the queued explosions to the scene as flat sprites. They draw in the order they are added, so they go
 * farthest first. `emissive` is how bright their pictures are. Returns how many were added. */
static int TieExplosion_AddSprites(AeronScene3D* scene, const AeronFlipbookPool* pool, TieExplosionDraw* q, int n,
								   const float cam_rows[9], float emissive) {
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
		const float e = emissive * (1.0f - q[i].burn);
		d.color[0] = e;
		d.color[1] = q[i].s->ember ? e * 0.7f : e;
		d.color[2] = q[i].s->ember ? 0.0f : e;
		d.color[3] = 1.0f;
		TieExplosion_Corners(q[i].s, q[i].pos, q[i].z, cam_rows, d.corners);
		added += AeronScene_AddFlatSprite(scene, &d) ? 1 : 0;
	}
	return added;
}

/* The moment of its clip that an explosion shows. Returns false when the clip is over. */
static bool TieExplosion_ClipTime(const TieFlightBillboards* fb, const TieExplosionState* s,
								  const AeronFlipbookPool* pool, float* t, float* burn) {
	const float elapsed = (float)(fb->clock_us - s->start_us) * 1e-6f;
	const float duration = AeronFlipbookPool_Duration(pool, s->flipbook);
	*burn = 0.0f;
	if (s->ember) { /* the whole clip plays across the ember's life, then holds its last picture */
		*burn = fminf(elapsed / s->life_s, 1.0f);
		*t = fminf(*burn, 0.999f) * duration;
		return true;
	}
	*t = elapsed + TieExplosion_StartOffset(s->species); /* skips the first picture of a big explosion */
	return *t < duration;
}

/* Queues every active explosion: those the engine drew this frame at their position, the others (ghosts) at
 * their last position moved on at their last velocity. Returns how many were queued. */
static int TieExplosion_SubmitAll(TieFlightBillboards* fb, const TieSnapshot* snap, AeronScene3D* scene,
								  const float cam_rows[9], const float* campos, const int32_t origin[3]) {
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
		const TieFlightObjectState* craft = s->jet ? TieJet_Craft(snap, s) : NULL;
		if (s->jet && !craft)
			s->jet = false; /* the craft is gone: the jet ends here */
		const float elapsed = (float)(fb->clock_us - s->start_us) * 1e-6f;
		float t, burn;
		const bool clip_over = !TieExplosion_ClipTime(fb, s, pool, &t, &burn); /* only a jet outlives its clip */
		if (clip_over && !(s->jet && elapsed < s->jet_emit_s)) { /* the clip and the jet are over */
			s->active = false;
			continue;
		}
		const double edt = fmin(dt_s, (double)elapsed); /* a young ember has no puffs from before it existed */
		const TieEmitterParams* ep = NULL; /* what this state emits, if anything */
		float unit = 0.0f, emit_until = 0.0f;
		if (s->ember && live) {
			ep = &k_ember_trail;
			unit = s->quad_w * s->kx; /* the ember's picture width in the scene */
			emit_until = TIE_TRAIL_EMIT_S;
		} else if (s->jet) {
			ep = &k_fire_jet;
			unit = TIE_JET_SIZE_SCALE * AERON_OPT_UNITS_PER_METER;
			emit_until = s->jet_emit_s;
		}
		if (ring && ep && edt > 0.0 && elapsed < emit_until && nb < TIE_TRAIL_BIRTHS_PER_FRAME) {
			if (!fb->trail_anchored) {
				memcpy(fb->trail_anchor, s->pos, sizeof fb->trail_anchor);
				fb->trail_anchored = true;
			}
			float base[3], axis[3];
			const float* vel = s->vel;
			if (ep == &k_fire_jet) { /* the jet rides on its craft */
				TieJet_Source(fb, s, craft, fb->trail_anchor, base, axis);
				vel = s->jet_vel;
			} else {
				AeronWorld_DeltaI32(s->pos, fb->trail_anchor, base);
			}
			nb += TieEmitter_Emit(fb, ep, unit, base, vel, ep == &k_fire_jet && s->jet_has_axis ? axis : NULL,
								  &s->emit_carry, now_s - edt, now_s, births + nb, TIE_TRAIL_BIRTHS_PER_FRAME - nb);
		}
		if (clip_over)
			continue; /* only the jet is left */
		if (!TieExplosion_Place(fb, s, live, origin, cam_rows, campos, &q[n]))
			continue; /* behind the camera */
		q[n].s = s;
		q[n].t = t;
		q[n].burn = burn;
		++n;
	}
	int added = TieExplosion_AddSprites(scene, pool, q, n, cam_rows, TIE_EXPLOSION_EMISSIVE);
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

/* ---- The light of the big explosions ---------------------------------------------------------------------------
 *
 * OpenXWA's (effects.yaml): a curve over the clip, in the classic game's light units, plus a part that grows with
 * the picture. The engine's own light (point_lights.c) steps through the 11 pictures of the original sprite in a
 * third of a second, while the clip lasts 3 seconds: next to the clip it looks like a strobe. */

typedef struct TieExplosionLightPoint {
	float ms, intensity;
} TieExplosionLightPoint;

#define TIE_LIGHT_POINTS 12

/* The light of the picture group that each species shows (explosions.tsv): 2000, 2001, 2005 and 2002. The colours
 * are linear. */
static const struct {
	float color[3];
	TieExplosionLightPoint curve[TIE_LIGHT_POINTS];
} kExplosionLights[4] = {
#define TIE_LIGHT_CURVE_FIGHTER                                                                                       \
	{                                                                                                                 \
		{ 0, 60 }, { 64, 400 }, { 128, 1000 }, { 192, 1200 }, { 384, 1200 }, { 448, 1000 }, { 512, 800 },             \
			{ 576, 600 }, { 640, 300 }, { 704, 100 }, { 768, 100 }, { 768, 0 }                                        \
	}
	{ { 1.0f, 0.132868f, 0.0f }, TIE_LIGHT_CURVE_FIGHTER },
	{ { 1.0f, 0.132868f, 0.0100228f }, TIE_LIGHT_CURVE_FIGHTER },
	{ { 0.603827f, 0.100482f, 0.0331048f },
	  { { 0, 60 }, { 64, 400 }, { 128, 1000 }, { 192, 1400 }, { 384, 1400 }, { 448, 1200 }, { 512, 1280 },
		{ 576, 1000 }, { 640, 768 }, { 704, 384 }, { 768, 192 }, { 832, 192 } } },
	{ { 0.787412f, 0.132868f, 0.0331048f }, TIE_LIGHT_CURVE_FIGHTER },
#undef TIE_LIGHT_CURVE_FIGHTER
};

/* The intensity per metre of the picture's width: power_w_per_m for a picture 512 pixels wide. */
#define TIE_LIGHT_PER_METRE 1.44f
/* A classic light of intensity 1, 27.5 m away, lights as a classic directional light of brightness 0.5 / distance
 * (point_lights.match_distance_m), and brightness 1 is 300 W/m2 (classic_lighting.illuminance), at the fixed exposure
 * that this renderer's units have. */
#define TIE_LIGHT_MATCH_M 27.5f
#define TIE_LIGHT_ILLUMINANCE 300.0f
#define TIE_LIGHT_EV100 15.0f
#define TIE_LIGHT_SOURCE_RADIUS_M 0.25f
/* point_lights.cockpit_explosion_light_scale and cockpit_explosion_distance_m */
#define TIE_LIGHT_COCKPIT_SCALE 0.02f
#define TIE_LIGHT_COCKPIT_DISTANCE_M 10.0f
/* The cabin gets the light of the explosions this many times stronger, up to this illuminance (4 times the sun's), or
 * it would hardly show. It comes from a light of its own, this far from the eye toward the explosion, whose range ends
 * before anything else. */
#define TIE_LIGHT_CABIN_BOOST 40.0f
#define TIE_LIGHT_CABIN_MAX (4.0f * 3.14159265f)
#define TIE_LIGHT_CABIN_AT_M 12.0f
#define TIE_LIGHT_CABIN_RANGE_M 20.0f

/* The curve's intensity `ms` after the clip's start, between its points; 0 past the last one. */
static float TieExplosion_CurveAt(const TieExplosionLightPoint* curve, float ms) {
	for (int i = 1; i < TIE_LIGHT_POINTS; ++i) {
		const float span = curve[i].ms - curve[i - 1].ms;
		if (ms < curve[i].ms)
			return curve[i - 1].intensity + (curve[i].intensity - curve[i - 1].intensity) * (ms - curve[i - 1].ms) / span;
	}
	return 0.0f;
}

/* How much of its light an explosion gives while the cockpit is drawn: little up to 10 m from the eye, and all of it
 * from 20 m (OpenXWA's fl_cockpit_explosion_light_scale). */
static float TieExplosion_CockpitScale(const float eye[3], const float pos[3]) {
	const float d[3] = { pos[0] - eye[0], pos[1] - eye[1], pos[2] - eye[2] };
	const float metres = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) * AERON_OPT_METERS_PER_UNIT;
	const float s = fminf(fmaxf(metres / TIE_LIGHT_COCKPIT_DISTANCE_M - 1.0f, 0.0f), 1.0f);
	return TIE_LIGHT_COCKPIT_SCALE + (1.0f - TIE_LIGHT_COCKPIT_SCALE) * s;
}

/* Adds the light of `source`, an explosion, for the cabin around `eye`, multiplied by `scale`. */
static void TieExplosion_AddCabinLight(AeronScene3D* scene, const AeronSceneLight* source, const float eye[3],
									   float scale) {
	const float d[3] = { source->pos[0] - eye[0], source->pos[1] - eye[1], source->pos[2] - eye[2] };
	const float distance = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
	const float peak = fmaxf(source->color[0], fmaxf(source->color[1], source->color[2]));
	if (!(distance > 1.0f) || !(peak > 0.0f))
		return;
	const float illuminance = fminf(TIE_LIGHT_CABIN_BOOST * peak / (distance * distance), TIE_LIGHT_CABIN_MAX);
	const float at = TIE_LIGHT_CABIN_AT_M * AERON_OPT_UNITS_PER_METER;
	/* A light fades toward the end of its range by 1 - (distance / range)^4: this gives `illuminance` at the eye. */
	const float reach = TIE_LIGHT_CABIN_AT_M / TIE_LIGHT_CABIN_RANGE_M;
	const float strength = scale * illuminance * at * at / (1.0f - reach * reach * reach * reach);
	AeronSceneLight light;
	memset(&light, 0, sizeof light);
	for (int i = 0; i < 3; ++i) {
		light.pos[i] = eye[i] + d[i] / distance * at;
		light.color[i] = source->color[i] / peak * strength;
	}
	light.source_radius = TIE_LIGHT_SOURCE_RADIUS_M * AERON_OPT_UNITS_PER_METER;
	light.radius = TIE_LIGHT_CABIN_RANGE_M * AERON_OPT_UNITS_PER_METER;
	(void)AeronScene_AddLight(scene, &light);
}

void TieFlightBillboards_AddLights(const TieFlightBillboards* fb, AeronScene3D* scene, const int32_t origin_world[3],
								   const float cockpit_eye[3]) {
	const AeronFlipbookPool* pool = TieRemasteredExplosions_Pool();
	TieFlightPointLightParams params;
	TieFlightPointLights_GetParams(&params);
	if (!fb || !scene || !pool || !params.enabled)
		return;
	const float unit = 0.5f * TIE_LIGHT_MATCH_M * AERON_OPT_UNITS_PER_METER * TIE_LIGHT_ILLUMINANCE *
					   AeronScenePresent_ExposureFromEv100(TIE_LIGHT_EV100) * params.scale;
	/* The cabin's lamp and screens are shown at the metered exposure, so this light is too. */
	const float gain = cockpit_eye ? TieFlightCockpit3d_LightGain() : 1.0f;
	for (int i = 0; i < TIE_EXPLOSION_STATES; ++i) {
		const TieExplosionState* s = &fb->explosions[i];
		float t, burn;
		if (!s->active || s->species < TIE_SPECIES_BIG_EXPLOSION_1 || s->species > TIE_SPECIES_BIG_EXPLOSION_4 ||
			!TieExplosion_ClipTime(fb, s, pool, &t, &burn))
			continue;
		const int kind = s->species - TIE_SPECIES_BIG_EXPLOSION_1;
		float intensity = TieExplosion_CurveAt(kExplosionLights[kind].curve, t * 1000.0f);
		if (!(intensity > 0.0f))
			continue; /* the light ends before the clip */
		intensity *= s->light_scale;
		intensity += TIE_LIGHT_PER_METRE * s->quad_w * s->kx * AERON_OPT_METERS_PER_UNIT;
		AeronSceneLight light;
		memset(&light, 0, sizeof light);
		TieExplosion_Position(fb, s, s->attached, origin_world, light.pos);
		float peak = 0.0f;
		for (int c = 0; c < 3; ++c) {
			light.color[c] = kExplosionLights[kind].color[c] * intensity * unit;
			peak = fmaxf(peak, light.color[c]);
		}
		light.source_radius = TIE_LIGHT_SOURCE_RADIUS_M * AERON_OPT_UNITS_PER_METER;
		/* A large explosion is a large source, which lights nothing more than the sun does (point_lights.contrib_cap). */
		if (s->light_scale > 1.0f)
			light.source_radius = fmaxf(light.source_radius, sqrtf(peak / 3.14159265f));
		float scale = gain;
		if (cockpit_eye) {
			scale *= TieExplosion_CockpitScale(cockpit_eye, light.pos);
			TieExplosion_AddCabinLight(scene, &light, cockpit_eye, scale);
		}
		for (int c = 0; c < 3; ++c)
			light.color[c] *= scale;
		peak *= scale;
		light.radius = sqrtf(peak / AERON_SCENE_LIGHT_CUTOFF) * params.range_scale;
		if (light.radius > light.source_radius)
			(void)AeronScene_AddLight(scene, &light);
	}
}

void TieFlightBillboards_SubmitTarget(const TieFlightBillboards* fb, AeronScene3D* scene,
									  const int32_t origin_world[3], const float cam_pos[3],
									  const float cam_rows[9]) {
	const AeronFlipbookPool* pool = TieRemasteredExplosions_Pool();
	if (!fb || !scene || !pool)
		return;
	TieExplosionDraw q[TIE_EXPLOSION_STATES];
	int n = 0;
	for (int i = 0; i < TIE_EXPLOSION_STATES; ++i) {
		const TieExplosionState* s = &fb->explosions[i];
		if (!s->active || !TieExplosion_ClipTime(fb, s, pool, &q[n].t, &q[n].burn) ||
			!TieExplosion_Place(fb, s, s->attached, origin_world, cam_rows, cam_pos, &q[n]))
			continue;
		q[n++].s = s;
	}
	/* OpenXWA's targeting computer draws the effects' pictures no brighter than they are (hud_cmd.c,
	 * cmd_effect_color). */
	TieExplosion_AddSprites(scene, pool, q, n, cam_rows, 1.0f);
	AeronParticleRing* ring = TieRemasteredExplosions_TrailRing();
	const double now_s = (double)fb->clock_us * 1e-6;
	if (!ring || !fb->trail_anchored || AeronParticleRing_Count(ring, now_s) == 0)
		return;
	AeronSceneParticlesDesc d;
	memset(&d, 0, sizeof d);
	d.ring = ring;
	d.time = now_s;
	d.prev_time = now_s;
	AeronWorld_LocalI32(origin_world, fb->trail_anchor, d.origin);
	AeronScene_AddParticles(scene, &d);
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

		/* An explosion outside the view: only the Remastered ones have a state, which starts now, so that the
		 * targeting computer shows it too and its clip is at the right moment when the pilot turns to it. The size
		 * in the scene is the one that the drawn sprites get below, with the distance cancelled out. */
		if (!b->drawn) {
			float scale = 1.0f;
			const int flipbook = b->species_idx >= TIE_SPECIES_FIRST_EFFECT && b->species_idx <= TIE_SPECIES_LAST_EFFECT
									 ? TieRemasteredExplosions_Flipbook(b->species_idx, &scale)
									 : -1;
			const TieFlightSpriteEntry* sprite =
				flipbook >= 0 ? TieFlightSpriteCache_Resolve(fb->sprites, b->species_idx) : NULL;
			if (sprite) {
				const float size = (float)b->pixel_scale_q8 * (float)b->bound_hwidth * 2.0f / 256.0f;
				TieExplosion_Touch(fb, snap, b, flipbook, scale, sprite, size * tan_h_classic / classic_viewport_w,
								   size * tan_v_classic / classic_viewport_h,
								   (float)b->bound_hwidth * TIE_CLASSIC_VERTEX_TO_WORLD_UNITS);
			}
			continue;
		}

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
				TieExplosion_Touch(fb, snap, b, flipbook, explosion_scale, cache, pix2ndc_x * tan_h_hd * z_eye,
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

	submitted += TieExplosion_SubmitAll(fb, snap, scene, cam_rows, campos, fcam->origin_world);
	return submitted > 0;
}
