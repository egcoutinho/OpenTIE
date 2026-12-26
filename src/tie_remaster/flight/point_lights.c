#include "tie_remaster/flight/point_lights.h"

#include "aeron/asset/opt_model.h"
#include "aeron/scene/world.h"
#include "tie_remaster/flight/cockpit3d.h"
#include "tie_remaster/flight/remastered_bolts.h"
#include "tie_remaster/flight/remastered_explosions.h"
#include "tie_remaster/flight/render_math.h"
#include "tie_remaster/scene2d/srgb_math.h"
#include "tie_runtime/snapshot/snapshot.h"

#include <math.h>
#include <string.h>

typedef struct TieProjectileLightSource {
	uint8_t species;
	float srgb[3];
	float intensity;
} TieProjectileLightSource;

enum { TIE98_EXPLOSION_LIGHT_MULTIPLIER = 8 };

static const float explosion_srgb[3] = { 0.9f, 0.5f, 0.2f };
static const float ion_srgb[3] = { 0.2f, 0.2f, 1.0f };

static const TieProjectileLightSource k_projectile_sources[] = {
	/* LASERR.OPT / TLASERR.OPT */
	{ TIE_SPECIES_PROJECTILE_REBEL_LASER, { 1.0f, 0.2f, 0.0f }, 200.0f },
	{ TIE_SPECIES_PROJECTILE_REBEL_TURBOLASER, { 1.0f, 0.2f, 0.0f }, 200.0f },
	/* LASERG.OPT / TLASERG.OPT */
	{ TIE_SPECIES_PROJECTILE_IMPERIAL_LASER, { 0.0f, 1.0f, 0.2f }, 200.0f },
	{ TIE_SPECIES_PROJECTILE_IMPERIAL_TURBOLASER, { 0.0f, 1.0f, 0.2f }, 200.0f },
	/* LASERB.OPT / TLASERB.OPT */
	{ TIE_SPECIES_PROJECTILE_ION_CANNON, { 0.2f, 0.2f, 1.0f }, 200.0f },
	{ TIE_SPECIES_PROJECTILE_TURBO_ION_CANNON, { 0.2f, 0.2f, 1.0f }, 200.0f },
	/* MISSILEB.OPT / MISSILER.OPT */
	{ TIE_SPECIES_PROJECTILE_PROTON_TORPEDO, { 0.4f, 0.2f, 1.0f }, 250.0f },
	{ TIE_SPECIES_PROJECTILE_CONCUSSION_MISSILE, { 1.0f, 0.4f, 0.2f }, 250.0f },
	/* TIE98 aliases of the first turbo-laser and warhead assets. */
	{ TIE_SPECIES_PROJECTILE_REBEL_TURBOLASER_2, { 1.0f, 0.2f, 0.0f }, 200.0f },
	{ TIE_SPECIES_PROJECTILE_IMPERIAL_TURBOLASER_2, { 0.0f, 1.0f, 0.2f }, 200.0f },
	{ TIE_SPECIES_PROJECTILE_TURBO_ION_CANNON_2, { 0.2f, 0.2f, 1.0f }, 200.0f },
	{ TIE_SPECIES_PROJECTILE_ADVANCED_PROTON_TORPEDO, { 0.4f, 0.2f, 1.0f }, 250.0f },
	{ TIE_SPECIES_PROJECTILE_ADVANCED_CONCUSSION_MISSILE, { 1.0f, 0.4f, 0.2f }, 250.0f },
	/* BOMB.OPT, MISSILEY.OPT, and MISSILEP.OPT. */
	{ TIE_SPECIES_PROJECTILE_SPACE_BOMB, { 1.0f, 0.4f, 0.2f }, 250.0f },
	{ TIE_SPECIES_PROJECTILE_HEAVY_ROCKET, { 1.0f, 0.8f, 0.1f }, 250.0f },
	{ TIE_SPECIES_PROJECTILE_MAGNETIC_PULSE, { 1.0f, 0.2f, 1.0f }, 250.0f },
	{ TIE_SPECIES_PROJECTILE_MAGNETIC_PULSE_2, { 1.0f, 0.2f, 1.0f }, 250.0f },
	{ TIE_SPECIES_PROJECTILE_MAGNETIC_PULSE_3, { 1.0f, 0.2f, 1.0f }, 250.0f },
};

