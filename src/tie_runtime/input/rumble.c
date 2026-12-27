#include "tie_runtime/input/rumble.h"

#include "aeron/aeron.h"
#include "aeron/input.h"
#include "tie/tie.h"

#include <string.h>

/* One pulse of each event. low / high are the two motors, 0..10000 as XWA's
 * effect gains; ms is the length and fade_ms how long the end ramps down
 * (XWA's shim played every effect flat; the fade is new). */
typedef struct RumblePulse {
	uint16_t low, high;
	uint16_t ms, fade_ms;
} RumblePulse;

static const RumblePulse k_pulses[TIE_RUMBLE_EVENT_COUNT] = {
	[TIE_RUMBLE_LASER] = { 1800, 6000, 40, 0 },
	[TIE_RUMBLE_WARHEAD] = { 8000, 8000, 150, 90 },
	[TIE_RUMBLE_SHIELD_HIT] = { 3000, 3000, 150, 200 },
	[TIE_RUMBLE_HULL_HIT] = { 6000, 6000, 150, 200 },
	[TIE_RUMBLE_EXPLOSION_NEAR] = { 10000, 10000, 150, 0 },
	[TIE_RUMBLE_EXPLOSION_MID] = { 6000, 6000, 150, 0 },
	[TIE_RUMBLE_COLLISION] = { 10000, 10000, 1000, 1000 },
	[TIE_RUMBLE_SYSTEMS_DOWN] = { 4000, 4000, 600, 400 },
	[TIE_RUMBLE_DESTROYED] = { 4000, 4000, 2500, 1500 },
	[TIE_RUMBLE_HYPER_OUT] = { 10000, 10000, 5000, 1000 },
	[TIE_RUMBLE_HYPER_IN] = { 10000, 10000, 1000, 500 },
};

enum { RUMBLE_SLOTS = 8, RUMBLE_REFRESH_US = 60000, RUMBLE_SEND_MS = 150 };
/* Of 65535. Keeps the motors running between pulses: stopping and restarting them within a few
 * milliseconds loses the later pulses of a burst on macOS. Imperceptible. */
enum { RUMBLE_IDLE = 1 };

static struct {
	TieRumbleOptions options;
	struct {
		const RumblePulse* pulse;
		int32_t elapsed_us;
	} active[RUMBLE_SLOTS];
	uint16_t sent_low, sent_high;
	int32_t since_send_us;
} g_rumble;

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

void TieRumble_Play(TieRumbleEvent event) {
	if (replayviewmode || !g_rumble.options.enabled || g_rumble.options.strength == 0 ||
		(unsigned int)event >= TIE_RUMBLE_EVENT_COUNT)
		return;
	const RumblePulse* pulse = &k_pulses[event];
	int slot = -1, oldest = 0;
	for (int i = 0; i < RUMBLE_SLOTS; ++i) {
		if (g_rumble.active[i].pulse == pulse) { /* same event: start again */
			slot = i;
			break;
		}
		if (!g_rumble.active[i].pulse && slot < 0)
			slot = i;
		if (g_rumble.active[i].pulse && g_rumble.active[i].elapsed_us > g_rumble.active[oldest].elapsed_us)
			oldest = i;
	}
	if (slot < 0)
		slot = oldest;
	g_rumble.active[slot].pulse = pulse;
	g_rumble.active[slot].elapsed_us = 0;
}

static void TieRumble_Send(const AeronInputSnapshot* input, uint16_t low, uint16_t high) {
	for (int i = 0; i < AERON_CONTROLLER_MAX; ++i) {
		const AeronControllerSnapshot* pad = &input->controllers[i];
		if (pad->connected && pad->has_rumble && pad->kind != AERON_CONTROLLER_KIND_VR_HAND)
			Aeron_RumbleController(pad->instance_id, low, high, low || high ? RUMBLE_SEND_MS : 0);
	}
	g_rumble.sent_low = low;
	g_rumble.sent_high = high;
	g_rumble.since_send_us = 0;
}

void TieRumble_Stop(void) {
	const AeronInputSnapshot* input = Aeron_InputSnapshot();
	memset(g_rumble.active, 0, sizeof g_rumble.active);
	if (input && (g_rumble.sent_low || g_rumble.sent_high))
		TieRumble_Send(input, 0, 0);
}

void TieRumble_Update(const AeronInputSnapshot* input, int32_t delta_us, bool flying) {
	if (!input)
		return;
	if (!flying || !g_rumble.options.enabled || g_rumble.options.strength == 0) {
		TieRumble_Stop();
		return;
	}
	uint32_t low = 0, high = 0;
	for (int i = 0; i < RUMBLE_SLOTS; ++i) {
		const RumblePulse* p = g_rumble.active[i].pulse;
		if (!p)
			continue;
		const int32_t length_us = (int32_t)p->ms * 1000;
		g_rumble.active[i].elapsed_us += delta_us;
		if (g_rumble.active[i].elapsed_us >= length_us) {
			g_rumble.active[i].pulse = NULL;
			continue;
		}
		const int32_t left_us = length_us - g_rumble.active[i].elapsed_us;
		const int32_t fade_us = (int32_t)p->fade_ms * 1000;
		const uint32_t level =
			fade_us > 0 && left_us < fade_us ? (uint32_t)((int64_t)left_us * 1000 / fade_us) : 1000;
		if (p->low * level / 1000 > low)
			low = p->low * level / 1000;
		if (p->high * level / 1000 > high)
			high = p->high * level / 1000;
	}
	/* Strength 1..8 of XWA: 1250 per step of 10000. */
	const uint32_t scale = (uint32_t)g_rumble.options.strength * 1250u;
	uint16_t out_low = (uint16_t)(low * scale / 10000u * 65535u / 10000u);
	uint16_t out_high = (uint16_t)(high * scale / 10000u * 65535u / 10000u);
	if (out_low < RUMBLE_IDLE)
		out_low = RUMBLE_IDLE;
	if (out_high < RUMBLE_IDLE)
		out_high = RUMBLE_IDLE;
	g_rumble.since_send_us += delta_us;
	if (out_low != g_rumble.sent_low || out_high != g_rumble.sent_high ||
		g_rumble.since_send_us >= RUMBLE_REFRESH_US)
		TieRumble_Send(input, out_low, out_high);
}
