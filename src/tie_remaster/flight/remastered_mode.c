#include "tie_remaster/flight/remastered_mode.h"

#include "aeron/log.h"
#include "aeron/vfs.h"
#include "tie_remaster/flight/cockpit3d.h"
#include "tie_remaster/flight/engine_glows.h"
#include "tie_remaster/flight/hull_arcs.h"
#include "tie_remaster/flight/hull_marks.h"
#include "tie_remaster/flight/remastered_bolts.h"
#include "tie_remaster/flight/remastered_effects.h"
#include "tie_remaster/flight/remastered_explosions.h"
#include "tie_remaster/flight/remastered_hull.h"
#include "tie_remaster/flight/remastered_ships.h"
#include "tie_remaster/flight/remastered_sky.h"
#include "tie_runtime/audio/tftc_sounds.h"
#include "tie_runtime/runtime/profile.h"

#include <stdlib.h>
#include <string.h>

/* The importer writes this file last: without it the folder is incomplete. */
#define MODE_MANIFEST "remastered.yaml"

static struct {
	bool available;
	bool active;
	unsigned generation;
	char* folder; /* the cache_dir given to Configure, to tell a reload of that same folder */
} g_mode;

static bool TieRemasteredMode_FolderUsable(const char* cache_dir) {
	AeronVfs* vfs = AeronVfs_Create(&(AeronVfsConfig) { .asset_root = cache_dir });
	if (!vfs)
		return false;
	const bool usable = AeronVfs_Exists(vfs, AERON_VFS_ROOT_ASSET, MODE_MANIFEST);
	AeronVfs_Destroy(vfs);
	return usable;
}

/* What the mode changes outside the renderer: the next flight hits the big ships where they are drawn, and TFTC-C's
 * sounds play. */
static void TieRemasteredMode_UpdateRuntime(void) {
	TieDrawnHull_SetLoader(TieRemasteredHull_Load);
	TieProfile_SetRemasteredHits(TieRemasteredMode_Active());
	TieTftcSounds_SetEnabled(TieRemasteredMode_Active());
}

void TieRemasteredMode_Shutdown(void) {
	TieFlightCockpit3d_Shutdown();
	TieRemasteredExplosions_Release(); /* before the sky closes the folder it reads from */
	TieHullArcs_Release();
	TieHullMarks_Reset();
	TieEngineGlows_Release();
	TieRemasteredShips_Release();
	TieRemasteredBolts_Release();
	TieRemasteredEffects_Release(); /* after the cockpit and the ships, which use it */
	TieRemasteredSky_Shutdown();
	free(g_mode.folder);
	memset(&g_mode, 0, sizeof g_mode);
	TieRemasteredMode_UpdateRuntime();
}

void TieRemasteredMode_Configure(bool active, const char* cache_dir, bool cockpit_3d) {
	TieRemasteredMode_Shutdown();
	if (!cache_dir || !cache_dir[0] || !TieRemasteredMode_FolderUsable(cache_dir)) {
		if (active)
			Aeron_LogWarn("tie.remastered",
						  "Remastered folder '%s' is missing or incomplete (no %s); running classic",
						  cache_dir ? cache_dir : "", MODE_MANIFEST);
		return;
	}
	g_mode.available = true;
	g_mode.active = active;
	const size_t length = strlen(cache_dir) + 1;
	g_mode.folder = malloc(length);
	if (g_mode.folder)
		memcpy(g_mode.folder, cache_dir, length);
	/* Every Remastered feature is configured here, once. */
	TieRemasteredSky_Configure(cache_dir);
	TieFlightCockpit3d_Configure(cockpit_3d, cache_dir);
	TieRemasteredMode_UpdateRuntime();
}

bool TieRemasteredMode_Reload(const char* cache_dir) {
	if (!g_mode.available || !g_mode.folder || !cache_dir || strcmp(cache_dir, g_mode.folder) != 0 ||
		!TieRemasteredMode_FolderUsable(cache_dir))
		return false;
	/* Only the sky keeps something of the folder, its manifest; a new VFS
	 * forgets it. The explosion pool is left alone: it is dropped by the
	 * renderer, at the start of its frame, when it sees the new generation. */
	TieRemasteredSky_Configure(cache_dir);
	g_mode.generation++;
	TieRemasteredMode_UpdateRuntime();
	TieTftcSounds_Load();
	Aeron_LogInfo("tie.remastered", "Remastered folder %s was imported again; reading it again", cache_dir);
	return true;
}

bool TieRemasteredMode_Available(void) { return g_mode.available; }
bool TieRemasteredMode_Active(void) { return g_mode.available && g_mode.active; }
unsigned TieRemasteredMode_Generation(void) { return g_mode.generation; }
const char* TieRemasteredMode_Folder(void) { return g_mode.folder; }

void TieRemasteredMode_SetActive(bool on) {
	if (!g_mode.available || g_mode.active == on)
		return;
	g_mode.active = on;
	g_mode.generation++;
	TieRemasteredMode_UpdateRuntime();
	TieTftcSounds_Load();
	Aeron_LogInfo("tie.remastered", "Remastered mode %s", on ? "on" : "off");
}
