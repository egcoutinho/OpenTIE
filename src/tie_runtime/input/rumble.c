#include "tie_runtime/input/rumble.h"

#include "aeron/aeron.h"
#include "aeron/input.h"
#include "tie/tie.h"
#include "tie_runtime/input/controller_mapping.h"

#include <string.h>

/* The pulse of each event, the same on both motors. The gain is of 10000 at strength 8, so 13400
 * drives the motors fully from strength 6 on. XWA's own numbers are weaker and shorter: 40 ms for a
 * laser and 150 ms for a hit are too short for a motor to spin up. */
typedef struct RumblePulse {
	uint16_t gain, ms;
} RumblePulse;

static const RumblePulse k_pulses[TIE_RUMBLE_EVENT_COUNT] = {
	[TIE_RUMBLE_LASER] = { 6000, 200 },
	[TIE_RUMBLE_WARHEAD] = { 9000, 300 },
	[TIE_RUMBLE_SHIELD_HIT] = { 8000, 250 },
	[TIE_RUMBLE_HULL_HIT] = { 12000, 350 },
	[TIE_RUMBLE_EXPLOSION_NEAR] = { 12000, 500 },
	[TIE_RUMBLE_EXPLOSION_MID] = { 8000, 300 },
	[TIE_RUMBLE_COLLISION] = { 13400, 1000 },
	[TIE_RUMBLE_SYSTEMS_DOWN] = { 9000, 1000 },
	[TIE_RUMBLE_DESTROYED] = { 13400, 2500 },
	[TIE_RUMBLE_HYPER_OUT] = { 10000, 5000 },
	[TIE_RUMBLE_HYPER_IN] = { 12000, 1000 },
};

enum { COLLISION_MAX_MS = 3000, NO_EVENT = -1 };

static struct {
	TieRumbleOptions options;
	int32_t left_us[TIE_RUMBLE_EVENT_COUNT]; /* of each event's pulse; 0 when it is over */
	bool started[TIE_RUMBLE_EVENT_COUNT];    /* since the last update */
	int playing;                             /* the event that the motors play */
	uint32_t instance;                       /* the controller that plays it */
} g_rumble = { .playing = NO_EVENT };

bool TieRumble_OptionsValid(const TieRumbleOptions* options) {
	return options && options->strength >= TIE_RUMBLE_STRENGTH_MIN &&
		   options->strength <= TIE_RUMBLE_STRENGTH_MAX;
}

void TieRumble_SetOptions(const TieRumbleOptions* options) {
	if (!TieRumble_OptionsValid(options))
		return;
	g_rumble.options = *options;
	if (!options->enabled || options->strength == 0)
		TieRumble_Stop();
}

const TieRumbleOptions* TieRumble_Options(void) { return &g_rumble.options; }

static void TieRumble_PlayFor(TieRumbleEvent event, int32_t ms) {
	if (replayviewmode || !g_rumble.options.enabled || g_rumble.options.strength == 0)
		return;
	g_rumble.left_us[event] = ms * 1000;
	g_rumble.started[event] = true;
}

void TieRumble_Play(TieRumbleEvent event) {
	if ((unsigned int)event < TIE_RUMBLE_EVENT_COUNT)
		TieRumble_PlayFor(event, k_pulses[event].ms);
}

void TieRumble_PlayCollision(int32_t speed) {
	/* XWA's: 244 us for each unit of the spin that the crash gives, which is 100 times the speed. */
	int32_t ms = speed < COLLISION_MAX_MS ? speed * 244 / 10 : COLLISION_MAX_MS;
	if (ms < k_pulses[TIE_RUMBLE_COLLISION].ms)
		ms = k_pulses[TIE_RUMBLE_COLLISION].ms;
	if (ms > COLLISION_MAX_MS)
		ms = COLLISION_MAX_MS;
	TieRumble_PlayFor(TIE_RUMBLE_COLLISION, ms);
}

/* Only the controller that plays vibrates. */
static void TieRumble_Send(const AeronInputSnapshot* input, uint16_t level, uint32_t ms) {
	const AeronControllerSnapshot* pad = TieControllerMapping_Playing(input);
	const uint32_t instance = pad && pad->has_rumble ? pad->instance_id : 0;
	if (g_rumble.instance && g_rumble.instance != instance)
		Aeron_RumbleController(g_rumble.instance, 0, 0, 0);
	g_rumble.instance = instance;
	if (instance)
		Aeron_RumbleController(instance, level, level, ms);
}

void TieRumble_Stop(void) {
	if (g_rumble.playing != NO_EVENT && g_rumble.instance)
		Aeron_RumbleController(g_rumble.instance, 0, 0, 0);
	memset(g_rumble.left_us, 0, sizeof g_rumble.left_us);
	memset(g_rumble.started, 0, sizeof g_rumble.started);
	g_rumble.playing = NO_EVENT;
}

void TieRumble_Cancel(TieRumbleEvent event) {
	g_rumble.left_us[event] = 0;
	g_rumble.started[event] = false;
	if (g_rumble.playing != (int)event)
		return;
	g_rumble.playing = NO_EVENT;
	/* Another pulse that isn't over takes its place in the next update. */
	for (int i = 0; i < TIE_RUMBLE_EVENT_COUNT; ++i)
		if (g_rumble.left_us[i] > 0)
			return;
	if (g_rumble.instance)
		Aeron_RumbleController(g_rumble.instance, 0, 0, 0);
}

void TieRumble_Update(const AeronInputSnapshot* input, int32_t delta_us, bool flying) {
	if (!input)
		return;
	if (!flying || !g_rumble.options.enabled || g_rumble.options.strength == 0) {
		TieRumble_Stop();
		return;
	}
	/* The strongest pulse plays; of two alike, the one that lasts longer. */
	int strongest = NO_EVENT;
	for (int i = 0; i < TIE_RUMBLE_EVENT_COUNT; ++i) {
		if (!g_rumble.started[i])
			g_rumble.left_us[i] = g_rumble.left_us[i] > delta_us ? g_rumble.left_us[i] - delta_us : 0;
		if (g_rumble.left_us[i] == 0)
			continue;
		if (strongest == NO_EVENT || k_pulses[i].gain > k_pulses[strongest].gain ||
			(k_pulses[i].gain == k_pulses[strongest].gain &&
			 g_rumble.left_us[i] > g_rumble.left_us[strongest]))
			strongest = i;
	}
	/* One call for each pulse, with its length. The end needs none: a stop sent right after a short
	 * pulse can reach the driver before the pulse left for the controller, and replace it. */
	if (strongest != NO_EVENT && (strongest != g_rumble.playing || g_rumble.started[strongest])) {
		/* Strength 1..8 of XWA: 1250 per step of 10000. */
		uint32_t gain = k_pulses[strongest].gain * (uint32_t)g_rumble.options.strength * 1250u / 10000u;
		if (gain > 10000u)
			gain = 10000u;
		TieRumble_Send(input, (uint16_t)(gain * 65535u / 10000u),
					   (uint32_t)(g_rumble.left_us[strongest] + 999) / 1000u);
	}
	g_rumble.playing = strongest;
	memset(g_rumble.started, 0, sizeof g_rumble.started);
}