static struct {
	TieFlightPointLightParams live;
	TieFlightPointLightParams defaults;
	uint32_t generated_count;
	uint32_t valid_count;
	uint32_t invalid_count;
	uint32_t overflow_count;
	AeronSceneClusteredLightStats scene_stats;
} g_point_lights;

float TieFlightPointLights_SourceexplosionIntensity(uint8_t species, uint8_t animation_frame,
													uint8_t damage_state) {
	float intensity = 16.0f;
	if (species >= TIE_SPECIES_BIG_EXPLOSION_1 && species <= TIE_SPECIES_BIG_EXPLOSION_4) {
		switch (animation_frame) {
			case 2:
			case 9:
				intensity = 192.0f;
				break;
			case 3:
			case 5:
			case 6:
			case 7:
			case 8:
				intensity = 320.0f;
				break;
			case 4:
				intensity = 480.0f;
				break;
			case 10:
				intensity = 96.0f;
				break;
			case 11:
				intensity = 48.0f;
				break;
			default:
				break;
		}
		if (damage_state >= 4)
			intensity *= (float)(((int)damage_state + 4) >> 2);
	} else if (species == TIE_SPECIES_DEFLECTOR_SPARKLE || species == TIE_SPECIES_ION_SPARKLE) {
		switch (animation_frame) {
			case 2:
				intensity = 24.0f;
				break;
			case 3:
				intensity = 48.0f;
				break;
			case 4:
				intensity = 32.0f;
				break;
			default:
				break;
		}
	}
	return intensity;
}

static const TieProjectileLightSource* TiePointLights_ProjectileSource(uint8_t species) {
	for (size_t i = 0; i < sizeof k_projectile_sources / sizeof k_projectile_sources[0]; ++i) {
		if (k_projectile_sources[i].species == species)
			return &k_projectile_sources[i];
	}
	return NULL;
}

static void TieFlightPointLights_AppendSource(TieFlightPointLightFrame* frame, const int32_t origin_world[3],
											  const TieFlightObjectState* flight, const float srgb[3],
											  float intensity) {
	if (frame->count >= TIE_FLIGHT_POINT_LIGHT_CAPACITY) {
		frame->dropped_count++;
		return;
	}
	AeronSceneLight* light = &frame->candidates[frame->count++];
	memset(light, 0, sizeof *light);
	AeronWorld_LocalI32(origin_world, flight->world_pos, light->pos);
	light->radius = 50.0f * intensity;
	for (int channel = 0; channel < 3; ++channel)
		light->color[channel] = TieScene2dSrgb_ToLinear(srgb[channel]) * intensity;
}

void TieFlightPointLights_Init(const TieFlightPointLightParams* params) {
	if (!params)
		return;
	memset(&g_point_lights, 0, sizeof g_point_lights);
	g_point_lights.live = *params;
	g_point_lights.defaults = *params;
}

void TieFlightPointLights_GetParams(TieFlightPointLightParams* out) {
	if (out)
		*out = g_point_lights.live;
}

void TieFlightPointLights_SetParams(const TieFlightPointLightParams* in) {
	if (in)
		g_point_lights.live = *in;
}

void TieFlightPointLights_GetDefaultParams(TieFlightPointLightParams* out) {
	if (out)
		*out = g_point_lights.defaults;
}

