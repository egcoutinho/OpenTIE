#include "tie_remaster/flight/remastered_explosions.h"

#include "aeron/log.h"
#include "tie_remaster/flight/remastered_mode.h"
#include "tie_remaster/flight/remastered_sky.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EXPLOSION_MAX_ENTRIES 16 /* only the size of the arrays below, not a limit of Aeron's flipbook pool */
#define EXPLOSION_MANIFEST "explosions/explosions.tsv"
#define EXPLOSION_TRAIL_RING_PARTICLES 4096
#define EXPLOSION_MANIFEST_MAX_BYTES (64u * 1024u)

typedef struct TieRemasteredExplosionEntry {
	uint8_t species;
	char yaml[64]; /* relative to the cache folder: "explosions/group_2000.yaml" */
	float scale;
} TieRemasteredExplosionEntry;

static struct {
	bool manifest_read;
	bool pool_tried;
	int count; /* entry i is flipbook i of the pool */
	TieRemasteredExplosionEntry entries[EXPLOSION_MAX_ENTRIES];
	AeronFlipbookPool* pool;
	bool has_trail;
	int trail_flipbook;
	AeronParticleRing* trail_ring; /* on `pool`: destroyed before it */
} g_explosions;

void TieRemasteredExplosions_Release(void) {
	if (g_explosions.trail_ring)
		AeronParticleRing_Destroy(g_explosions.trail_ring); /* before its pool */
	if (g_explosions.pool)
		AeronFlipbookPool_Destroy(g_explosions.pool);
	memset(&g_explosions, 0, sizeof g_explosions);
}

static void TieRemasteredExplosions_ReadManifest(void) {
	g_explosions.manifest_read = true;
	uint8_t* bytes = NULL;
	size_t size = 0;
	AeronVfs* vfs = TieRemasteredSky_Vfs();
	if (!vfs ||
		!AeronVfs_ReadAll(vfs, AERON_VFS_ROOT_ASSET, EXPLOSION_MANIFEST, EXPLOSION_MANIFEST_MAX_BYTES, &bytes,
						  &size)) {
		Aeron_LogInfo("tie.remastered", "Remastered explosions: no %s in the cache folder; using the original sprites",
					  EXPLOSION_MANIFEST);
		return;
	}
	size_t pos = 0;
	while (pos < size && g_explosions.count < EXPLOSION_MAX_ENTRIES) {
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
		if (strncmp(line, "trail ", 6) == 0) { /* the embers' trail: a flipbook that no species asks for */
			char tname[32];
			float tscale = 1.0f;
			if (sscanf(line + 6, "%31s %f", tname, &tscale) == 2) {
				TieRemasteredExplosionEntry* e = &g_explosions.entries[g_explosions.count];
				e->species = 0;
				e->scale = tscale;
				snprintf(e->yaml, sizeof e->yaml, "explosions/%s.yaml", tname);
				g_explosions.has_trail = true;
				g_explosions.trail_flipbook = g_explosions.count++;
			}
			continue;
		}
		int species = 0;
		char name[32];
		float scale = 1.0f;
		/* The field width leaves room for the terminator. */
		if (sscanf(line, "%d %31s %f", &species, name, &scale) != 3 || species <= 0 || species > 255 || scale <= 0.0f) {
			Aeron_LogWarn("tie.remastered", "Remastered explosions: skipping a malformed line in %s",
						  EXPLOSION_MANIFEST);
			continue;
		}
		TieRemasteredExplosionEntry* e = &g_explosions.entries[g_explosions.count++];
		e->species = (uint8_t)species;
		e->scale = scale;
		snprintf(e->yaml, sizeof e->yaml, "explosions/%s.yaml", name);
	}
	free(bytes);
	Aeron_LogInfo("tie.remastered", "Remastered explosions: %d flipbooks listed in %s", g_explosions.count,
				  EXPLOSION_MANIFEST);
}

static void TieRemasteredExplosions_LoadPool(void) {
	g_explosions.pool_tried = true;
	AeronVfs* vfs = TieRemasteredSky_Vfs();
	if (!vfs || g_explosions.count <= 0)
		return;
	AeronFlipbookPoolSource sources[EXPLOSION_MAX_ENTRIES];
	memset(sources, 0, sizeof sources);
	for (int i = 0; i < g_explosions.count; ++i) {
		sources[i].vfs = vfs;
		sources[i].root = AERON_VFS_ROOT_ASSET;
		sources[i].yaml_path = g_explosions.entries[i].yaml;
	}
	g_explosions.pool = AeronFlipbookPool_Load(sources, g_explosions.count);
	if (!g_explosions.pool) {
		Aeron_LogWarn("tie.remastered", "Remastered explosions: no flipbook could be loaded; using the original sprites");
		return;
	}
	if (g_explosions.has_trail && AeronFlipbookPool_IsFlat(g_explosions.pool, g_explosions.trail_flipbook)) {
		AeronParticleRing* ring = AeronParticleRing_Create(g_explosions.pool, EXPLOSION_TRAIL_RING_PARTICLES);
		AeronParticleLook look;
		memset(&look, 0, sizeof look);
		look.flipbook = g_explosions.trail_flipbook;
		AeronSceneSixwaySpriteLook_Default(&look.look);
		if (ring && AeronParticleRing_SetLooks(ring, &look, 1))
			g_explosions.trail_ring = ring;
		else if (ring)
			AeronParticleRing_Destroy(ring);
		if (!g_explosions.trail_ring)
			Aeron_LogWarn("tie.remastered", "Remastered explosions: the embers get no trail");
	}
}

const AeronFlipbookPool* TieRemasteredExplosions_Pool(void) { return g_explosions.pool; }

AeronParticleRing* TieRemasteredExplosions_TrailRing(void) { return g_explosions.trail_ring; }

bool TieRemasteredExplosions_Prepare(void) {
	if (!TieRemasteredMode_Active())
		return false;
	if (!g_explosions.manifest_read)
		TieRemasteredExplosions_ReadManifest();
	if (!g_explosions.pool_tried)
		TieRemasteredExplosions_LoadPool();
	return g_explosions.pool != NULL;
}

int TieRemasteredExplosions_Flipbook(uint8_t species, float* scale) {
	if (!TieRemasteredExplosions_Prepare())
		return -1;
	for (int i = 0; i < g_explosions.count; ++i) {
		const TieRemasteredExplosionEntry* e = &g_explosions.entries[i];
		if (e->species != species)
			continue;
		if (!AeronFlipbookPool_IsFlat(g_explosions.pool, i) || AeronFlipbookPool_Duration(g_explosions.pool, i) <= 0.0f)
			return -1;
		if (scale)
			*scale = e->scale;
		return i;
	}
	return -1;
}
