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

/* The words that start the particles' lines of the manifest, by TieParticleKind. */
static const char* const kParticleNames[TIE_PARTICLE_KINDS] = { "trail", "sparks" };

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
	int kind_entry[TIE_PARTICLE_KINDS]; /* the entry of each kind of particle, plus 1; 0 when it has none */
	int kind_look[TIE_PARTICLE_KINDS];  /* its look in the ring, plus 1; 0 when it has none */
	AeronParticleRing* trail_ring;      /* on `pool`: destroyed before it */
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
		int species = 0;
		char first[16], name[32];
		float scale = 1.0f;
		/* The field widths leave room for the terminators. */
		const int fields = sscanf(line, "%15s %31s %f", first, name, &scale);
		int kind = 0;
		while (kind < TIE_PARTICLE_KINDS && (fields < 1 || strcmp(first, kParticleNames[kind]) != 0))
			++kind;
		const bool particles = kind < TIE_PARTICLE_KINDS; /* a flipbook that no species asks for */
		if (fields != 3 || scale <= 0.0f ||
			(!particles && (sscanf(first, "%d", &species) != 1 || species <= 0 || species > 255))) {
			Aeron_LogWarn("tie.remastered", "Remastered explosions: skipping a malformed line in %s",
						  EXPLOSION_MANIFEST);
			continue;
		}
		TieRemasteredExplosionEntry* e = &g_explosions.entries[g_explosions.count++];
		e->species = (uint8_t)species;
		e->scale = scale;
		snprintf(e->yaml, sizeof e->yaml, "explosions/%s.yaml", name);
		if (particles)
			g_explosions.kind_entry[kind] = g_explosions.count;
	}
	free(bytes);
	Aeron_LogInfo("tie.remastered", "Remastered explosions: %d flipbooks listed in %s", g_explosions.count,
				  EXPLOSION_MANIFEST);
}

/* Makes the ring, with a look for each kind of particle whose flipbook was loaded. */
static void TieRemasteredExplosions_CreateRing(void) {
	AeronParticleLook looks[TIE_PARTICLE_KINDS];
	uint32_t count = 0;
	memset(looks, 0, sizeof looks);
	for (int kind = 0; kind < TIE_PARTICLE_KINDS; ++kind) {
		const int flipbook = g_explosions.kind_entry[kind] - 1;
		if (flipbook < 0 || !AeronFlipbookPool_IsFlat(g_explosions.pool, flipbook))
			continue;
		looks[count].flipbook = flipbook;
		looks[count].flow = 1;
		AeronSceneSixwaySpriteLook_Default(&looks[count].look);
		g_explosions.kind_look[kind] = (int)++count;
	}
	if (count == 0)
		return;
	g_explosions.trail_ring = AeronParticleRing_Create(g_explosions.pool, EXPLOSION_TRAIL_RING_PARTICLES);
	if (g_explosions.trail_ring && !AeronParticleRing_SetLooks(g_explosions.trail_ring, looks, count)) {
		AeronParticleRing_Destroy(g_explosions.trail_ring);
		g_explosions.trail_ring = NULL;
	}
	if (!g_explosions.trail_ring)
		Aeron_LogWarn("tie.remastered", "Remastered explosions: no fire jets and no sparks of broken parts");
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
	TieRemasteredExplosions_CreateRing();
}

const AeronFlipbookPool* TieRemasteredExplosions_Pool(void) { return g_explosions.pool; }

AeronParticleRing* TieRemasteredExplosions_TrailRing(void) { return g_explosions.trail_ring; }

int TieRemasteredExplosions_Look(TieParticleKind kind, float* clip_s) {
	const int look = g_explosions.trail_ring ? g_explosions.kind_look[kind] - 1 : -1;
	if (look >= 0 && clip_s)
		*clip_s = AeronFlipbookPool_Duration(g_explosions.pool, g_explosions.kind_entry[kind] - 1);
	return look;
}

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