static void TieFlightPointLights_AppendTrainingHeadlight(TieFlightPointLightFrame* frame,
														 const TieSnapshot* snapshot,
														 const int32_t origin_world[3]) {
	if (!g_point_lights.live.training_headlight_enabled || !snapshot->hud.training.active)
		return;

	const uint16_t player_slot = snapshot->hud.training.player_object_slot;
	const TieFlightObjectState* player = NULL;
	for (uint16_t i = 0; i < snapshot->flight_count; ++i) {
		if (snapshot->flights[i].slot == player_slot) {
			player = &snapshot->flights[i];
			break;
		}
	}
	if (!player)
		return;

	float rotation[9];
	TieRenderMath_QuaternionToMat3(player->ori, rotation);
	const float forward[3] = { rotation[1], rotation[4], rotation[7] };
	const TieFlightPointLightParams* params = &g_point_lights.live;
	AeronSceneLight* light = &frame->candidates[frame->count++];
	memset(light, 0, sizeof *light);
	AeronWorld_LocalI32(origin_world, player->world_pos, light->pos);
	for (int axis = 0; axis < 3; ++axis)
		light->pos[axis] +=
			forward[axis] * params->training_headlight_nose_offset_m * AERON_OPT_UNITS_PER_METER;
	light->radius = params->training_headlight_range_m * AERON_OPT_UNITS_PER_METER;
	for (int channel = 0; channel < 3; ++channel) {
		light->color[channel] = TieScene2dSrgb_ToLinear(params->training_headlight_color[channel]) *
								params->training_headlight_intensity;
	}
}

static bool TieFlightPointLights_PrepareFrame(TieFlightPointLightFrame* frame, const TieSnapshot* snapshot,
											  const int32_t origin_world[3]) {
	if (!frame)
		return false;
	memset(frame, 0, sizeof *frame);
	return g_point_lights.live.enabled && snapshot && origin_world;
}

/* The light of a Remastered shot. In the main view (`primary`) it is shown at the exposure of the 3D cockpit, as that
 * of the explosions. There, the player's own shots don't light the cabin that they start beside: it would flash for
 * one frame, so TieFlightCockpit3d_Submit lights it for them. Returns false when the shot has no Remastered model. */
#define OWN_SHOT_DARK_M 10.0f /* no light nearer to the eye than this, and all of it from twice as far */

static bool TieFlightPointLights_AppendBolt(TieFlightPointLightFrame* frame, const TieSnapshot* snapshot,
											const int32_t origin_world[3], const TieFlightObjectState* shot,
											const TieProjectileLightSource* source, bool primary) {
	float position[3], warhead[3];
	AeronWorld_LocalI32(origin_world, shot->world_pos, position);
	for (int c = 0; c < 3; ++c)
		warhead[c] = TieScene2dSrgb_ToLinear(source->srgb[c]) * source->intensity;
	AeronSceneLight light;
	if (!TieRemasteredBolts_Light(shot, position, warhead, &light))
		return false;
	float gain = 1.0f;
	if (primary && TieFlightCockpit3d_Active(snapshot)) {
		gain = TieFlightCockpit3d_LightGain();
		if (shot->source_slot == snapshot->camera.target_obj_slot) {
			/* The nearest point of the bolt to the eye, which is the scene's origin. */
			float along = 0.0f, length_sq = 0.0f, distance_sq = 0.0f;
			for (int axis = 0; axis < 3; ++axis) {
				along -= light.pos[axis] * light.half_axis[axis];
				length_sq += light.half_axis[axis] * light.half_axis[axis];
			}
			const float at = length_sq > 0.0f ? fmaxf(-1.0f, fminf(1.0f, along / length_sq)) : 0.0f;
			for (int axis = 0; axis < 3; ++axis) {
				const float d = light.pos[axis] + at * light.half_axis[axis];
				distance_sq += d * d;
			}
			const float distance_m = sqrtf(distance_sq) / AERON_OPT_UNITS_PER_METER;
			gain *= fmaxf(0.0f, fminf(1.0f, distance_m / OWN_SHOT_DARK_M - 1.0f));
		}
	}
	if (gain <= 0.0f)
		return true;
	if (frame->count >= TIE_FLIGHT_POINT_LIGHT_CAPACITY) {
		frame->dropped_count++;
		return true;
	}
	for (int c = 0; c < 3; ++c)
		light.color[c] *= gain;
	frame->physical[frame->count] = true;
	frame->candidates[frame->count++] = light;
	return true;
}

