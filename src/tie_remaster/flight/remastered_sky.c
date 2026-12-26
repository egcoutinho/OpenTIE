#include "tie_remaster/flight/remastered_sky.h"

#include "aeron/log.h"
#include "aeron/scene/environment.h"
#include "tie_remaster/flight/remastered_mode.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SKY_MAX_ENTRIES 128
#define SKY_MANIFEST "skyboxes/missions.tsv"
#define SKY_MANIFEST_MAX_BYTES (256u * 1024u)

typedef struct TieRemasteredSkyEntry {
	char key[16];
	char file[64];
	float rotation[3];
	float intensity;
} TieRemasteredSkyEntry;

static struct {
	bool manifest_read;
	AeronVfs* vfs;
	size_t count;
	TieRemasteredSkyEntry entries[SKY_MAX_ENTRIES];
} g_sky;

void TieRemasteredSky_Shutdown(void) {
	if (g_sky.vfs)
		AeronVfs_Destroy(g_sky.vfs);
	memset(&g_sky, 0, sizeof g_sky);
}

void TieRemasteredSky_Configure(const char* cache_dir) {
	TieRemasteredSky_Shutdown();
	if (!cache_dir || !cache_dir[0])
		return;
	g_sky.vfs = AeronVfs_Create(&(AeronVfsConfig) { .asset_root = cache_dir });
	if (!g_sky.vfs) {
		Aeron_LogWarn("tie.remastered", "Remastered sky: cannot open the cache folder %s; using the original sky",
					  cache_dir);
		return;
	}
}

AeronVfs* TieRemasteredSky_Vfs(void) { return g_sky.vfs; }

static void TieRemasteredSky_ReadManifest(void) {
	g_sky.manifest_read = true;
	uint8_t* bytes = NULL;
	size_t size = 0;
	if (!AeronVfs_ReadAll(g_sky.vfs, AERON_VFS_ROOT_ASSET, SKY_MANIFEST, SKY_MANIFEST_MAX_BYTES, &bytes, &size)) {
		Aeron_LogInfo("tie.remastered", "Remastered sky: no %s in the cache folder; using the original sky",
					  SKY_MANIFEST);
		return;
	}
	size_t pos = 0;
	while (pos < size && g_sky.count < SKY_MAX_ENTRIES) {
		char line[256];
		size_t n = 0;
		while (pos < size && bytes[pos] != '\n') {
			if (n + 1 < sizeof line)
				line[n++] = (char)bytes[pos];
			++pos;
		}
		++pos;
		line[n] = '\0';
		if (line[0] == '#' || line[0] == '\0')
			continue;
		TieRemasteredSkyEntry e;
		memset(&e, 0, sizeof e);
		/* The field widths leave room for the terminator. */
		if (sscanf(line, "%15s %63s %f %f %f %f", e.key, e.file, &e.rotation[0], &e.rotation[1], &e.rotation[2],
				   &e.intensity) != 6) {
			Aeron_LogWarn("tie.remastered", "Remastered sky: skipping a malformed line in %s", SKY_MANIFEST);
			continue;
		}
		g_sky.entries[g_sky.count++] = e;
	}
	free(bytes);
	Aeron_LogInfo("tie.remastered", "Remastered sky: %u missions in %s", (unsigned)g_sky.count, SKY_MANIFEST);
}

/* The sky of B1M1 stands in for any mission that has none of its own
 * (B13M4 has none in TFTC-C; training and other missions too). */
#define SKY_FALLBACK_KEY "b1m1"

static bool TieRemasteredSky_Lookup(const char* key, TieRemasteredSkyChoice* out) {
	for (size_t i = 0; i < g_sky.count; ++i) {
		const TieRemasteredSkyEntry* e = &g_sky.entries[i];
		if (strcmp(e->key, key) != 0)
			continue;
		char path[96];
		if (snprintf(path, sizeof path, "skyboxes/%s", e->file) >= (int)sizeof path ||
			!AeronVfs_Exists(g_sky.vfs, AERON_VFS_ROOT_ASSET, path))
			return false;
		memcpy(out->key, e->key, sizeof out->key);
		memcpy(out->path, path, sizeof out->path);
		for (int a = 0; a < 3; ++a)
			out->rotation[a] = AeronEnvironment_NormalizeDegrees(e->rotation[a]);
		out->intensity = e->intensity > 0.0f ? e->intensity : 1.0f;
		return true;
	}
	return false;
}

bool TieRemasteredSky_Find(const char* mission_name, TieRemasteredSkyChoice* out) {
	if (!g_sky.vfs || !TieRemasteredMode_Active() || !mission_name || !mission_name[0] || !out)
		return false;
	if (!g_sky.manifest_read)
		TieRemasteredSky_ReadManifest();
	/* "b1m3fm" -> "b1m3": TFTC keys its missions by battle and mission number. */
	int battle = 0, mission = 0, consumed = 0;
	if (sscanf(mission_name, "b%dm%d%n", &battle, &mission, &consumed) == 2 && consumed > 0) {
		char key[16];
		snprintf(key, sizeof key, "b%dm%d", battle, mission);
		if (TieRemasteredSky_Lookup(key, out))
			return true;
	}
	return TieRemasteredSky_Lookup(SKY_FALLBACK_KEY, out);
}
