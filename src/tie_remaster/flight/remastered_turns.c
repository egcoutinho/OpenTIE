#include "tie_remaster/flight/remastered_turns.h"

#include "tie_runtime/snapshot/snapshot.h"

#include <math.h>

/* 29 ticks of 1/236 s: the time between two turns of the game (anim_updateanimation). */
#define GLIDE_US (29u * 1000000u / 236u)
/* A craft that wasn't drawn for this long starts again at the game's angle. */
#define FORGET_US 500000u
/* A gun that has caught up with its target stays on it. Only a larger jump, in radians, is another target. */
#define TARGET_JUMP 0.1f

typedef struct ShipTurnState {
	float game;  /* the angle that the game has */
	float shown; /* the angle that is drawn */
	uint64_t arrival_us; /* when the drawn one gets there */
	bool has_target;
} ShipTurnState;

typedef struct CraftTurnState {
	uint32_t id;
	const TieRemasteredShip* ship;
	uint64_t time_us;
	ShipTurnState turns[TIE_SHIP_MAX_TURNS];
} CraftTurnState;

static CraftTurnState g_crafts[TIE_MAX_FLIGHT_OBJECTS];

/* The angle of the game, and whether the part follows a target. */
static float ShipTurn_Game(const TieSnapshot* snapshot, const TieFlightObjectState* craft, const TieTurningPart* turn,
						   bool* has_target) {
	*has_target = false;
	if (turn->original >= craft->component_count || !snapshot->flight_components)
		return 0.0f;
	const TieFlightObjectComponent* original = &snapshot->flight_components[craft->component_start + turn->original];
	*has_target = (original->flags & TIE_FLIGHT_COMPONENT_HAS_TARGET) != 0 && !turn->closed;
	const TieModelVec3f target = { original->target[0], original->target[1], original->target[2] };
	/* The snapshot has the angle that the original model is drawn with, which is the opposite of the game's. */
	const uint8_t rotation = (uint8_t)((uint16_t)-original->rotation_angle >> 8);
	return TieTurningPart_Angle(turn, rotation, *has_target ? &target : NULL);
}

/* The shortest way round. */
static float ShipTurn_Wrap(float angle) { return remainderf(angle, 2.0f * 3.14159265358979323846f); }

static void ShipTurn_Advance(ShipTurnState* state, float game, bool has_target, uint64_t from_us, uint64_t to_us) {
	const float jump = fabsf(ShipTurn_Wrap(game - state->game));
	const bool caught_up = from_us >= state->arrival_us;
	/* Without a target, each step of the game is one glide. A target moves all the time, so the gun must get to it even
	 * while the angle still changes. */
	if (has_target != state->has_target || (has_target ? caught_up && jump > TARGET_JUMP : jump > 0.0f))
		state->arrival_us = from_us + GLIDE_US;
	state->game = game;
	state->has_target = has_target;
	if (to_us >= state->arrival_us)
		state->shown = game;
	else
		state->shown +=
			ShipTurn_Wrap(game - state->shown) * (float)(to_us - from_us) / (float)(state->arrival_us - from_us);
}

void TieRemasteredTurns_Angles(const TieSnapshot* snapshot, const TieFlightObjectState* craft,
							   const TieRemasteredShip* ship, float out[TIE_SHIP_MAX_TURNS]) {
	const uint64_t now_us = snapshot->sim_time_us;
	CraftTurnState* state = &g_crafts[craft->slot % TIE_MAX_FLIGHT_OBJECTS];
	const bool known = state->id == craft->id && state->ship == ship && now_us >= state->time_us &&
					   now_us - state->time_us < FORGET_US;
	for (uint32_t t = 0; t < ship->turn_count; ++t) {
		ShipTurnState* turn = &state->turns[t];
		bool has_target;
		const float game = ShipTurn_Game(snapshot, craft, &ship->turns[t].turn, &has_target);
		if (!known)
			*turn = (ShipTurnState) { .game = game, .shown = game, .arrival_us = now_us, .has_target = has_target };
		else if (now_us > state->time_us)
			ShipTurn_Advance(turn, game, has_target, state->time_us, now_us);
		out[t] = turn->shown;
	}
	state->id = craft->id;
	state->ship = ship;
	state->time_us = now_us;
}