/* `shooters`: NULL for the shots of every craft, or the two slots whose shots count. `primary`: for the main view. */
static void TieFlightPointLights_AppendDynamicSources(TieFlightPointLightFrame* frame,
													  const TieSnapshot* snapshot,
													  const int32_t origin_world[3],
													  const uint16_t* shooters, bool primary) {
	for (uint16_t i = 0; i < snapshot->flight_count; ++i) {
		const TieFlightObjectState* flight = &snapshot->flights[i];
		if (flight->genus == TIE_GENUS_EXPLOSION) {
			/* A Remastered big explosion or ember has the light of its clip (TieFlightBillboards_AddLights). */
			const bool big =
				flight->ship_idx >= TIE_SPECIES_BIG_EXPLOSION_1 && flight->ship_idx <= TIE_SPECIES_BIG_EXPLOSION_4;
			const bool ember = flight->ship_idx == TIE_SPECIES_EMBER_1 || flight->ship_idx == TIE_SPECIES_EMBER_2;
			float scale;
			if ((big || ember) && TieRemasteredExplosions_Flipbook(flight->ship_idx, &scale) >= 0)
				continue;
			const float intensity = TieFlightPointLights_SourceexplosionIntensity(
										flight->ship_idx, flight->anim_frame, flight->damage_state) *
									(float)TIE98_EXPLOSION_LIGHT_MULTIPLIER;
			TieFlightPointLights_AppendSource(
				frame, origin_world, flight,
				flight->ship_idx == TIE_SPECIES_ION_SPARKLE ? ion_srgb : explosion_srgb, intensity);
			continue;
		}
		if (flight->genus != TIE_GENUS_PROJECTILE_PLAYER && flight->genus != TIE_GENUS_PROJECTILE_NPC)
			continue;
		if (shooters && flight->source_slot != shooters[0] && flight->source_slot != shooters[1])
			continue;
		const TieProjectileLightSource* source = TiePointLights_ProjectileSource(flight->ship_idx);
		if (source && !TieFlightPointLights_AppendBolt(frame, snapshot, origin_world, flight, source, primary))
			TieFlightPointLights_AppendSource(frame, origin_world, flight, source->srgb, source->intensity);
	}
}

void TieFlightPointLights_Derive(TieFlightPointLightFrame* frame, const TieSnapshot* snapshot,
								 const int32_t origin_world[3]) {
	if (!TieFlightPointLights_PrepareFrame(frame, snapshot, origin_world))
		return;
	TieFlightPointLights_AppendDynamicSources(frame, snapshot, origin_world, NULL, /*primary=*/false);
}

void TieFlightPointLights_DeriveTarget(TieFlightPointLightFrame* frame, const TieSnapshot* snapshot,
									   const int32_t origin_world[3], uint16_t target_slot,
									   uint16_t player_slot) {
	if (!TieFlightPointLights_PrepareFrame(frame, snapshot, origin_world))
		return;
	const uint16_t shooters[2] = { target_slot, player_slot };
	TieFlightPointLights_AppendDynamicSources(frame, snapshot, origin_world, shooters, /*primary=*/false);
}

void TieFlightPointLights_DerivePrimaryView(TieFlightPointLightFrame* frame, const TieSnapshot* snapshot,
											const int32_t origin_world[3]) {
	if (!TieFlightPointLights_PrepareFrame(frame, snapshot, origin_world))
		return;

	/* The remaster-only training aid is inserted first so scene-effect
	 * overflow cannot discard the light needed to navigate the course. */
	TieFlightPointLights_AppendTrainingHeadlight(frame, snapshot, origin_world);
	TieFlightPointLights_AppendDynamicSources(frame, snapshot, origin_world, NULL, /*primary=*/true);
}

