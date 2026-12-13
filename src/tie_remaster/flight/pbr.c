/* PBR tuning state and per-mission ambient and sun lighting. Aeron's shadow
 * renderer owns b0; TieFlightPbr_BuildPassUniforms supplies the TIE state at
 * b1 space3 for each scene pass. */

#include "tie_remaster/flight/pbr.h"
#include "aeron/aeron.h"
#include "aeron/log.h"

#include "aeron/render.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "tie_remaster/flight/world_ambient.h"

/* ===== Module-private state ========================================= */

static struct {
	bool initialised;
	/* Runtime tuning state. */
	TieFlightPbrUniforms uniforms;
	TieWorldAmbientCube ambient;
	TieWorldAmbientLibrary library;
	int active_battle; /* -1 = uninstalled */
	TieWorldAmbientCube ambient_default;
} g_pbr = {
	.active_battle = -1,
};

/* ===== Lifecycle ==================================================== */

void TieFlightPbr_Init(const char* remaster_dir, const TieFlightPbrConfig* config) {
	if (g_pbr.initialised || !config)
		return;

	memset(&g_pbr.uniforms, 0, sizeof g_pbr.uniforms);
	g_pbr.uniforms.light_intensity = config->light_intensity;
	g_pbr.uniforms.spec_geom_adapt = config->geometric_specular_adaptation ? 1.0f : 0.0f;
	g_pbr.ambient_default = config->ambient_default;
	g_pbr.ambient = g_pbr.ambient_default;
	for (int i = 0; i <= WORLD_AMBIENT_BATTLE_MAX; ++i)
		g_pbr.library.slot[i] = g_pbr.ambient_default;
	g_pbr.library.authored_mask = 0;
	g_pbr.active_battle = -1;
	g_pbr.initialised = true;

	if (remaster_dir && remaster_dir[0]) {
		const char* path = "flight/world_ambient.yaml";
		if (TieWorldAmbient_LoadYaml(Aeron_GetVfs(), AERON_VFS_ROOT_RESOURCE, path, &g_pbr.library))
			Aeron_LogInfo("tie.flight", "world ambient loaded: %s", path);
	}
}

void TieFlightPbr_Shutdown(void) { g_pbr.initialised = false; }

/* ===== Per-pass helpers ============================================= */

void TieFlightPbr_BuildPassUniforms(TieFlightPbrPassUniforms* out, const float directional_dir[3],
									const TieFlightPbrAoParams* ao) {
	if (!out || !directional_dir)
		return;
	const TieFlightPbrUniforms* pu = &g_pbr.uniforms;
	/* Aeron divides direct diffuse by pi (Lambert); scaling the sun by pi
	 * keeps the hulls as bright as before. light_intensity stays the sun's
	 * scale. */
	const float sun_scale = pu->light_intensity * 3.14159265358979f;

	*out = (TieFlightPbrPassUniforms) { 0 };
	out->debug_isolate_term = pu->debug_isolate_term;
	out->ssao_intensity = ao ? ao->intensity : 0.0f;
	out->ssao_power = ao ? ao->power : 1.0f;
	out->ssao_direct = ao ? ao->direct : 0.0f;
	out->spec_geom_adapt = pu->spec_geom_adapt;
	memcpy(out->directional_dir, directional_dir, sizeof out->directional_dir);
	for (int k = 0; k < 3; ++k)
		out->sun_color[k] = g_pbr.ambient.sun_color[k] * sun_scale;
	memcpy(out->amb_pos_x, g_pbr.ambient.pos_x, sizeof out->amb_pos_x);
	memcpy(out->amb_neg_x, g_pbr.ambient.neg_x, sizeof out->amb_neg_x);
	memcpy(out->amb_pos_y, g_pbr.ambient.pos_y, sizeof out->amb_pos_y);
	memcpy(out->amb_neg_y, g_pbr.ambient.neg_y, sizeof out->amb_neg_y);
	memcpy(out->amb_pos_z, g_pbr.ambient.pos_z, sizeof out->amb_pos_z);
	memcpy(out->amb_neg_z, g_pbr.ambient.neg_z, sizeof out->amb_neg_z);
}

/* ===== Tuning surface (debug-UI tools) ============================== */

void TieFlightPbr_GetUniforms(TieFlightPbrUniforms* out) {
	if (out)
		*out = g_pbr.uniforms;
}

void TieFlightPbr_SetUniforms(const TieFlightPbrUniforms* in) {
	if (in && g_pbr.initialised)
		g_pbr.uniforms = *in;
}

void TieFlightPbr_GetWorldAmbient(TieWorldAmbientCube* out) {
	if (out)
		*out = g_pbr.ambient;
}

void TieFlightPbr_SetWorldAmbient(const TieWorldAmbientCube* in) {
	if (in && g_pbr.initialised)
		g_pbr.ambient = *in;
}

void TieFlightPbr_GetWorldAmbientDefault(TieWorldAmbientCube* out) {
	if (out)
		*out = g_pbr.ambient_default;
}

void TieFlightPbr_RefreshForBattle(uint8_t battle_id) {
	int slot;
	bool authored;
	if (!g_pbr.initialised || g_pbr.active_battle == (int)battle_id)
		return;
	g_pbr.active_battle = (int)battle_id;
	slot = battle_id < WORLD_AMBIENT_BATTLE_MAX ? (int)battle_id + 1 : 0;
	authored = (g_pbr.library.authored_mask & (UINT64_C(1) << slot)) != 0;
	if (!authored)
		slot = 0;
	g_pbr.ambient = g_pbr.library.slot[slot];
}

void TieFlightPbr_GetWorldAmbientLibrary(TieWorldAmbientLibrary* out) {
	int index;
	if (!out)
		return;
	if (g_pbr.initialised) {
		*out = g_pbr.library;
		return;
	}
	for (index = 0; index <= WORLD_AMBIENT_BATTLE_MAX; ++index)
		out->slot[index] = g_pbr.ambient_default;
	out->authored_mask = 0;
}

void TieFlightPbr_SetWorldAmbientLibrary(const TieWorldAmbientLibrary* in) {
	if (!in || !g_pbr.initialised)
		return;
	g_pbr.library = *in;
	g_pbr.active_battle = -1;
}

int TieFlightPbr_GetActiveBattle(void) { return g_pbr.initialised ? g_pbr.active_battle : -1; }
