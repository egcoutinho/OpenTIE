#include "tie_app/settings/rumble_options.h"

#include <string.h>

static struct {
	TieRumbleOptions persisted;
	TieRumbleOptions requested;
	TieRumbleOptionsApplyFn apply;
	TieRumbleOptionsPersistFn persist;
	void* user;
	bool configured;
	bool dirty;
} g_rumble_options;

static bool TieRumbleOptions_Equal(const TieRumbleOptions* left, const TieRumbleOptions* right) {
	return left->enabled == right->enabled && left->strength == right->strength;
}

bool TieRumbleOptions_Configure(const TieRumbleOptions* requested, TieRumbleOptionsApplyFn apply,
							   TieRumbleOptionsPersistFn persist, void* user) {
	memset(&g_rumble_options, 0, sizeof g_rumble_options);
	if (!TieRumble_OptionsValid(requested) || !apply || !persist)
		return false;
	g_rumble_options.persisted = *requested;
	g_rumble_options.requested = *requested;
	g_rumble_options.apply = apply;
	g_rumble_options.persist = persist;
	g_rumble_options.user = user;
	g_rumble_options.configured = true;
	return true;
}

void TieRumbleOptions_Shutdown(void) { memset(&g_rumble_options, 0, sizeof g_rumble_options); }

void TieRumbleOptions_Get(TieRumbleOptions* out) {
	if (out && g_rumble_options.configured)
		*out = g_rumble_options.requested;
}

bool TieRumbleOptions_Set(const TieRumbleOptions* options, char* error, size_t error_capacity) {
	if (!g_rumble_options.configured || !TieRumble_OptionsValid(options))
		return false;
	if (TieRumbleOptions_Equal(options, &g_rumble_options.requested))
		return true;
	if (!g_rumble_options.apply(&g_rumble_options.requested, options, g_rumble_options.user, error,
							   error_capacity))
		return false;
	g_rumble_options.requested = *options;
	g_rumble_options.dirty = !TieRumbleOptions_Equal(&g_rumble_options.requested, &g_rumble_options.persisted);
	return true;
}

bool TieRumbleOptions_Flush(char* error, size_t error_capacity) {
	if (!g_rumble_options.configured || !g_rumble_options.dirty)
		return true;
	if (!g_rumble_options.persist(&g_rumble_options.requested, g_rumble_options.user, error, error_capacity))
		return false;
	g_rumble_options.persisted = g_rumble_options.requested;
	g_rumble_options.dirty = false;
	return true;
}