/* Aeron's point lights are physical: color / max(d, source_radius)^2, with
 * Lambert diffuse divided by pi. TIE's values were tuned for the classic
 * law, color * 0.5 / max(d, min_distance) with the brightest channel capped
 * at contrib_cap, which is flat out to a distance K (min_distance, or where
 * the cap stops binding). A sphere of radius K and color * 0.5 * K * pi has
 * the same flat core; past K the light falls as 1/d^2 instead of 1/d. */
static void TieFlightPointLights_ToPhysical(AeronSceneLight* light, const TieFlightPointLightParams* params) {
	const float peak = fmaxf(light->color[0], fmaxf(light->color[1], light->color[2]));
	float knee = params->min_distance;
	if (params->contrib_cap > 0.0f)
		knee = fmaxf(knee, 0.5f * peak / params->contrib_cap);
	light->source_radius = knee;
	for (int channel = 0; channel < 3; ++channel)
		light->color[channel] *= 0.5f * knee * 3.14159265f;
}

uint32_t TieFlightPointLights_Submit(AeronScene3D* scene, TieFlightPointLightFrame* frame,
									 bool publish_stats) {
	if (!scene || !frame)
		return 0;
	const uint32_t generated_count = frame->count + frame->dropped_count;
	uint32_t valid_count = 0;
	for (uint32_t i = 0; i < frame->count; ++i) {
		AeronSceneLight light = frame->candidates[i];
		for (int channel = 0; channel < 3; ++channel)
			light.color[channel] *= g_point_lights.live.scale;
		light.radius *= g_point_lights.live.range_scale;
		if (!frame->physical[i])
			TieFlightPointLights_ToPhysical(&light, &g_point_lights.live);
		const float luminance =
			0.2126f * light.color[0] + 0.7152f * light.color[1] + 0.0722f * light.color[2];
		if (!(light.radius > 0.0f) || !(luminance > 0.0f) || !isfinite(light.radius) ||
			!isfinite(luminance) || !isfinite(light.pos[0]) || !isfinite(light.pos[1]) ||
			!isfinite(light.pos[2]) || !isfinite(light.color[0]) || !isfinite(light.color[1]) ||
			!isfinite(light.color[2])) {
			frame->invalid_count++;
			continue;
		}
		frame->candidates[valid_count++] = light;
	}
	frame->count = valid_count;

	uint32_t accepted = 0;
	for (uint32_t i = 0; i < valid_count; ++i)
		accepted += (uint32_t)AeronScene_AddLight(scene, &frame->candidates[i]);

	if (publish_stats) {
		g_point_lights.generated_count = generated_count;
		g_point_lights.valid_count = valid_count;
		g_point_lights.invalid_count = frame->invalid_count;
		g_point_lights.overflow_count = frame->dropped_count;
		AeronScene_GetClusteredLightStats(scene, &g_point_lights.scene_stats);
	}
	return accepted;
}

bool TieFlightPointLights_ConfigureScene(AeronScene3D* scene) {
	if (!scene)
		return false;
	const TieFlightPointLightParams* params = &g_point_lights.live;
	return AeronScene_SetClusteredLights(scene, &(AeronSceneClusteredLightDesc) {
													.depth_slices = (uint32_t)params->cluster_depth_slices,
													.debug_view = params->cluster_debug,
												}) != 0;
}

void TieFlightPointLights_CaptureSceneStats(const AeronScene3D* scene) {
	AeronScene_GetClusteredLightStats(scene, &g_point_lights.scene_stats);
}

void TieFlightPointLights_GetStats(TieFlightPointLightStats* out) {
	if (!out)
		return;
	memset(out, 0, sizeof *out);
	out->generated_count = g_point_lights.generated_count;
	out->valid_count = g_point_lights.valid_count;
	out->invalid_count = g_point_lights.invalid_count;
	out->candidate_overflow_count = g_point_lights.overflow_count;
	out->scene = g_point_lights.scene_stats;
}
