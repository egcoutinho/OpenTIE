#include "tie_remaster/flight/remastered_mode.h"

#include "aeron/log.h"
#include "aeron/vfs.h"
#include "tie_remaster/flight/cockpit3d.h"
#include "tie_remaster/flight/remastered_sky.h"

#include <string.h>

/* The importer writes this file last: without it the folder is incomplete. */
#define MODE_MANIFEST "remastered.yaml"

static struct {
	bool available;
	bool active;
	unsigned generation;
} g_mode;

static bool TieRemasteredMode_FolderUsable(const char* cache_dir) {
	AeronVfs* vfs = AeronVfs_Create(&(AeronVfsConfig) { .asset_root = cache_dir });
	if (!vfs)
		return false;
	const bool usable = AeronVfs_Exists(vfs, AERON_VFS_ROOT_ASSET, MODE_MANIFEST);
	AeronVfs_Destroy(vfs);
	return usable;
}

void TieRemasteredMode_Shutdown(void) {
	TieFlightCockpit3d_Shutdown();
	TieRemasteredSky_Shutdown();
	memset(&g_mode, 0, sizeof g_mode);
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
	/* Every Remastered feature is configured here, once. */
	TieRemasteredSky_Configure(cache_dir);
	TieFlightCockpit3d_Configure(cockpit_3d, cache_dir);
}

bool TieRemasteredMode_Available(void) { return g_mode.available; }
bool TieRemasteredMode_Active(void) { return g_mode.available && g_mode.active; }
unsigned TieRemasteredMode_Generation(void) { return g_mode.generation; }

void TieRemasteredMode_SetActive(bool on) {
	if (!g_mode.available || g_mode.active == on)
		return;
	g_mode.active = on;
	g_mode.generation++;
	Aeron_LogInfo("tie.remastered", "Remastered mode %s", on ? "on" : "off");
}
