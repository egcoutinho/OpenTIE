#include "tie_app/remastered_import/import.h"

#include "bc7_codec.h"
#include "cJSON.h"
#include "cnn.h"
#include "effect_library.h"
#include "emissive_light.h"
#include "env_bake.h"
#include "flat_flipbook.h"
#include "gltf_cook.h"
#include "cook_model.h"
#include "model_conversion.h"
#include "opt_gltf.h"
#include "opt_gltf_write.h"
#include "tool_log.h"
#include "tool_threads.h"
#include "util.h"
#include "xwau_config.h"
#include "xwau_cube_faces.h"
#include "xwau_dat.h"
#include "xwau_library.h"
#include "xwau_mat.h"
#include "xwau_names.h"
#include "xwau_skyboxes.h"
#include "xwau_sound_banks.h"

#include "tie_app/remastered_import/cockpit_names.h"
#include "tie_app/remastered_import/cutscenes.h"
#include "tie_app/remastered_import/map_icons.h"
#include "tie_app/remastered_import/map_screens.h"
#include "tie_app/remastered_import/reuse.h"
#include "tie_app/remastered_import/screens.h"
#include "tie_remaster/flight/remastered_bolt_table.h"
#include "tie_remaster/flight/remastered_ship_table.h"

#include <aeron/asset/opt_model.h>
#include <aeron/log.h>
#include <aeron/paths.h>
#include <aeron/sync.h>
#include <aeron/time.h>

#include <SDL3/SDL_filesystem.h>

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* How bright the sky is drawn. TFTC-C's faces are dark sRGB images with no unit;
 * 2 was chosen by eye in the first mission (XWA's 40 washes the sky out). */
#define TIE_REMASTER_SKY_INTENSITY 2.0f
#define TIE_REMASTER_SKY_MAX_FACE 2048
#define TIE_REMASTER_MAX_MISSIONS 256
#define TIE_REMASTER_MAX_SUNS 4
/* TFTC-C's explosion pictures play one every 64 ms, as OpenXWA's importer bakes them. */
#define TIE_REMASTER_EXPLOSION_FPS 15.625
/* The share of a big picture's side, from each edge, that fades out. */
#define TIE_REMASTER_EXPLOSION_FEATHER 0.12f

/* ---- Small helpers ------------------------------------------------------ */

static bool Fail(TieRemasterImportProgress* progress, const char* format, ...) {
	va_list args;
	va_start(args, format);
	vsnprintf(progress->message, sizeof progress->message, format, args);
	va_end(args);
	return false;
}

/* Whether to stop. A failure of the parts that are made beside the cockpit light cancels their own progress, so that the
 * light stops too. */
static bool Cancelled(const TieRemasterImportProgress* progress) {
	return Aeron_AtomicLoad((volatile int*)&progress->cancel) != 0 ||
		   Aeron_AtomicLoad((volatile int*)&progress->beside->cancel) != 0;
}

static void SetPhase(TieRemasterImportProgress* progress, TieRemasterImportPhase phase, int total) {
	Aeron_AtomicStore(&progress->done, 0);
	Aeron_AtomicStore(&progress->total, total);
	Aeron_AtomicStore(&progress->phase, (int)phase);
}

static void Step(TieRemasterImportProgress* progress) { Aeron_AtomicAdd(&progress->done, 1); }

/* Whether `inner` is `outer` or inside it (both are given as typed). */
static bool IsInside(const char* inner, const char* outer) {
	char a[TIE_REMASTER_PATH_MAX], b[TIE_REMASTER_PATH_MAX];
	LowerCopy(a, sizeof a, inner);
	LowerCopy(b, sizeof b, outer);
	for (char* c = a; *c; ++c)
		if (*c == '\\')
			*c = '/';
	for (char* c = b; *c; ++c)
		if (*c == '\\')
			*c = '/';
	size_t la = strlen(a), lb = strlen(b);
	while (la > 1 && a[la - 1] == '/')
		a[--la] = '\0';
	while (lb > 1 && b[lb - 1] == '/')
		b[--lb] = '\0';
	return lb && la >= lb && strncmp(a, b, lb) == 0 && (la == lb || a[lb] == '/');
}

/* ---- Destination, source and status --------------------------------------- */

bool TieRemasterImport_CheckSource(const char* source, char* message, size_t cap) {
	static const char* const required[] = { "Music", "Effects", "Missions" };
	if (message && cap)
		message[0] = '\0';
	if (!source || !source[0]) {
		snprintf(message, cap, "Choose the TFTC-C folder.");
		return false;
	}
	if (!IsDir(source)) {
		snprintf(message, cap, "The TFTC-C folder does not exist: %s", source);
		return false;
	}
	for (size_t i = 0; i < sizeof required / sizeof required[0]; ++i) {
		char found[TIE_REMASTER_PATH_MAX];
		if (!Xwau_FindDir(source, required[i], found, sizeof found)) {
			snprintf(message, cap, "This does not look like a TFTC-C folder: it has no %s folder.", required[i]);
			return false;
		}
	}
	return true;
}

bool TieRemasterImport_Check(const TieRemasterImportOptions* options, char* message, size_t cap) {
	if (message && cap)
		message[0] = '\0';
	if (!TieRemasterImport_CheckSource(options->source, message, cap))
		return false;
	const char* dest = options->destination;
	if (!dest[0]) {
		snprintf(message, cap, "Choose a destination folder.");
		return false;
	}
	if (IsInside(dest, options->source) || IsInside(options->source, dest)) {
		snprintf(message, cap, "The destination and the TFTC-C folder cannot contain each other.");
		return false;
	}
	const char* const installations[] = { options->tie95, options->tie98 };
	for (size_t i = 0; i < sizeof installations / sizeof installations[0]; ++i) {
		if (installations[i][0] && (IsInside(dest, installations[i]) || IsInside(installations[i], dest))) {
			snprintf(message, cap, "Choose a folder outside the original installations.");
			return false;
		}
	}
	/* The free space is an estimate, so only a clear shortage stops the import. */
	uint64_t free_bytes = 0;
	if (Aeron_FreeDiskSpace(dest, &free_bytes) &&
		free_bytes < ((uint64_t)TIE_REMASTER_IMPORT_MIN_FREE_GB << 30)) {
		snprintf(message, cap, "Needs about %d GB free; %llu MB available on this drive.",
				 TIE_REMASTER_IMPORT_MIN_FREE_GB, (unsigned long long)(free_bytes >> 20));
		return false;
	}
	char note[128];
	switch (TieRemasterFolder_Status(dest, note, sizeof note)) {
	case TIE_REMASTER_STATUS_FOREIGN:
		snprintf(message, cap, "This folder already has other files. Choose an empty folder or a new one.");
		return false;
	case TIE_REMASTER_STATUS_READY:
	case TIE_REMASTER_STATUS_OLD_FORMAT:
		snprintf(message, cap,
				 "%s The new import is prepared next to it and replaces it the next time the game starts.", note);
		return true;
	case TIE_REMASTER_STATUS_INCOMPLETE:
		snprintf(message, cap, "%s It will be finished.", note);
		return true;
	case TIE_REMASTER_STATUS_NONE:
		break;
	}
	return true;
}

/* ---- Music ---------------------------------------------------------------- */

static bool ImportMusic(const char* source, const char* target, TieRemasterImportProgress* progress,
						int* copied) {
	char from[TIE_REMASTER_PATH_MAX], to_dir[TIE_REMASTER_PATH_MAX];
	if (!Xwau_FindDir(source, "Music", from, sizeof from))
		return Fail(progress, "The TFTC-C folder has no Music folder.");
	if (!PathFormat(to_dir, sizeof to_dir, "%s/Music", target) || !MakeDirs(to_dir))
		return Fail(progress, "Could not create %s. Check that the destination can be written to.", to_dir);
	size_t count = 0;
	char** names = ListDir(from, true, &count);
	int files = 0;
	for (size_t i = 0; i < count; ++i) {
		char path[TIE_REMASTER_PATH_MAX];
		if (names[i][0] != '.' && PathFormat(path, sizeof path, "%s/%s", from, names[i]) && IsFile(path))
			++files;
	}
	SetPhase(progress, TIE_REMASTER_PHASE_MUSIC, files);
	bool ok = true;
	for (size_t i = 0; i < count && ok; ++i) {
		char path[TIE_REMASTER_PATH_MAX], destination[TIE_REMASTER_PATH_MAX];
		if (names[i][0] == '.' || !PathFormat(path, sizeof path, "%s/%s", from, names[i]) || !IsFile(path))
			continue;
		if (Cancelled(progress))
			break;
		if (!PathFormat(destination, sizeof destination, "%s/%s", to_dir, names[i]) ||
			!SDL_CopyFile(path, destination))
			ok = Fail(progress, "Could not copy %s. Check the free space and the destination.", names[i]);
		else {
			++*copied;
			Step(progress);
		}
	}
	FreeList(names, count);
	return ok;
}

/* ---- Skyboxes --------------------------------------------------------------- */

typedef struct SkySun {
	int group;          /* the image group of the backdrop, 9001 to 9010 */
	float direction[3]; /* in the world; not normalized */
	float size;
	float light; /* how much light it gives, to find the brightest */
} SkySun;

typedef struct SkyMission {
	char key[16];     /* "b1m1" */
	char cube[96];    /* "d-34-1": the cube folder's name, in lower case */
	char folder[TIE_REMASTER_PATH_MAX];
	float rotation[3]; /* yaw, pitch, roll, in degrees */
	SkySun suns[TIE_REMASTER_MAX_SUNS]; /* the brightest first */
	int sun_count;
	bool baked;
} SkyMission;

/* "1b1m1tftc.ini" -> "b1m1" */
static bool MissionKey(const char* lower_name, char* key, size_t cap) {
	int battle, mission, end = 0;
	if (sscanf(lower_name, "1b%dm%dtftc.ini%n", &battle, &mission, &end) < 2 || end == 0 || lower_name[end])
		return false;
	snprintf(key, cap, "b%dm%d", battle, mission);
	return true;
}

/* The flight groups of an XWA mission file (YOGEME documents the format). Backdrops are flight groups too: a sun has
 * its light's colour as its name, its light's strength as its cargo, and its size as its special cargo. */
#define XWA_MISSION_PLATFORM 18
#define XWA_MISSION_REGIONS 4
#define XWA_FG_FIRST 0x23F0
#define XWA_FG_SIZE 0xE3E
#define XWA_FG_NAME 0
#define XWA_FG_CARGO 40
#define XWA_FG_SPECIAL_CARGO 60
#define XWA_FG_TEXT_LENGTH 20
#define XWA_FG_START 0xD8A /* x, y, z */
#define XWA_FG_START_REGION 0xDAA
#define XWA_FG_BACKDROP 0xE12 /* 0 for a craft */
#define XWA_BACKDROP_SUN_FIRST 84 /* image group 9001 */
#define XWA_BACKDROP_SUN_LAST 93

static int ReadU16(const uint8_t* p) { return p[0] | p[1] << 8; }
static int ReadS16(const uint8_t* p) { return (int16_t)ReadU16(p); }

/* The numbers at the start of a flight group's text. Returns how many there are, up to 3. */
static int ReadNumbers(const uint8_t* text, float out[3]) {
	char copy[XWA_FG_TEXT_LENGTH + 1];
	memcpy(copy, text, XWA_FG_TEXT_LENGTH);
	copy[XWA_FG_TEXT_LENGTH] = '\0';
	const int count = sscanf(copy, "%f %f %f", &out[0], &out[1], &out[2]);
	return count > 0 ? count : 0;
}

static SkySun ReadSun(const uint8_t* fg, int backdrop) {
	SkySun sun = { .group = 9001 + backdrop - XWA_BACKDROP_SUN_FIRST, .size = 1.0f };
	/* The file's y points the other way from the world's. */
	sun.direction[0] = (float)ReadS16(fg + XWA_FG_START);
	sun.direction[1] = -(float)ReadS16(fg + XWA_FG_START + 2);
	sun.direction[2] = (float)ReadS16(fg + XWA_FG_START + 4);
	float n[3], strength[3];
	if (ReadNumbers(fg + XWA_FG_SPECIAL_CARGO, n) > 0)
		sun.size = n[0];
	if (ReadNumbers(fg + XWA_FG_NAME, n) == 3 && ReadNumbers(fg + XWA_FG_CARGO, strength) > 0)
		sun.light = strength[0] * (0.2126f * n[0] + 0.7152f * n[1] + 0.0722f * n[2]);
	return sun;
}

/* Finds the region of the mission file `path` where the battle is, and the suns there. TFTC-C puts the base that the
 * player takes off from in a region of its own, often the first one; the original mission is the region that holds the
 * most flight groups. Returns 0, the first region, when the file can't be read. */
static int ReadBattleRegion(const char* path, SkySun suns[TIE_REMASTER_MAX_SUNS], int* sun_count) {
	*sun_count = 0;
	size_t size = 0;
	uint8_t* bytes = (uint8_t*)ReadWholeFile(path, &size);
	const int groups = bytes && size >= 4 && ReadU16(bytes) == XWA_MISSION_PLATFORM ? ReadU16(bytes + 2) : 0;
	if (groups == 0 || size < XWA_FG_FIRST + (size_t)groups * XWA_FG_SIZE) {
		free(bytes);
		return 0;
	}
	int craft[XWA_MISSION_REGIONS] = { 0 };
	for (int i = 0; i < groups; ++i) {
		const uint8_t* fg = bytes + XWA_FG_FIRST + (size_t)i * XWA_FG_SIZE;
		if (ReadU16(fg + XWA_FG_BACKDROP) == 0 && fg[XWA_FG_START_REGION] < XWA_MISSION_REGIONS)
			++craft[fg[XWA_FG_START_REGION]];
	}
	int region = 0;
	for (int r = 1; r < XWA_MISSION_REGIONS; ++r)
		if (craft[r] > craft[region])
			region = r;
	for (int i = 0; i < groups && *sun_count < TIE_REMASTER_MAX_SUNS; ++i) {
		const uint8_t* fg = bytes + XWA_FG_FIRST + (size_t)i * XWA_FG_SIZE;
		const int backdrop = ReadU16(fg + XWA_FG_BACKDROP);
		if (backdrop < XWA_BACKDROP_SUN_FIRST || backdrop > XWA_BACKDROP_SUN_LAST ||
			fg[XWA_FG_START_REGION] != region)
			continue;
		const SkySun sun = ReadSun(fg, backdrop);
		int at = (*sun_count)++;
		for (; at > 0 && suns[at - 1].light < sun.light; --at)
			suns[at] = suns[at - 1];
		suns[at] = sun;
	}
	free(bytes);
	return region;
}

/* The colour of the rays of a sun: `Light` in the material of its picture. White when it has none. */
static void SunTint(const char* source, int group, float out[3]) {
	char texture[32], rel[64], path[TIE_REMASTER_PATH_MAX];
	snprintf(texture, sizeof texture, "dat-%d-%d", group, 1100 + 100 * (group - 9001));
	snprintf(rel, sizeof rel, "Materials/%s.mat", texture);
	out[0] = out[1] = out[2] = 1.0f;
	if (!Xwau_FindFile(source, rel, path, sizeof path))
		return;
	XwauMatParams defaults;
	XwauMat_CodeDefaults(&defaults);
	XwauMatFile* file = XwauMat_Load(path, &defaults);
	if (!file)
		return;
	const XwauMatParams* material = XwauMat_Find(file, texture);
	if (material && material->has_light)
		memcpy(out, material->light, 3 * sizeof *out);
	XwauMat_Free(file);
}

/* Writes the suns of the missions whose sky was baked (remastered_suns.h describes the file). */
static bool WriteSuns(const char* path, const char* source, const SkyMission* missions, int count) {
	FILE* f = fopen(path, "wb");
	if (!f)
		return false;
	fprintf(f, "# key x y z size red green blue (written by the Remastered importer)\n");
	for (int i = 0; i < count; ++i) {
		for (int s = 0; missions[i].baked && s < missions[i].sun_count; ++s) {
			const SkySun* sun = &missions[i].suns[s];
			float tint[3];
			SunTint(source, sun->group, tint);
			fprintf(f, "%s %g %g %g %g %g %g %g\n", missions[i].key, (double)sun->direction[0],
					(double)sun->direction[1], (double)sun->direction[2], (double)sun->size, (double)tint[0],
					(double)tint[1], (double)tint[2]);
		}
	}
	const bool written = !ferror(f);
	return fclose(f) == 0 && written;
}

/* The baker's name: lower-case letters, digits, '.' and '_'. */
static void BakeName(const char* cube, char* out, size_t cap) {
	size_t n = 0;
	for (const char* p = cube; *p && n + 1 < cap; ++p)
		out[n++] = isalnum((unsigned char)*p) ? (char)tolower((unsigned char)*p) : '_';
	out[n] = '\0';
}

static int FaceSize(int source) {
	int size = 16;
	while (size * 2 <= source && size < TIE_REMASTER_SKY_MAX_FACE)
		size *= 2;
	return size;
}

static bool BakeCube(const char* folder, const char* cube, const char* sky_dir, const char* work_dir, int jobs) {
	char err[512], name[96], sky[TIE_REMASTER_PATH_MAX], diffuse[TIE_REMASTER_PATH_MAX],
		specular[TIE_REMASTER_PATH_MAX];
	XwauCubeFaces faces;
	if (!XwauCubeFaces_Read(folder, &faces, err, sizeof err)) {
		Report(cube, "%s", err);
		return false;
	}
	BakeName(cube, name, sizeof name);
	if (!PathFormat(sky, sizeof sky, "%s/%s.ktx2", sky_dir, cube) ||
		!PathFormat(diffuse, sizeof diffuse, "%s/%s.diffuse.ktx2", work_dir, name) ||
		!PathFormat(specular, sizeof specular, "%s/%s.specular.ktx2", work_dir, name)) {
		XwauCubeFaces_Free(&faces);
		return false;
	}
	const CubeFacePixels pixels = { folder,
									faces.size,
									{ faces.rgba[0], faces.rgba[1], faces.rgba[2], faces.rgba[3], faces.rgba[4],
									  faces.rgba[5] } };
	EnvBakeOptions bake;
	EnvBake_DefaultOptions(&bake);
	bake.face_pixels = &pixels;
	bake.name = name;
	bake.radiance_out = sky;
	bake.diffuse_out = diffuse; /* the baker needs them; OpenTIE only uses the sky */
	bake.specular_out = specular;
	bake.diffuse_size = 8;
	bake.specular_size = 32;
	bake.specular_samples = 16;
	bake.radiance_size = FaceSize(faces.size);
	if (jobs > 0)
		bake.jobs = jobs;
	const bool ok = EnvBake_Sky(&bake) == ENV_BAKE_OK;
	XwauCubeFaces_Free(&faces);
	remove(diffuse);
	remove(specular);
	if (!ok)
		remove(sky);
	return ok;
}

static bool MakeSkyboxes(const char* source, const char* target, int jobs, TieRemasterReuse* reuse,
						 TieRemasterImportProgress* progress, int* cubes, int* listed, int* skipped) {
	char missions_dir[TIE_REMASTER_PATH_MAX], sky_dir[TIE_REMASTER_PATH_MAX], work_dir[TIE_REMASTER_PATH_MAX],
		tsv[TIE_REMASTER_PATH_MAX], suns_tsv[TIE_REMASTER_PATH_MAX];
	if (!Xwau_FindDir(source, "Missions", missions_dir, sizeof missions_dir))
		return Fail(progress, "The TFTC-C folder has no Missions folder.");
	if (!PathFormat(sky_dir, sizeof sky_dir, "%s/skyboxes", target) ||
		!PathFormat(work_dir, sizeof work_dir, "%s/.work", sky_dir) ||
		!PathFormat(tsv, sizeof tsv, "%s/missions.tsv", sky_dir) ||
		!PathFormat(suns_tsv, sizeof suns_tsv, "%s/suns.tsv", sky_dir) || !MakeDirs(work_dir))
		return Fail(progress, "Could not create %s. Check that the destination can be written to.", sky_dir);

	SkyMission* missions = calloc(TIE_REMASTER_MAX_MISSIONS, sizeof *missions);
	if (!missions)
		return Fail(progress, "Out of memory.");
	int count = 0;
	size_t names_count = 0;
	char** names = ListDir(missions_dir, true, &names_count);
	for (size_t i = 0; i < names_count && count < TIE_REMASTER_MAX_MISSIONS; ++i) {
		SkyMission* m = &missions[count];
		char lower[256], base[300];
		LowerCopy(lower, sizeof lower, names[i]);
		if (!MissionKey(lower, m->key, sizeof m->key))
			continue;
		snprintf(base, sizeof base, "Missions/%.*s", (int)(strlen(names[i]) - 4), names[i]);
		XwauSection section;
		if (!XwauSection_ReadMission(source, base, "SkyBoxes", XWAU_RULES_CPP, &section))
			continue;
		/* The sky is that of the region where the battle is, when its cube
		 * loads, and AllRegions' otherwise, as the XWA Upgrade does
		 * (xwau_skyboxes.h). B11M5 names neither, only the first region's. */
		char mission_rel[320], mission_path[TIE_REMASTER_PATH_MAX], battle_prefix[16];
		snprintf(mission_rel, sizeof mission_rel, "%s.tie", base);
		int region = 0;
		m->sun_count = 0;
		if (Xwau_FindFile(source, mission_rel, mission_path, sizeof mission_path))
			region = ReadBattleRegion(mission_path, m->suns, &m->sun_count);
		snprintf(battle_prefix, sizeof battle_prefix, "Region%d", region);
		const char* const prefixes[] = { battle_prefix, "AllRegions", "Region0" };
		bool found = false, named = false;
		float xyz[3] = { 0 };
		for (size_t k = 0; k < sizeof prefixes / sizeof prefixes[0] && !found; ++k) {
			char key[48], written[TIE_REMASTER_PATH_MAX], paths[6][XWAU_CUBE_FACE_PATH_MAX];
			XwauSection_Text(&section, prefixes[k], written, sizeof written);
			if (!written[0])
				continue;
			named = true;
			if (!Xwau_FindDir(source, written, m->folder, sizeof m->folder) || !XwauCubeFaces_Find(m->folder, paths))
				continue;
			for (int axis = 0; axis < 3; ++axis) {
				snprintf(key, sizeof key, "%sRotation%c", prefixes[k], 'X' + axis);
				xyz[axis] = XwauSection_FloatOr(&section, key, 0.0f);
			}
			found = true;
		}
		XwauSection_Free(&section);
		if (!found) {
			if (named) {
				Report(m->key, "None of this mission's sky folders loads; it keeps the original sky.");
				++*skipped;
			}
			continue;
		}
		const char* leaf = strrchr(m->folder, '/');
		const char* leaf2 = strrchr(m->folder, '\\');
		if (leaf2 > leaf)
			leaf = leaf2;
		LowerCopy(m->cube, sizeof m->cube, leaf ? leaf + 1 : m->folder);
		XwauSkyboxes_Rotation(xyz, false, m->rotation);
		++count;
	}
	FreeList(names, names_count);

	int distinct = 0;
	for (int i = 0; i < count; ++i) {
		bool seen = false;
		for (int k = 0; k < i && !seen; ++k)
			seen = strcmp(missions[k].cube, missions[i].cube) == 0;
		distinct += !seen;
	}
	SetPhase(progress, TIE_REMASTER_PHASE_SKYBOXES, distinct);

	bool ok = true;
	for (int i = 0; i < count && ok; ++i) {
		bool seen = false;
		for (int k = 0; k < i && !seen; ++k)
			seen = strcmp(missions[k].cube, missions[i].cube) == 0;
		if (seen)
			continue;
		if (Cancelled(progress))
			break;
		const bool baked = BakeCube(missions[i].folder, missions[i].cube, sky_dir, work_dir, jobs);
		for (int k = i; k < count; ++k)
			if (strcmp(missions[k].cube, missions[i].cube) == 0)
				missions[k].baked = baked;
		*cubes += baked;
		if (!baked)
			TieRemasterReuse_Spoil(reuse);
		Step(progress);
	}

	if (ok && !Cancelled(progress)) {
		FILE* f = fopen(tsv, "wb");
		if (!f) {
			ok = Fail(progress, "Could not write %s.", tsv);
		} else {
			fprintf(f, "# key cube yaw pitch roll intensity (written by the Remastered importer)\n");
			for (int i = 0; i < count; ++i) {
				if (!missions[i].baked) {
					++*skipped;
					continue;
				}
				fprintf(f, "%s %s.ktx2 %g %g %g %g\n", missions[i].key, missions[i].cube,
						(double)missions[i].rotation[0], (double)missions[i].rotation[1],
						(double)missions[i].rotation[2], (double)TIE_REMASTER_SKY_INTENSITY);
				++*listed;
			}
			const bool written = !ferror(f);
			if (fclose(f) != 0 || !written)
				ok = Fail(progress, "Could not write %s.", tsv);
			else if (!WriteSuns(suns_tsv, source, missions, count))
				ok = Fail(progress, "Could not write %s.", suns_tsv);
		}
	}
	RemoveTree(work_dir);
	free(missions);
	return ok;
}

/* Makes the skies, or keeps the ones of the import that is replaced. */
static bool ImportSkyboxes(const char* source, const char* target, int jobs, TieRemasterReuse* reuse,
						   TieRemasterImportProgress* progress, int* cubes, int* listed, int* skipped) {
	const int versions[] = { TIE_REMASTER_SKY_VERSION, SKY_BAKE_VERSION };
	const uint64_t identity = TieRemasterReuse_Hash(TIE_REMASTER_HASH_START, versions, sizeof versions);
	int counts[3] = { 0 };
	SetPhase(progress, TIE_REMASTER_PHASE_SKYBOXES, 0);
	if (!TieRemasterReuse_Keep(reuse, "skies", identity, target, "skyboxes", counts, 3)) {
		memset(counts, 0, sizeof counts);
		TieRemasterReuse_Watch(reuse);
		if (!MakeSkyboxes(source, target, jobs, reuse, progress, &counts[0], &counts[1], &counts[2]))
			return false;
		if (!Cancelled(progress))
			TieRemasterReuse_Record(reuse, "skies", identity, target, "skyboxes", counts, 3);
	}
	*cubes = counts[0];
	*listed = counts[1];
	*skipped = counts[2];
	return true;
}

/* ---- Manifest and run ------------------------------------------------------------ */


/* ---- Explosions --------------------------------------------------------------- */

/* The explosion sprites of the original game, and the TFTC-C image group that replaces each one.
 * 128 is the starship explosion, so it gets a big one; 129 is also every warhead impact. The mission files
 * of TFTC-C don't say which group suits which species: change a line to try another.
 * 131 and 132 are the sparks of a laser hit and of an ion hit, which OpenXWA plays with the groups 3000 and 3001.
 * 133 and 134 are the embers, which it plays with 3002 and 3003.
 * 135 and 136 are the electric arcs of a dying craft. 3005 is the arcs that it draws on a craft without systems.
 * 110 to 113 are the loose specks of debris around the player, which it plays with 4000 to 4003.
 * Two flipbooks are for particles: "sparks", which a part that broke off a ship gives off, and "trail", the glow that
 * the fire jets are made of. */
static const struct {
	const char* use; /* how its line of explosions.tsv starts: a species, or a kind of particle */
	int group;
	const char* file; /* under the TFTC-C folder */
	int pictures;     /* how many of the group's pictures to use; 0 for all */
	float scale;      /* the size scale written to explosions.tsv */
} kExplosionPicks[] = {
	{ "127", 2000, "Resdata/EXPLOSIONS.DAT", 0, 2.5f },
	{ "128", 2001, "Resdata/EXPLOSIONS.DAT", 0, 2.5f },
	{ "129", 2005, "Resdata/EXPLOSIONS.DAT", 0, 2.5f },
	{ "130", 2002, "Resdata/EXPLOSIONS.DAT", 0, 2.5f },
	{ "131", 3000, "Resdata/SPARKS.DAT", 0, 1.0f },
	{ "132", 3001, "Resdata/SPARKS.DAT", 0, 1.0f },
	{ "133", 3002, "Resdata/SPARKS.DAT", 0, 1.0f },
	{ "134", 3003, "Resdata/SPARKS.DAT", 0, 1.0f },
	{ "sparks", 3004, "Resdata/SPARKS.DAT", 0, 1.0f },
	/* the first picture of the group, a soft round glow */
	{ "trail", 1000, "Resdata/LIGHTINGEFFECTS.DAT", 1, 1.0f },
	{ "135", 3005, "Resdata/ANIMATIONS.DAT", 0, 1.0f },
	{ "136", 3005, "Resdata/ANIMATIONS.DAT", 0, 1.0f },
	{ "110", 4000, "Resdata/DEBRIS.DAT", 0, 1.0f },
	{ "111", 4001, "Resdata/DEBRIS.DAT", 0, 1.0f },
	{ "112", 4002, "Resdata/DEBRIS.DAT", 0, 1.0f },
	{ "113", 4003, "Resdata/DEBRIS.DAT", 0, 1.0f },
};
#define TIE_REMASTER_EXPLOSION_COUNT ((int)(sizeof kExplosionPicks / sizeof kExplosionPicks[0]))

static void BakeReport(void* context, int error, const char* line) {
	if (error)
		Report((const char*)context, "%s", line);
}

/* Fades a picture's outer margin to nothing. TFTC's big explosion pictures have sparks that reach the edge of
 * their canvas and are cut there, which shows as a straight edge when the picture is drawn large. `rgba` is
 * premultiplied, so all four channels take the same factor. */
static void FeatherEdges(float* rgba, int side) {
	const float margin = TIE_REMASTER_EXPLOSION_FEATHER * (float)side;
	for (int y = 0; y < side; ++y) {
		const float dy = (float)(y < side - 1 - y ? y : side - 1 - y) + 0.5f;
		for (int x = 0; x < side; ++x) {
			const float dx = (float)(x < side - 1 - x ? x : side - 1 - x) + 0.5f;
			float t = (dx < dy ? dx : dy) / margin;
			t = t > 1.0f ? 1.0f : t;
			const float m = t * t * (3.0f - 2.0f * t);
			float* p = rgba + 4 * ((size_t)y * (size_t)side + (size_t)x);
			p[0] *= m, p[1] *= m, p[2] *= m, p[3] *= m;
		}
	}
}

/* Bakes the images of one TFTC-C explosion group into a flat flipbook, the way OpenXWA's importer does: the
 * pictures placed on a canvas, premultiplied in linear light, with a flow from each frame to the next, so the
 * clip can play at any speed. Writes <dir>/<name>.yaml, <name>_colour.ktx2 and <name>_flow.ktx2. */
static bool BakeExplosionGroup(const XwauDat* dat, int group, const int* ids, size_t count, const char* dir,
							   const char* name, int jobs) {
	/* The canvas is as large as the largest picture. Only the electric arcs have pictures of several sizes: they grow,
	 * so each one is centred on the canvas at its own size. */
	int side = 0;
	bool same_size = true;
	for (size_t k = 0; k < count; ++k) {
		XwauDatImageInfo info;
		if (!XwauDat_GetImageInfo(dat, group, ids[k], &info) || info.width == 0 || info.width != info.height) {
			Report(name, "the pictures are not square");
			return false;
		}
		same_size = same_size && (k == 0 || (int)info.width == side);
		side = (int)info.width > side ? (int)info.width : side;
	}
	const int canvas_side = flat_canvas_side(side);
	float** pictures = (float**)calloc(count, sizeof *pictures);
	double* times = (double*)malloc(count * sizeof *times);
	int* numbers = (int*)malloc(count * sizeof *numbers);
	bool ok = pictures && times && numbers;
	for (size_t k = 0; ok && k < count; ++k) {
		XwauDatImage image;
		char error[256];
		if (!XwauDat_LoadImageFrom(dat, group, ids[k], &image, error, sizeof error)) {
			Report(name, "%s", error);
			ok = false;
			break;
		}
		const size_t pixels = (size_t)image.width * image.height;
		float* linear = (float*)malloc(pixels * 4 * sizeof *linear);
		pictures[k] = (float*)calloc((size_t)canvas_side * canvas_side * 4, sizeof *pictures[k]);
		const int own = (int)image.width; /* this picture's side */
		ok = linear && pictures[k] && own <= side && (int)image.height == own;
		if (ok) {
			flat_linear_from_srgb8(image.rgba, pixels, linear);
			if (same_size && side >= 256)
				FeatherEdges(linear, side); /* the big explosions only */
			const int margin = (side - own) / 2;
			flat_place_picture(linear, own, own, pictures[k], canvas_side, margin, margin, own, own);
		} else if (linear && pictures[k]) {
			Report(name, "image %d is %ux%u, not what its header says", ids[k], image.width, image.height);
		}
		free(linear);
		XwauDat_FreeImage(&image);
		times[k] = (double)k / TIE_REMASTER_EXPLOSION_FPS;
		numbers[k] = ids[k];
	}
	if (ok) {
		g_threads = jobs > 0 ? jobs : 1;
		StepTimes steps = { 0 };
		steps.mark = now_s();
		const FlatBake bake = { .out_dir = dir,
								.base = name,
								.comment = "TFTC-C explosion, written by the OpenTIE Remastered importer",
								.width = side,
								.height = side,
								.count = (int)count,
								.pictures = pictures,
								.times = times,
								.numbers = numbers,
								.duration = (double)count / TIE_REMASTER_EXPLOSION_FPS,
								.max_error = DEFAULT_MAX_ERROR,
								.report = BakeReport,
								.report_context = (void*)name };
		ok = flat_flipbook_write(&bake, &steps) != 0;
	}
	for (size_t k = 0; pictures && k < count; ++k)
		free(pictures[k]);
	free(pictures);
	free(times);
	free(numbers);
	return ok;
}

/* Converts the explosions of TFTC-C into flat flipbooks and writes explosions.tsv, one line for each:
 *   <species or kind of particle> <flipbook name> <size scale>
 * It is optional: a TFTC-C without a DAT file, or a group that does not convert, leaves those sprites
 * as the original game's. *clips is the number of flipbooks written. */
static bool ImportExplosions(const char* source, const char* target, int jobs, TieRemasterImportProgress* progress,
							 int* clips) {
	char dir[TIE_REMASTER_PATH_MAX], tsv[TIE_REMASTER_PATH_MAX];
	SetPhase(progress, TIE_REMASTER_PHASE_EXPLOSIONS, TIE_REMASTER_EXPLOSION_COUNT);
	if (!PathFormat(dir, sizeof dir, "%s/explosions", target) || !MakeDirs(dir) ||
		!PathFormat(tsv, sizeof tsv, "%s/explosions.tsv", dir))
		return Fail(progress, "Could not create %s. Check that the destination can be written to.", dir);
	char text[TIE_REMASTER_EXPLOSION_COUNT * 96 + 128];
	size_t used = (size_t)snprintf(text, sizeof text, "# species flipbook size_scale (written by the importer)\n");
	XwauDat* dat = NULL;
	const char* open_file = NULL;
	bool baked[TIE_REMASTER_EXPLOSION_COUNT] = { false };
	for (int i = 0; i < TIE_REMASTER_EXPLOSION_COUNT && !Cancelled(progress); ++i) {
		const char* file = kExplosionPicks[i].file;
		if (!open_file || strcmp(file, open_file) != 0) { /* the picks are listed file by file */
			XwauDat_Close(dat);
			dat = NULL;
			open_file = file;
			char dat_path[TIE_REMASTER_PATH_MAX], error[256];
			if (!Xwau_FindFile(source, file, dat_path, sizeof dat_path))
				Report(file, "TFTC-C has no %s; those sprites keep the original art.", file);
			else if (!(dat = XwauDat_Open(dat_path, error, sizeof error)))
				Report(file, "%s; those sprites keep the original art.", error);
		}
		const int* ids = NULL;
		size_t count = dat ? XwauDat_ListGroup(dat, kExplosionPicks[i].group, &ids) : 0;
		if (kExplosionPicks[i].pictures > 0 && count > (size_t)kExplosionPicks[i].pictures)
			count = (size_t)kExplosionPicks[i].pictures;
		char name[32];
		snprintf(name, sizeof name, "group_%d", kExplosionPicks[i].group);
		bool ok = false;
		for (int j = 0; j < i && !ok; ++j) /* an earlier pick of this run already made this group */
			ok = baked[j] && kExplosionPicks[j].group == kExplosionPicks[i].group;
		if (!ok)
			ok = count > 0 && BakeExplosionGroup(dat, kExplosionPicks[i].group, ids, count, dir, name, jobs);
		baked[i] = ok;
		if (ok) {
			used += (size_t)snprintf(text + used, sizeof text - used, "%s %s %g\n", kExplosionPicks[i].use, name,
									 (double)kExplosionPicks[i].scale);
			++*clips;
		} else {
			Report(name, "not converted; \"%s\" gets no new art.", kExplosionPicks[i].use);
		}
		Step(progress);
	}
	XwauDat_Close(dat);
	if (Cancelled(progress))
		return true;
	if (!WriteWholeFile(tsv, text, used))
		return Fail(progress, "Could not write %s.", tsv);
	return true;
}

/* ---- Cockpit instrument art --------------------------------------------- */

/* The pictures that the 3D cockpit's instruments draw, as OpenXWA's HUD does (hud_fixed.c): images of HUD group
 * 12000 (the DAT's image id is the image number times 100) and the craft outlines of group 26000 (image id =
 * object type times 100). TFTC-C draws them from RESDATA.TXT's files, and for each id the first file that has it
 * wins (OpenXWA's bake_xwau_flight.c, flight_group_images). */
#define TIE_REMASTER_HUD_GROUP 12000
#define TIE_REMASTER_HULL_GROUP 26000
/* The side of an outline in the atlas: its 256 pixel picture is averaged down by 2, to keep its thin lines bright
 * on a screen that draws it about 28 classic pixels wide. */
#define TIE_REMASTER_HULL_SIDE 128
#define TIE_REMASTER_HUD_ATLAS_WIDTH 1024
#define TIE_REMASTER_HUD_MAX_DATS 64

static const struct {
	int group;
	int id;
} kHudPictures[] = {
	/* The power marks (hud_fixed.c:275-306). */
	{ 12000, 1200 }, { 12000, 1300 }, { 12000, 1400 },
	/* The beam icon and its nine charge segments (:557-589). */
	{ 12000, 2900 }, { 12000, 3000 }, { 12000, 3100 }, { 12000, 3200 }, { 12000, 3300 }, { 12000, 3400 },
	{ 12000, 3500 }, { 12000, 3600 }, { 12000, 3700 }, { 12000, 3800 },
	/* The four shield segments (:503-556). */
	{ 12000, 3900 }, { 12000, 4000 }, { 12000, 4100 }, { 12000, 4200 },
	/* One segment of a laser's charge bar (:419-475). */
	{ 12000, 2400 },
	/* The reticle's ring, in-range ring, ready dot and pip ring: TieFighter.ini [Reticle] 5, 6, 9 and 10 name the
	 * frames 65, 66, 69 and 70, and a frame number above 64 is the picture's ordinal in the group, not frame * 100
	 * (the ids are read from Hud_XWAU.dat). */
	{ 12000, 5265 }, { 12000, 5266 }, { 12000, 5269 }, { 12000, 5270 },
	/* The reticle's four threat plates: Reticle_15 to Reticle_18 name the frames 71 to 74. */
	{ 12000, 5271 }, { 12000, 5272 }, { 12000, 5273 }, { 12000, 5274 },
	/* The warheads' ring, their lock's ring and their four threat plates: Reticle_7, 8 and 19 to 22, frames 165, 166 and
	 * 173 to 176, and in the Missile Boat 81, 82 and 89 to 92. */
	{ 12000, 6065 }, { 12000, 6066 }, { 12000, 6073 }, { 12000, 6074 }, { 12000, 6075 }, { 12000, 6076 },
	{ 12000, 5381 }, { 12000, 5382 }, { 12000, 5389 }, { 12000, 5390 }, { 12000, 5391 }, { 12000, 5392 },
	/* The panels behind the instruments, for the view without a cockpit (:195-228, 419-503): the top one's halves and
	 * the warheads' icon, the scopes, the shield's, the beam's, the target display's and the box of a laser's bar. */
	{ 12000, 2700 }, { 12000, 2800 }, { 12000, 4900 }, { 12000, 4500 }, { 12000, 4600 }, { 12000, 400 },
	{ 12000, 4300 }, { 12000, 4400 }, { 12000, 1100 }, { 12000, 2300 },
	/* The outlines of the craft that have a 3D cockpit: the TIE Fighter, Interceptor, Bomber, Avenger (the
	 * TIE Advanced slot in TFTC-C), Defender, Missile Boat and Assault Gunboat. */
	{ 26000, 500 }, { 26000, 600 }, { 26000, 700 }, { 26000, 800 }, { 26000, 900 }, { 26000, 1200 },
	{ 26000, 1600 },
};
#define TIE_REMASTER_HUD_PICTURE_COUNT ((int)(sizeof kHudPictures / sizeof kHudPictures[0]))

static float SrgbToLinearValue(float c) {
	return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}

static float LinearToSrgbValue(float c) {
	c = c < 0.0f ? 0.0f : c > 1.0f ? 1.0f : c;
	return c <= 0.0031308f ? c * 12.92f : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f;
}

/* Premultiplies a picture in linear light, as the cockpit draws it (the atlas texture is sRGB, so the card
 * decodes it before it blends): rgb = encode(linear(rgb) * alpha), alpha unchanged. */
static void PremultiplyInPlace(uint8_t* rgba, size_t pixels) {
	static float to_linear[256];
	static bool ready = false;
	if (!ready) {
		for (int i = 0; i < 256; ++i)
			to_linear[i] = SrgbToLinearValue((float)i / 255.0f);
		ready = true;
	}
	for (size_t i = 0; i < pixels; ++i) {
		uint8_t* p = rgba + 4 * i;
		const float alpha = (float)p[3] / 255.0f;
		for (int c = 0; c < 3; ++c)
			p[c] = (uint8_t)(LinearToSrgbValue(to_linear[p[c]] * alpha) * 255.0f + 0.5f);
	}
}

/* Averages a premultiplied picture `side` by `side` pixels down by `factor`, in linear light. */
static void AverageDown(const uint8_t* source, int side, int factor, uint8_t* out) {
	const int out_side = side / factor;
	for (int y = 0; y < out_side; ++y) {
		for (int x = 0; x < out_side; ++x) {
			float sum[4] = { 0, 0, 0, 0 };
			for (int dy = 0; dy < factor; ++dy) {
				for (int dx = 0; dx < factor; ++dx) {
					const uint8_t* p = source + 4 * ((size_t)(y * factor + dy) * side + (size_t)(x * factor + dx));
					for (int c = 0; c < 3; ++c)
						sum[c] += SrgbToLinearValue((float)p[c] / 255.0f);
					sum[3] += (float)p[3] / 255.0f;
				}
			}
			uint8_t* q = out + 4 * ((size_t)y * out_side + x);
			const float n = (float)(factor * factor);
			for (int c = 0; c < 3; ++c)
				q[c] = (uint8_t)(LinearToSrgbValue(sum[c] / n) * 255.0f + 0.5f);
			q[3] = (uint8_t)(sum[3] / n * 255.0f + 0.5f);
		}
	}
}

/* Opens the DATs that RESDATA.TXT lists, in order. Returns how many. */
static int OpenResdata(const char* source, XwauDat** dats, int capacity) {
	char list_path[TIE_REMASTER_PATH_MAX];
	if (!Xwau_FindFile(source, "RESDATA.TXT", list_path, sizeof list_path))
		return 0;
	size_t size = 0;
	char* text = ReadWholeFile(list_path, &size);
	if (!text)
		return 0;
	int count = 0;
	for (char* line = text; line && *line && count < capacity;) {
		char* next = strchr(line, '\n');
		if (next)
			*next++ = '\0';
		size_t length = strlen(line);
		while (length > 0 && isspace((unsigned char)line[length - 1]))
			line[--length] = '\0';
		char path[TIE_REMASTER_PATH_MAX], error[256];
		if (length > 0 && Xwau_FindFile(source, line, path, sizeof path)) {
			XwauDat* dat = XwauDat_Open(path, error, sizeof error);
			if (dat)
				dats[count++] = dat;
			else
				Report(line, "%s", error);
		}
		line = next;
	}
	free(text);
	return count;
}

/* Writes <target>/cockpits/hud/hud.rgba (the pictures of kHudPictures packed in rows into an atlas
 * TIE_REMASTER_HUD_ATLAS_WIDTH wide, premultiplied) and hud.tsv ("<atlas width> <atlas height>", then one line
 * "<group> <id> <x> <y> <width> <height>" for each picture). A picture that TFTC-C does not have is left out,
 * and the instruments that need it are not drawn. *count is the number of pictures written. */
static bool ImportCockpitHud(const char* source, const char* target, TieRemasterImportProgress* progress,
							 int* count) {
	char dir[TIE_REMASTER_PATH_MAX], path[TIE_REMASTER_PATH_MAX];
	if (!PathFormat(dir, sizeof dir, "%s/cockpits/hud", target) || !MakeDirs(dir))
		return Fail(progress, "Could not create %s. Check that the destination can be written to.", dir);
	XwauDat* dats[TIE_REMASTER_HUD_MAX_DATS];
	const int dat_count = OpenResdata(source, dats, TIE_REMASTER_HUD_MAX_DATS);
	if (dat_count == 0) {
		Report("RESDATA.TXT", "TFTC-C has no readable DAT list; the 3D cockpit's instruments stay blank.");
		return true;
	}
	uint8_t* pixels[TIE_REMASTER_HUD_PICTURE_COUNT] = { NULL };
	int width[TIE_REMASTER_HUD_PICTURE_COUNT] = { 0 }, height[TIE_REMASTER_HUD_PICTURE_COUNT] = { 0 };
	for (int i = 0; i < TIE_REMASTER_HUD_PICTURE_COUNT; ++i) {
		const int group = kHudPictures[i].group, id = kHudPictures[i].id;
		for (int d = 0; d < dat_count && !pixels[i]; ++d) {
			const int* ids;
			const size_t n = XwauDat_ListGroup(dats[d], group, &ids);
			bool has = false;
			for (size_t k = 0; k < n && !has; ++k)
				has = ids[k] == id;
			if (!has)
				continue;
			XwauDatImage image;
			char error[256];
			if (!XwauDat_LoadImageFrom(dats[d], group, id, &image, error, sizeof error)) {
				Report("HUD", "%s", error);
				break;
			}
			const size_t texels = (size_t)image.width * image.height;
			PremultiplyInPlace(image.rgba, texels);
			if (image.width > TIE_REMASTER_HUD_ATLAS_WIDTH) {
				Report("HUD", "Image %d of group %d is too wide; skipped.", id, group);
			} else if (group == TIE_REMASTER_HULL_GROUP && image.width == image.height &&
					   image.width >= TIE_REMASTER_HULL_SIDE && image.width % TIE_REMASTER_HULL_SIDE == 0) {
				uint8_t* small = (uint8_t*)malloc((size_t)TIE_REMASTER_HULL_SIDE * TIE_REMASTER_HULL_SIDE * 4);
				if (small) {
					AverageDown(image.rgba, (int)image.width, (int)image.width / TIE_REMASTER_HULL_SIDE, small);
					pixels[i] = small;
					width[i] = height[i] = TIE_REMASTER_HULL_SIDE;
				}
			} else {
				pixels[i] = (uint8_t*)malloc(texels * 4);
				if (pixels[i]) {
					memcpy(pixels[i], image.rgba, texels * 4);
					width[i] = (int)image.width;
					height[i] = (int)image.height;
				}
			}
			XwauDat_FreeImage(&image);
		}
		if (!pixels[i])
			Report("HUD", "TFTC-C has no image %d of group %d; the instruments that draw it stay blank.", id, group);
	}
	for (int d = 0; d < dat_count; ++d)
		XwauDat_Close(dats[d]);

	/* Rows left to right, as high as their tallest picture. */
	int x[TIE_REMASTER_HUD_PICTURE_COUNT] = { 0 }, y[TIE_REMASTER_HUD_PICTURE_COUNT] = { 0 };
	int row_x = 0, row_y = 0, row_h = 0, atlas_h = 0;
	for (int i = 0; i < TIE_REMASTER_HUD_PICTURE_COUNT; ++i) {
		if (!pixels[i])
			continue;
		if (row_x + width[i] > TIE_REMASTER_HUD_ATLAS_WIDTH) {
			row_y += row_h;
			row_x = row_h = 0;
		}
		x[i] = row_x;
		y[i] = row_y;
		row_x += width[i];
		row_h = height[i] > row_h ? height[i] : row_h;
		atlas_h = row_y + row_h;
	}
	bool ok = atlas_h > 0;
	uint8_t* atlas = ok ? (uint8_t*)calloc((size_t)TIE_REMASTER_HUD_ATLAS_WIDTH * atlas_h, 4) : NULL;
	char text[TIE_REMASTER_HUD_PICTURE_COUNT * 48 + 64];
	size_t used = (size_t)snprintf(text, sizeof text, "%d %d\n", TIE_REMASTER_HUD_ATLAS_WIDTH, atlas_h);
	int written = 0;
	for (int i = 0; ok && atlas && i < TIE_REMASTER_HUD_PICTURE_COUNT; ++i) {
		if (!pixels[i])
			continue;
		for (int row = 0; row < height[i]; ++row)
			memcpy(atlas + 4 * ((size_t)(y[i] + row) * TIE_REMASTER_HUD_ATLAS_WIDTH + x[i]),
				   pixels[i] + 4 * (size_t)row * width[i], 4 * (size_t)width[i]);
		used += (size_t)snprintf(text + used, sizeof text - used, "%d %d %d %d %d %d\n", kHudPictures[i].group,
								 kHudPictures[i].id, x[i], y[i], width[i], height[i]);
		++written;
	}
	for (int i = 0; i < TIE_REMASTER_HUD_PICTURE_COUNT; ++i)
		free(pixels[i]);
	if (atlas) {
		ok = PathFormat(path, sizeof path, "%s/hud.rgba", dir) &&
			 WriteWholeFile(path, atlas, (size_t)TIE_REMASTER_HUD_ATLAS_WIDTH * atlas_h * 4);
		if (ok)
			ok = PathFormat(path, sizeof path, "%s/hud.tsv", dir) && WriteWholeFile(path, text, used);
	}
	free(atlas);
	if (atlas_h > 0 && !ok)
		return Fail(progress, "Could not write the instrument pictures into %s.", dir);
	*count += written;
	return true;
}

/* ---- Cockpits ----------------------------------------------------------- */

/* The craft whose 3D cockpit is imported. Each is FlightModels/<name>.opt in TFTC-C. */
static const char* const kCockpits[] = { "TieFighterCockpit",    "TieInterceptorCockpit", "TieBomberCockpit",
										 "TieAvengerCockpit",    "TieDefenderCockpit",    "AssaultGunboatCockpit",
										 "MissileBoatCockpit" };

/* The pixels of a converted model's image, for the cook (as OpenXWA's mod importer does). */
static bool DocumentImage(void* context, const char* uri, AeronGltfCookImageView* out) {
	OptGltfImageView view;
	if (!OptGltf_ImageViewByUri((const OptGltfDocument*)context, uri, &view))
		return false;
	out->rgba = view.rgba;
	out->width = (int)view.width;
	out->height = (int)view.height;
	return true;
}

/* Converts the OPT in memory, with its Dynamic Cockpit screens if it has any, and cooks it into `glb`.
 * This is import_in_memory of OpenXWA's tools/mod_importer/models.c. */
static bool CookModel(const ModelConversion* mc, const AeronGltfCookOptions* cook, const char* opt,
					  const char* base, const char* glb) {
	ModelConversionModel* built = NULL;
	if (!ModelConversion_Build(mc, opt, base, &built))
		return false;
	const OptGltfDocument* document = ModelConversion_Document(built);
	const cgltf_data* data = OptGltf_Data((OptGltfDocument*)document);
	size_t json_size = 0;
	char* json = OptGltf_Json(document, &json_size);
	bool ok = false;
	/* A screen whose source the names can't resolve is reported as fatal, but Build still returns. */
	if (json && !ReportFatalMessage()) {
		const AeronGltfCookInput input = {
			.json = json,
			.json_size = json_size,
			.label = opt,
			.bin = data->buffers_count ? data->buffers[0].data : NULL,
			.bin_size = data->buffers_count ? data->buffers[0].size : 0,
			.images = DocumentImage,
			.images_context = (void*)document,
			.source_hash = NULL,
		};
		ok = aeron_gltf_cook_model_input(&input, glb, cook, NULL);
	}
	free(json);
	ModelConversion_FreeModel(built);
	return ok;
}

typedef struct LibraryInputs {
	XwauLibraryInput* items;
	size_t count;
} LibraryInputs;

static bool TakeLibraryInput(void* context, const char* name, uint8_t** rgba, int* width, int* height, char* error,
							 size_t error_size) {
	LibraryInputs* inputs = context;
	for (size_t i = 0; i < inputs->count; ++i) {
		XwauLibraryInput* input = &inputs->items[i];
		if (strcmp(input->name, name) != 0 || !input->rgba)
			continue;
		*rgba = input->rgba;
		*width = input->width;
		*height = input->height;
		input->rgba = NULL;
		return true;
	}
	snprintf(error, error_size, "%s wasn't made, or is used twice", name);
	return false;
}

/* Some models replace several original ones, but they are only converted once. */
static bool ShipListedBefore(size_t index) {
	for (size_t i = 0; i < index; ++i)
		if (strcmp(kTieRemasteredShips[i].model, kTieRemasteredShips[index].model) == 0)
			return true;
	return false;
}

/* Builds the effect libraries that the models name (Effects/<name>.dat of TFTC-C) into <target>/cockpits/effects, with
 * the surface_effects.yaml the atlas reads. They have the pictures of the cockpits' and the ships' moving lights, of
 * the ships' hull wear and of the blast marks. A failure only leaves those out. */
static void ImportEffects(const char* source, const char* target, const char* const* glbs, size_t count,
						  TieRemasterImportProgress* progress) {
	char out[TIE_REMASTER_PATH_MAX];
	if (count == 0 || !PathFormat(out, sizeof out, "%s/cockpits/effects", target) || !MakeDirs(out)) {
		Report("cockpits/effects", "could not be prepared; the moving lights and the hull damage are left out.");
		return;
	}
	XwauLibrarySet* set = XwauLibrary_Read(source, glbs, count, out);
	if (!set) {
		Report("Effects", "the effect libraries could not be read; the moving lights and the hull damage"
						  " are left out.");
		return;
	}
	for (size_t i = 0; i < XwauLibrary_Count(set) && !Cancelled(progress); ++i) {
		cJSON* library = NULL;
		LibraryInputs inputs = { 0 };
		const char* name = XwauLibrary_Name(set, i);
		const bool ok = XwauLibrary_Make(set, i, 1, &library, &inputs.items, &inputs.count) &&
						EffectLibrary_BuildFromInputs("opt2gltf", name, library, TakeLibraryInput, &inputs, out);
		XwauLibrary_FreeInputs(inputs.items, inputs.count);
		cJSON_Delete(library);
		if (!ok)
			Report(name, "the effect library could not be built; its pictures are left out.");
	}
	XwauLibrary_FreeSet(set);
}

/* Builds the effect libraries of the cockpits and the ships that were converted. Returns false only when out of
 * memory. */
static bool ImportModelEffects(const char* source, const char* target, TieRemasterImportProgress* progress) {
	enum { COCKPITS = sizeof kCockpits / sizeof kCockpits[0], MODELS = COCKPITS + TIE_REMASTERED_SHIP_COUNT };
	char(*paths)[TIE_REMASTER_PATH_MAX] = malloc(MODELS * sizeof *paths);
	const char* list[MODELS];
	size_t count = 0;
	if (!paths)
		return false;
	for (size_t i = 0; i < MODELS; ++i) {
		const size_t ship = i - COCKPITS;
		if (i >= COCKPITS && (ShipListedBefore(ship) || !TieRemasteredShip_HasEffects(&kTieRemasteredShips[ship])))
			continue;
		const char* folder = i < COCKPITS ? "cockpits" : "ships";
		const char* model = i < COCKPITS ? kCockpits[i] : kTieRemasteredShips[ship].model;
		if (PathFormat(paths[count], sizeof paths[0], "%s/%s/%s.glb", target, folder, model) && IsFile(paths[count])) {
			list[count] = paths[count];
			++count;
		}
	}
	ImportEffects(source, target, list, count, progress);
	free(paths);
	return true;
}

static bool ImportCockpits(const char* source, const char* target, TieRemasterImportProgress* progress,
						   int* count) {
	const int total = (int)(sizeof kCockpits / sizeof kCockpits[0]);
	char dir[TIE_REMASTER_PATH_MAX];
	SetPhase(progress, TIE_REMASTER_PHASE_COCKPITS, total + 2);
	if (!PathFormat(dir, sizeof dir, "%s/cockpits", target) || !MakeDirs(dir))
		return Fail(progress, "Could not create %s. Check that the destination can be written to.", dir);
	SetReportProgram("opt2gltf");
	ModelConversion mc;
	if (!ModelConversion_InitXwau(&mc, source) || !mc.missions) {
		ModelConversion_Free(&mc);
		return Fail(progress, "The computer ran out of memory.");
	}
	XwauNames names;
	TieRemasterCockpitNames_Fill(&names);
	mc.names = &names;
	AeronGltfCookOptions cook;
	aeron_gltf_cook_default_options(&cook);
	for (int i = 0; i < total && !Cancelled(progress); ++i) {
		char opt[TIE_REMASTER_PATH_MAX], glb[TIE_REMASTER_PATH_MAX], rel[96];
		snprintf(rel, sizeof rel, "FlightModels/%s.opt", kCockpits[i]);
		ClearReportFatal();
		if (!Xwau_FindFile(source, rel, opt, sizeof opt))
			Report(rel, "TFTC-C has no such file; that craft keeps the 2D cockpit.");
		else if (!PathFormat(glb, sizeof glb, "%s/%s.glb", dir, kCockpits[i]) ||
				 !CookModel(&mc, &cook, opt, kCockpits[i], glb))
			Report(rel, "not converted; that craft keeps the 2D cockpit.");
		else
			++*count;
		Step(progress);
	}
	ModelConversion_Free(&mc);
	if (!Cancelled(progress) && !ImportModelEffects(source, target, progress))
		return Fail(progress, "The computer ran out of memory.");
	Step(progress);
	int hud_pictures = 0;
	if (!Cancelled(progress) && !ImportCockpitHud(source, target, progress, &hud_pictures))
		return false;
	Step(progress);
	return true;
}

/* ---- Cockpit light ------------------------------------------------------ */

/* The cockpits whose lamps and screens light the cabin, with the pilot's eye in the model's frame: right, forward and
 * up, in the units of the game's craft table (the eye of k_entries in cockpit3d.c, with its forward axis reversed).
 * `hidden_parts` is also the one of k_entries: the parts that aren't drawn, which must not shade or light the cabin. */
static const struct {
	const char* name;
	float eye[3];
	uint32_t hidden_parts;
} kLitCockpits[] = {
	{ "TieFighterCockpit", { 0.0f, 3.0f, 3.0f }, 0 },
	{ "TieInterceptorCockpit", { 0.0f, 3.0f, 3.0f }, 0 },
	{ "TieBomberCockpit", { 52.0f, -37.0f, 3.0f }, 0 },
	{ "TieAvengerCockpit", { 0.0f, 3.0f, 3.0f }, 1u << 13 | 1u << 15 | 1u << 23 | 1u << 25 },
	{ "TieDefenderCockpit", { 0.0f, 3.0f, 3.0f }, 0 },
	{ "AssaultGunboatCockpit", { 0.0f, -39.0f, 18.0f }, 0 },
	{ "MissileBoatCockpit", { 0.0f, -126.0f, 22.0f }, 0 },
};
#define LIT_COCKPIT_COUNT (sizeof kLitCockpits / sizeof kLitCockpits[0])

/* Sends the warnings and errors of the tools to the game's log. */
static void LogToolLine(void* user, ToolLogLevel level, const char* line) {
	(void)user;
	if (level >= TOOL_LOG_WARNING)
		Aeron_LogWarn("tie.remastered", "%s", line);
}

/* What the bakes share. */
typedef struct CockpitLight {
	const char* target;
	char effects_dir[TIE_REMASTER_PATH_MAX];
	int jobs;
	TieRemasterReuse* reuse;
	TieRemasterImportProgress* progress;
	volatile int next; /* the next of kLitCockpits to take */
	char* denoiser;    /* the weights of the denoiser */
	size_t denoiser_size;
	uint64_t denoiser_hash[2];
	AeronMutex* gpu_lock;       /* guards the next two */
	AeronEmissiveLightGpu* gpu; /* opened for the first cockpit that needs a bake */
	bool gpu_failed;
} CockpitLight;

/* The GPU of the bakes, or NULL when it can't be used. */
static AeronEmissiveLightGpu* LightGpu(CockpitLight* light) {
	Aeron_MutexLock(light->gpu_lock);
	if (!light->gpu && !light->gpu_failed) {
		light->gpu = aeron_emissive_light_gpu_open(light->denoiser, light->denoiser_size);
		light->gpu_failed = !light->gpu;
		if (!light->gpu)
			Aeron_LogWarn("tie.remastered", "The cockpit's lamps don't light the cabin: the GPU can't bake their light");
	}
	AeronEmissiveLightGpu* gpu = light->gpu;
	Aeron_MutexUnlock(light->gpu_lock);
	return gpu;
}

/* Bakes the light into `glb`, whose `size` bytes are at `model`. Returns false, and leaves the file as it was, when that
 * fails. */
static bool BakeCockpitLight(CockpitLight* light, const char* name, const char* glb, const char* model, size_t size,
							 const AeronEmissiveLightHints* hints) {
	AeronEmissiveLightGpu* gpu = LightGpu(light);
	if (!gpu)
		return false;
	AeronEmissiveLightReport report = { 0 };
	uint8_t* lit = NULL;
	size_t lit_size = 0;
	const AeronEmissiveLightResult result = aeron_gltf_cook_emissive_light(
		(const uint8_t*)model, size, light->effects_dir, hints, NULL, light->jobs, gpu, false, &lit, &lit_size,
		&report);
	const bool ok = result == AERON_EMISSIVE_LIGHT_BAKED && aeron_gltf_cook_replace_file(glb, lit, lit_size);
	if (ok) {
		Aeron_LogInfo("tie.remastered",
					  "%s: cabin light baked in %.1f s: %u emitters, lightmap %u x %u, %.0f%% of the view is cockpit, "
					  "%u flipbook frames missing",
					  name, report.seconds, report.emitters, report.width, report.height, 100.0 * report.surface_share,
					  report.missing_frames);
		Aeron_LogInfo("tie.remastered",
					  "%s: emitters %.1f s, sight %.1f s, charts %.1f s, light %.1f s (of which bounce %.1f s, sky %.1f s, "
					  "denoising %.1f s)",
					  name, report.emitter_seconds, report.sight_seconds, report.xatlas_seconds, report.light_seconds,
					  report.bounce_seconds, report.sky_seconds, report.denoise_seconds);
	} else {
		Aeron_LogWarn("tie.remastered", "%s: the light bake failed, so its lamps don't light the cabin", name);
	}
	free(lit);
	return ok;
}

/* Adds the light that the cockpit's lamps and screens cast on the cabin to its GLB, as OpenXWA's mod importer does
 * (tools/mod_importer/emissive_light.c). The key of the bake covers everything that it reads, so with the same key as in
 * the import that is replaced, that one's lit GLB is the same file. A failure leaves the model as it was. */
static void LightCockpit(CockpitLight* light, const char* name, const float eye[3], uint32_t hidden_parts) {
	char glb[TIE_REMASTER_PATH_MAX], made[96];
	size_t size = 0;
	snprintf(made, sizeof made, "cockpits/%s.glb", name);
	if (!PathFormat(glb, sizeof glb, "%s/%s", light->target, made) || !IsFile(glb))
		return;
	char* model = ReadWholeFile(glb, &size);
	if (!model) {
		Aeron_LogWarn("tie.remastered", "%s: the model can't be read, so its lamps don't light the cabin", name);
		return;
	}
	AeronEmissiveLightHints hints = { .has_eye = true };
	for (int i = 0; i < 3; ++i)
		hints.eye[i] = eye[i] / AERON_OPT_UNITS_PER_METER;
	hints.optional_parts[0] = hidden_parts;
	uint64_t key[2] = { 0 };
	const bool keyed = aeron_emissive_light_input_hash(light->denoiser_hash, (const uint8_t*)model, size,
													   light->effects_dir, &hints, NULL, false, key);
	if (!keyed || !TieRemasterReuse_Keep(light->reuse, name, key[0], light->target, made, NULL, 0)) {
		if (BakeCockpitLight(light, name, glb, model, size, &hints) && keyed)
			TieRemasterReuse_Add(light->reuse, name, key[0], light->target, made);
	}
	free(model);
}

/* A bake can't be stopped once it has started, so the import only checks for a cancel between them. */
static int LightWorker(void* user) {
	CockpitLight* light = user;
	for (;;) {
		const int i = Aeron_AtomicAdd(&light->next, 1);
		if (i >= (int)LIT_COCKPIT_COUNT || Cancelled(light->progress))
			return 0;
		ToolLog_Hold(); /* so that the lines of two cockpits don't mix */
		LightCockpit(light, kLitCockpits[i].name, kLitCockpits[i].eye, kLitCockpits[i].hidden_parts);
		ToolLog_Release();
		Step(light->progress);
	}
}

/* Lights two cockpits at a time, as OpenXWA's mod importer does (tools/mod_importer/light_phase.c): while one bake uses
 * the GPU, the other runs its steps that only need the CPU. */
static void ImportCockpitLight(const char* target, int jobs, TieRemasterReuse* reuse,
							   TieRemasterImportProgress* progress) {
	char path[TIE_REMASTER_PATH_MAX];
	CockpitLight light = { .target = target, .jobs = jobs, .reuse = reuse, .progress = progress };
	SetPhase(progress, TIE_REMASTER_PHASE_COCKPIT_LIGHT, (int)LIT_COCKPIT_COUNT);
	light.gpu_lock = Aeron_MutexCreate();
	if (cnn_network_path(AERON_EMISSIVE_LIGHT_DENOISER, path, sizeof path))
		light.denoiser = ReadWholeFile(path, &light.denoiser_size);
	if (light.denoiser)
		aeron_emissive_light_denoiser_hash(light.denoiser, light.denoiser_size, light.denoiser_hash);
	else
		Aeron_LogWarn("tie.remastered", "The cockpit's lamps don't light the cabin: " AERON_EMISSIVE_LIGHT_DENOISER
										" can't be read");
	if (light.gpu_lock && light.denoiser &&
		PathFormat(light.effects_dir, sizeof light.effects_dir, "%s/cockpits/effects", target)) {
		AeronThread* other = Aeron_ThreadCreate("cockpit-light", LightWorker, &light);
		LightWorker(&light);
		if (other)
			Aeron_ThreadJoin(other);
	} else {
		Aeron_AtomicStore(&progress->done, (int)LIT_COCKPIT_COUNT);
	}
	aeron_emissive_light_gpu_close(light.gpu);
	if (light.gpu_lock)
		Aeron_MutexDestroy(light.gpu_lock);
	free(light.denoiser);
}

/* ---- Ships ---------------------------------------------------------------- */

/* The squadron colours that TFTC-C doesn't already have in the order of the original missions. That order is 1 red,
 * 2 gold and 3 blue for the TIEs, and 0 red, 1 gold, 2 blue and 3 green for the Rebel craft. TFTC-C has the TIE skins,
 * but only names them in its own missions, and its Y-wing has blue and green the other way round. The other Rebel craft
 * need no lines: their skins Default_0 to Default_3, or the states of their textures, are already in this order. */
static const char kShipSkins[] = "TieFighter_fgc_1 = Red\n"
								 "TieFighter_fgc_2 = Gold\n"
								 "TieFighter_fgc_3 = Blue\n"
								 "TieInterceptor_fgc_1 = Red\n"
								 "TieInterceptor_fgc_2 = Gold\n"
								 "TieInterceptor_fgc_3 = Blue\n"
								 "TieBomber_fgc_1 = Red\n"
								 "TieBomber_fgc_2 = Gold\n"
								 "TieBomber_fgc_3 = Blue\n"
								 "TieAvenger_fgc_1 = Red\n"
								 "TieAvenger_fgc_2 = Gold\n"
								 "TieAvenger_fgc_3 = Blue\n"
								 "Ywing_fgc_2 = Default_3\n"
								 "Ywing_fgc_3 = Default_2\n";

/* Makes the conversion read its skin lines from kShipSkins, and not from TFTC-C's missions, which would add every
 * skin that any of them shows. The converter only reads skin lines from an installation, so this writes a small one
 * in `dir` and removes it again. */
static bool UseShipSkins(ModelConversion* mc, const char* dir) {
	char path[TIE_REMASTER_PATH_MAX];
	bool ok = PathFormat(path, sizeof path, "%s/FlightModels", dir) && MakeDirs(path) &&
			  PathFormat(path, sizeof path, "%s/FlightModels/Skins.txt", dir) &&
			  WriteWholeFile(path, kShipSkins, sizeof kShipSkins - 1);
	XwauMissions* missions = ok ? XwauMissions_Load(dir, false) : NULL;
	RemoveTree(dir);
	if (!missions)
		return false;
	XwauMissions_Free(mc->missions);
	mc->missions = missions;
	return true;
}

/* A ship or a shot to convert. */
typedef struct ShipModel {
	const char* model;
	bool shot;
	bool failed;
	uint64_t size; /* of the OPT */
	char opt[TIE_REMASTER_PATH_MAX];
	char glb[TIE_REMASTER_PATH_MAX];
} ShipModel;

/* What the threads that convert the ships share. */
typedef struct ShipPool {
	ModelConversion conversion;
	AeronGltfCookOptions cook;
	ShipModel* models;
	int count;
	volatile int next;
	bool alone; /* one model at a time */
	TieRemasterImportProgress* progress;
} ShipPool;

/* The largest OPT first, so that no large one is left for the end, when the other threads have nothing to do. */
static int CompareShips(const void* a, const void* b) {
	const ShipModel* x = a;
	const ShipModel* y = b;
	return x->size != y->size ? (x->size < y->size ? 1 : -1) : strcmp(x->model, y->model);
}

/* Adds `model` to the pool when TFTC-C has it. `dir` is where its GLB goes. */
static bool AddShip(ShipPool* pool, const char* source, const char* dir, const char* model, bool shot) {
	ShipModel* ship = &pool->models[pool->count];
	char rel[96];
	SDL_PathInfo info;
	snprintf(rel, sizeof rel, "FlightModels/%s.opt", model);
	*ship = (ShipModel) { .model = model, .shot = shot };
	if (!Xwau_FindFile(source, rel, ship->opt, sizeof ship->opt)) {
		Report(rel, "TFTC-C has no such file; the original %s is drawn.", shot ? "shot" : "ship");
		return true;
	}
	if (!PathFormat(ship->glb, sizeof ship->glb, "%s/%s.glb", dir, model))
		return false;
	ship->size = SDL_GetPathInfo(ship->opt, &info) ? info.size : 0;
	++pool->count;
	return true;
}

static int ShipWorker(void* user) {
	ShipPool* pool = user;
	for (;;) {
		const int i = Aeron_AtomicAdd(&pool->next, 1);
		if (i >= pool->count || Cancelled(pool->progress))
			break;
		ShipModel* ship = &pool->models[i];
		if (pool->alone)
			ClearReportFatal();
		ship->failed = !CookModel(&pool->conversion, &pool->cook, ship->opt, ship->model, ship->glb);
		Step(pool->progress);
	}
	bc7_codec_clear_cache(); /* the cache belongs to the thread */
	return 0;
}

static void CookShips(ShipPool* pool, int workers) {
	AeronThread* threads[32];
	int started = 0;
	SetPhase(pool->progress, TIE_REMASTER_PHASE_SHIPS, pool->count);
	Aeron_AtomicStore(&pool->next, 0);
	pool->alone = workers < 2;
	while (started + 1 < workers && started < (int)(sizeof threads / sizeof threads[0]) &&
		   (threads[started] = Aeron_ThreadCreate("ship-import", ShipWorker, pool)))
		++started;
	ShipWorker(pool); /* this thread is a worker too */
	for (int i = 0; i < started; ++i)
		Aeron_ThreadJoin(threads[i]);
}

/* Converts the ships of remastered_ship_table.h, and the shots of remastered_bolt_table.h, several at a time as OpenXWA's
 * mod importer does (tools/mod_importer/models.c). */
static bool ConvertShips(ShipPool* pool, const char* source, const char* dir, int jobs, TieRemasterReuse* reuse,
						 TieRemasterImportProgress* progress, int* count) {
	char bolts[TIE_REMASTER_PATH_MAX], skins[TIE_REMASTER_PATH_MAX];
	if (!PathFormat(skins, sizeof skins, "%s/skins.tmp", dir) || !UseShipSkins(&pool->conversion, skins))
		return Fail(progress, "Could not write into %s.", dir);
	if (!PathFormat(bolts, sizeof bolts, "%s/bolts", dir) || !MakeDirs(bolts))
		return Fail(progress, "Could not create %s. Check that the destination can be written to.", bolts);
	bool ok = true;
	for (size_t i = 0; ok && i < TIE_REMASTERED_SHIP_COUNT; ++i)
		ok = ShipListedBefore(i) || AddShip(pool, source, dir, kTieRemasteredShips[i].model, false);
	for (size_t i = 0; ok && i < TIE_REMASTERED_BOLT_COUNT; ++i)
		ok = AddShip(pool, source, bolts, kTieRemasteredBolts[i].model, true);
	if (!ok)
		return Fail(progress, "The destination path is too long.");
	qsort(pool->models, (size_t)pool->count, sizeof *pool->models, CompareShips);

	/* Half of the threads convert a model each, and the compression of each one's pictures takes two. */
	const int workers = jobs > 3 ? jobs / 2 : 1;
	bc7_codec_set_max_threads(workers > 1 ? (unsigned)(jobs / workers) : 0);
	ClearReportFatal();
	CookShips(pool, workers);
	/* A fatal report doesn't say which thread it came from, and CookModel then fails every model that it checks. So the
	 * ships are converted again one at a time, and only the ones with a fatal report fail. */
	if (workers > 1 && ReportFatalMessage() && !Cancelled(progress))
		CookShips(pool, 1);
	bc7_codec_set_max_threads(0);
	for (int i = 0; i < pool->count && !Cancelled(progress); ++i) {
		const ShipModel* ship = &pool->models[i];
		if (ship->failed) {
			Report(ship->model, "not converted; the original %s is drawn.", ship->shot ? "shot" : "ship");
			TieRemasterReuse_Spoil(reuse);
		} else if (!ship->shot) {
			++*count;
		}
	}
	return true;
}

static bool MakeShips(const char* source, const char* target, int jobs, TieRemasterReuse* reuse,
					  TieRemasterImportProgress* progress, int* count) {
	char dir[TIE_REMASTER_PATH_MAX];
	if (!PathFormat(dir, sizeof dir, "%s/ships", target) || !MakeDirs(dir))
		return Fail(progress, "Could not create %s. Check that the destination can be written to.", dir);
	SetReportProgram("opt2gltf");
	ShipPool pool = { .progress = progress };
	aeron_gltf_cook_default_options(&pool.cook);
	pool.models = calloc(TIE_REMASTERED_SHIP_COUNT + TIE_REMASTERED_BOLT_COUNT, sizeof *pool.models);
	const bool ok = ModelConversion_InitXwau(&pool.conversion, source) && pool.conversion.missions && pool.models
						? ConvertShips(&pool, source, dir, jobs, reuse, progress, count)
						: Fail(progress, "The computer ran out of memory.");
	ModelConversion_Free(&pool.conversion);
	free(pool.models);
	return ok;
}

/* Stands for what the ships are made from besides the TFTC-C folder. */
static uint64_t ShipsIdentity(void) {
	const int versions[] = { TIE_REMASTER_SHIPS_VERSION, TIE_REMASTER_BOLTS_VERSION, MODEL_CONVERSION_VERSION,
							 GLTF_COOK_VERSION };
	uint64_t hash = TieRemasterReuse_Hash(TIE_REMASTER_HASH_START, versions, sizeof versions);
	hash = TieRemasterReuse_Hash(hash, kShipSkins, sizeof kShipSkins);
	for (size_t i = 0; i < TIE_REMASTERED_SHIP_COUNT; ++i)
		hash = TieRemasterReuse_Hash(hash, kTieRemasteredShips[i].model, strlen(kTieRemasteredShips[i].model) + 1);
	for (size_t i = 0; i < TIE_REMASTERED_BOLT_COUNT; ++i)
		hash = TieRemasterReuse_Hash(hash, kTieRemasteredBolts[i].model, strlen(kTieRemasteredBolts[i].model) + 1);
	return hash;
}

/* Makes the ships, or keeps the ones of the import that is replaced. */
static bool ImportShips(const char* source, const char* target, int jobs, TieRemasterReuse* reuse,
						TieRemasterImportProgress* progress, int* count) {
	const uint64_t identity = ShipsIdentity();
	char dir[TIE_REMASTER_PATH_MAX];
	SetPhase(progress, TIE_REMASTER_PHASE_SHIPS, 0);
	if (TieRemasterReuse_Keep(reuse, "ships", identity, target, "ships", count, 1))
		return true;
	*count = 0;
	TieRemasterReuse_Watch(reuse);
	/* The converter also reads files of this folder without looking them up, such as SPACECRAFT0.LST, so the whole folder
	 * is looked up here. */
	Xwau_FindDir(source, "FlightModels", dir, sizeof dir);
	if (!MakeShips(source, target, jobs, reuse, progress, count))
		return false;
	if (!Cancelled(progress))
		TieRemasterReuse_Record(reuse, "ships", identity, target, "ships", count, 1);
	return true;
}

/* ---- Sounds --------------------------------------------------------------- */

/* The line of each ship in TFTC-C's sound lists, which is the number of its object type in X-Wing Alliance. */
static const uint8_t kSoundLines[] = {
	[TIE_SPECIES_X_WING] = 1,
	[TIE_SPECIES_Y_WING] = 2,
	[TIE_SPECIES_A_WING] = 3,
	[TIE_SPECIES_B_WING] = 4,
	[TIE_SPECIES_TIE_FIGHTER] = 5,
	[TIE_SPECIES_TIE_INTERCEPTOR] = 6,
	[TIE_SPECIES_TIE_BOMBER] = 7,
	[TIE_SPECIES_TIE_ADVANCED] = 8,
	[TIE_SPECIES_TIE_DEFENDER] = 9,
	[TIE_SPECIES_MISSILE_BOAT] = 12,
	[TIE_SPECIES_T_WING] = 13,
	[TIE_SPECIES_Z_95_HEADHUNTER] = 14,
	[TIE_SPECIES_R_41_STARCHASER] = 15,
	[TIE_SPECIES_ASSAULT_GUNBOAT] = 16,
	[TIE_SPECIES_SHUTTLE] = 50,
	[TIE_SPECIES_ESCORT_SHUTTLE] = 51,
	[TIE_SPECIES_PATROL_CRAFT] = 55,
	[TIE_SPECIES_SCOUT_CRAFT] = 56,
	[TIE_SPECIES_TRANSPORT] = 52,
	[TIE_SPECIES_ASSAULT_TRANSPORT] = 53,
	[TIE_SPECIES_ESCORT_TRANSPORT] = 54,
	[TIE_SPECIES_TUG] = 43,
	[TIE_SPECIES_UTILITY_TUG] = 44,
	[TIE_SPECIES_HEAVY_LIFTER] = 45,
	[TIE_SPECIES_FREIGHTER] = 91,
	[TIE_SPECIES_CARGO_FERRY] = 92,
	[TIE_SPECIES_MODULAR_CONVEYOR] = 93,
	[TIE_SPECIES_CONTAINER_TRANSPORT] = 94,
	[TIE_SPECIES_MUURIAN_TRANSPORT] = 57,
	[TIE_SPECIES_CORELLIAN_TRANSPORT] = 58,
	[TIE_SPECIES_CORELLIAN_CORVETTE] = 126,
	[TIE_SPECIES_MODIFIED_CORVETTE] = 127,
	[TIE_SPECIES_NEBULON_B_FRIGATE] = 128,
	[TIE_SPECIES_NEBULON_B_2_FRIGATE] = 129,
	[TIE_SPECIES_C_3_PASSENGER_LINER] = 130,
	[TIE_SPECIES_CARRACK_CRUISER] = 131,
	[TIE_SPECIES_STRIKE_CRUISER] = 132,
	[TIE_SPECIES_ESCORT_CARRIER] = 133,
	[TIE_SPECIES_DREADNAUGHT] = 134,
	[TIE_SPECIES_CALAMARI_CRUISER] = 135,
	[TIE_SPECIES_LIGHT_CALAMARI_CRUISER] = 136,
	[TIE_SPECIES_INTERDICTOR] = 137,
	[TIE_SPECIES_VICTORY_STAR_DESTROYER] = 138,
	[TIE_SPECIES_IMPERIAL_STAR_DESTROYER] = 139,
	[TIE_SPECIES_PLATFORM_XQ1] = 153,
	[TIE_SPECIES_PLATFORM_XQ2] = 154,
	[TIE_SPECIES_PLATFORM_XQ3] = 155,
	[TIE_SPECIES_PLATFORM_XQ4] = 156,
	[TIE_SPECIES_PLATFORM_XQ5] = 157,
	[TIE_SPECIES_PLATFORM_XQ6] = 158,
	[TIE_SPECIES_PLATFORM_1] = 159,
	[TIE_SPECIES_PLATFORM_2] = 194,
	[TIE_SPECIES_PLATFORM_3] = 195,
	[TIE_SPECIES_FACTORY] = 160,
};

enum {
	SOUND_SPECIES = sizeof kSoundLines / sizeof kSoundLines[0],
	/* Sfx_Weapon.lst has ten lines for each ship. The game uses the first nine: the Rebel, Imperial and ion lasers,
	 * each with its turbo version, and the starships' Rebel, Imperial and ion lasers. */
	SOUND_WEAPON_LINES = 10,
	SOUND_WEAPONS = 9,
	/* SFXBLASTNEW.LST has the sounds for every ship. Its first line is XWA's sound 4, and what is used ends with the
	 * explosions, before the hits and alarms. */
	SOUND_GENERIC_FIRST = 4,
	SOUND_GENERIC_LAST = 39,
	SOUND_LINES_MAX = 4096
};

/* The game's number of each weapon's sound, and XWA's number of the weapon, which the ships' .ini files use. */
static const struct {
	uint8_t sound;
	uint16_t xwa_weapon;
} kSoundWeapons[SOUND_WEAPONS] = { { 4, 280 },  { 5, 281 },  { 6, 282 },  { 7, 283 }, { 8, 284 },
								   { 9, 285 }, { 12, 288 }, { 13, 289 }, { 14, 290 } };

/* The lists with one line for each ship. Not all of them play yet; the rest is imported with them, so that the
 * next sounds don't need another import. */
static const struct {
	const char* list;
	const char* bank; /* its name in sounds.tsv */
} kShipSounds[] = {
	{ "Sfx_FlyBy", "fly_by" },
	{ "Sfx_Interior", "engine" },
	{ "Sfx_HyperStart", "hyper_start" },
	{ "Sfx_HyperZoom", "hyper_zoom" },
	{ "Sfx_HyperEnd", "hyper_end" },
	{ "Sfx_EnterHyperspace", "jump_out" },
	{ "Sfx_ExitHyperspace", "jump_in" },
	{ "Sfx_StarshipAmbient", "ambient" },
	{ "Sfx_EngineWash", "engine_wash" },
};

typedef struct SoundImport {
	const char* source;
	const char* dir; /* the sounds folder of the import */
	FILE* table;
	int files;
	bool failed; /* a file could not be written */
} SoundImport;

/* The lines of Wave/<name>.lst, to free. Lines without a file name take no place, as in XWA. */
static XwauSoundLine* ReadSoundList(const char* source, const char* name, int* count) {
	char rel[96], path[TIE_REMASTER_PATH_MAX];
	size_t size = 0;
	*count = 0;
	snprintf(rel, sizeof rel, "Wave/%s.lst", name);
	char* text = Xwau_FindFile(source, rel, path, sizeof path) ? ReadWholeFile(path, &size) : NULL;
	XwauSoundLine* lines = text ? calloc(SOUND_LINES_MAX, sizeof *lines) : NULL;
	if (!lines)
		Report(rel, "can't be read; its sounds stay the original ones.");
	for (const char* at = lines ? text : ""; *at && *count < SOUND_LINES_MAX;) {
		char line[256];
		const size_t length = strcspn(at, "\n");
		snprintf(line, sizeof line, "%.*s", (int)(length < sizeof line ? length : sizeof line - 1), at);
		*count += XwauSoundBanks_ParseLine(line, &lines[*count]);
		at += length + (at[length] == '\n');
	}
	free(text);
	return lines;
}

/* Copies Wave/<folder>/<sound> once, as a file that the game can play, and adds a line to the table. Some lists name
 * files that TFTC-C doesn't have: those get no line, and the game uses the sound for every ship, or the original. */
static void AddSound(SoundImport* import, const char* bank, int species, int number, const char* folder,
					 const XwauSoundLine* sound) {
	char rel[TIE_REMASTER_PATH_MAX], from[TIE_REMASTER_PATH_MAX], to[TIE_REMASTER_PATH_MAX];
	if (import->failed || !PathFormat(rel, sizeof rel, "Wave/%s/%s", folder, sound->name) ||
		!PathFormat(to, sizeof to, "%s/%s", import->dir, folder) || !Xwau_FindFile(import->source, rel, from, sizeof from))
		return;
	const bool made = MakeDirs(to) && PathFormat(to, sizeof to, "%s/%s/%s", import->dir, folder, sound->name);
	if (made && !IsFile(to)) {
		size_t size = 0, converted_size = 0;
		uint8_t* converted = NULL;
		char* wav = ReadWholeFile(from, &size);
		const XwauWavResult result =
			wav ? XwauSoundBanks_ConvertWav((const uint8_t*)wav, size, &converted, &converted_size) : XWAU_WAV_BAD;
		if (result == XWAU_WAV_BAD)
			Report(rel, "isn't a sound that can be played.");
		else if (converted ? WriteWholeFile(to, converted, converted_size) : WriteWholeFile(to, wav, size))
			++import->files;
		else
			import->failed = true;
		free(converted);
		free(wav);
		if (result == XWAU_WAV_BAD)
			return;
	}
	import->failed |= !made || fprintf(import->table, "%s %d %d %d %d %s/%s\n", bank, species, number, sound->volume,
									   sound->distance, folder, sound->name) < 0;
}

/* The weapon sounds of a ship: those of its lines in Sfx_Weapon.lst, except where the [Sound] section of its .ini
 * says otherwise. The Star Destroyers name several sounds of Sfx_WeaponRange.lst for a weapon, and each shot plays any
 * one of them. As in XWA, a range that goes past the end of that list doesn't count. */
static void AddWeaponSounds(SoundImport* import, int species, const char* model, const XwauSoundLine* weapons,
							int weapon_count, const XwauSoundLine* ranges, int range_count,
							const XwauSoundLine* generic, int generic_count) {
	XwauSection section;
	if (!XwauSection_ReadModel(import->source, model, "Sound", XWAU_RULES_CPP, &section))
		return;
	/* "Empire", which the assault transport has, plays the sounds for every ship instead, and the plain Imperial laser
	 * for the turbo one. The other names that XWA's hook knows aren't on any ship of the game. */
	char behavior[64];
	XwauSection_Text(&section, "WeaponSoundBehavior", behavior, sizeof behavior);
	const bool empire = strcmp(behavior, "Empire") == 0;
	for (int i = 0; i < SOUND_WEAPONS; ++i) {
		const int sound = kSoundWeapons[i].sound, line = kSoundLines[species] * SOUND_WEAPON_LINES + i;
		if (empire) {
			if (sound == 7 && generic_count > 6 - SOUND_GENERIC_FIRST)
				AddSound(import, "weapon", species, sound, "FE_HIGH_RES", &generic[6 - SOUND_GENERIC_FIRST]);
			continue;
		}
		char key[64];
		snprintf(key, sizeof key, "WeaponSoundRangeStart_%d", kSoundWeapons[i].xwa_weapon);
		const long long first = XwauSection_IntOr(&section, key, -1);
		snprintf(key, sizeof key, "WeaponSoundRangeCount_%d", kSoundWeapons[i].xwa_weapon);
		const long long count = XwauSection_IntOr(&section, key, -1);
		if (first >= 0 && count > 0 && first <= range_count && count <= range_count - first) {
			for (long long k = first; k < first + count; ++k)
				AddSound(import, "weapon", species, sound, "Sfx_WeaponRange", &ranges[k]);
		} else if (line < weapon_count) {
			AddSound(import, "weapon", species, sound, "Sfx_Weapon", &weapons[line]);
		}
	}
	XwauSection_Free(&section);
}

/* The TFTC-C model of a species, or "" when it keeps the original one. */
static const char* SoundModel(int species) {
	for (size_t i = 0; i < TIE_REMASTERED_SHIP_COUNT; ++i)
		if (kTieRemasteredShips[i].species == species)
			return kTieRemasteredShips[i].model;
	return "";
}

/* Copies TFTC-C's flight sound effects and writes sounds.tsv, which the game reads (tie_runtime/audio/tftc_sounds.c).
 * Without TFTC-C's lists, the original sounds stay. */
static bool ImportSounds(const char* source, const char* target, TieRemasterImportProgress* progress, int* files) {
	const int banks = (int)(sizeof kShipSounds / sizeof kShipSounds[0]);
	char dir[TIE_REMASTER_PATH_MAX], tsv[TIE_REMASTER_PATH_MAX];
	SetPhase(progress, TIE_REMASTER_PHASE_SOUNDS, 1 + banks);
	if (PathFormat(dir, sizeof dir, "%s/sounds", target))
		RemoveTree(dir); /* an import that stopped here can have left a file cut short */
	if (!dir[0] || !MakeDirs(dir) || !PathFormat(tsv, sizeof tsv, "%s/sounds.tsv", dir))
		return Fail(progress, "Could not create %s. Check that the destination can be written to.", dir);
	SoundImport import = { .source = source, .dir = dir, .table = fopen(tsv, "wb") };
	if (!import.table)
		return Fail(progress, "Could not write %s.", tsv);
	fprintf(import.table, "# bank species sound volume distance file (written by the Remastered importer)\n");

	int generic_count = 0, weapon_count = 0, range_count = 0;
	XwauSoundLine* generic = ReadSoundList(source, "SFXBLASTNEW", &generic_count);
	XwauSoundLine* weapons = ReadSoundList(source, "Sfx_Weapon", &weapon_count);
	XwauSoundLine* ranges = ReadSoundList(source, "Sfx_WeaponRange", &range_count);
	for (int i = 0; i < generic_count && i <= SOUND_GENERIC_LAST - SOUND_GENERIC_FIRST; ++i)
		AddSound(&import, "generic", 0, SOUND_GENERIC_FIRST + i, "FE_HIGH_RES", &generic[i]);
	for (int species = 0; species < SOUND_SPECIES; ++species)
		if (kSoundLines[species])
			AddWeaponSounds(&import, species, SoundModel(species), weapons, weapon_count, ranges, range_count, generic,
							generic_count);
	free(generic);
	free(weapons);
	free(ranges);
	Step(progress);

	for (int i = 0; i < banks && !Cancelled(progress); ++i) {
		int count = 0;
		XwauSoundLine* lines = ReadSoundList(source, kShipSounds[i].list, &count);
		for (int species = 0; species < SOUND_SPECIES; ++species)
			if (kSoundLines[species] && kSoundLines[species] < count)
				AddSound(&import, kShipSounds[i].bank, species, 0, kShipSounds[i].list, &lines[kSoundLines[species]]);
		free(lines);
		Step(progress);
	}
	*files = import.files;
	if (fclose(import.table) != 0 || import.failed)
		return Fail(progress, "Could not write into %s. Check the free space.", dir);
	return true;
}

/* ---- Map icons ------------------------------------------------------------ */

/* Imports the icons of the maps into <target>/map. Returns how many there are; without them the original maps stay, so
 * this never stops the import. */
static int ImportMapIcons(const char* source, const char* target, TieRemasterImportProgress* progress) {
	char dir[TIE_REMASTER_PATH_MAX], problem[TIE_REMASTER_PATH_MAX + 128];
	SetPhase(progress, TIE_REMASTER_PHASE_MAP, 1);
	if (!PathFormat(dir, sizeof dir, "%s/map", target))
		return 0;
	RemoveTree(dir); /* what an import that stopped here left */
	snprintf(problem, sizeof problem, "could not create %s", dir);
	const int icons = MakeDirs(dir) ? MapIcons_Import(source, dir, problem, sizeof problem) : 0;
	if (!icons)
		Aeron_LogWarn("tie.remastered", "The maps keep their original icons: %s", problem);
	Step(progress);
	return icons;
}

/* ---- Dialogue screens ----------------------------------------------------- */

/* The weights of the network that restores the pictures, beside the light bake's. */
#define TIE_REMASTER_SCREEN_WEIGHTS "realesr-general-x4v3.tza"

static void StartScreens(void* context, int images) { SetPhase(context, TIE_REMASTER_PHASE_SCREENS, images); }
static void StepScreens(void* context) { Step(context); }
static bool ScreensCancelled(void* context) { return Cancelled(context); }

/* Restores the screens of the dialogues from the art of an original installation, or keeps the ones that `current`, the
 * import in use, already has. Returns how many there are; without them the original screens stay, so this never stops
 * the import. The cutscenes share the folder, so they are kept with the screens, and `cutscenes` gets how many. */
static int ImportScreens(const TieRemasterImportOptions* options, const char* target, const char* current, int jobs,
						 TieRemasterImportProgress* progress, int* cutscenes) {
	const char* const games[] = { options->tie95, options->tie98 };
	const ScreensProgress follow = { progress, StartScreens, StepScreens, ScreensCancelled };
	char dir[TIE_REMASTER_PATH_MAX], path[TIE_REMASTER_PATH_MAX], problem[TIE_REMASTER_PATH_MAX + 128];
	SetPhase(progress, TIE_REMASTER_PHASE_SCREENS, 0);
	if (!PathFormat(dir, sizeof dir, "%s/screens", target))
		return 0;
	RemoveTree(dir); /* what an import that stopped here left */
	const int kept = current ? TieRemasterFolder_Screens(current) : 0;
	const int kept_cutscenes = current ? TieRemasterFolder_Cutscenes(current) : 0;
	if (kept && kept_cutscenes && PathFormat(path, sizeof path, "%s/screens", current)) {
		if (TieRemasterReuse_Copy(path, dir)) {
			*cutscenes = kept_cutscenes;
			return kept;
		}
		RemoveTree(dir);
	}
	snprintf(problem, sizeof problem, "the folder of the original game isn't set");
	const bool ready = cnn_network_path(TIE_REMASTER_SCREEN_WEIGHTS, path, sizeof path);
	if (!ready)
		snprintf(problem, sizeof problem, TIE_REMASTER_SCREEN_WEIGHTS " is missing");
	for (size_t i = 0; ready && i < sizeof games / sizeof games[0] && !Cancelled(progress); ++i) {
		const int made = games[i][0] ? Screens_Import(games[i], path, dir, jobs, &follow, problem, sizeof problem) : 0;
		if (made)
			return made;
		RemoveTree(dir);
	}
	if (!Cancelled(progress))
		Aeron_LogWarn("tie.remastered", "The dialogues keep their original screens: %s", problem);
	return 0;
}

static void StartCutscenes(void* context, int images) { SetPhase(context, TIE_REMASTER_PHASE_CUTSCENES, images); }

/* Restores the cutscenes. Returns how many there are; without them the original ones play, so this never stops the
 * import either. `failed` gets how many could not be made. */
static int ImportCutscenes(const TieRemasterImportOptions* options, const char* target,
						   TieRemasterImportProgress* progress, int* failed) {
	const char* const games[] = { options->tie95, options->tie98 };
	const ScreensProgress follow = { progress, StartCutscenes, StepScreens, ScreensCancelled };
	const uint64_t started = Aeron_NowUs();
	char dir[TIE_REMASTER_PATH_MAX], path[TIE_REMASTER_PATH_MAX];
	char problem[TIE_REMASTER_PATH_MAX + 128] = "the folder of the original game isn't set";
	SetPhase(progress, TIE_REMASTER_PHASE_CUTSCENES, 0);
	if (!PathFormat(dir, sizeof dir, "%s/screens", target))
		return 0;
	if (!cnn_network_path(TIE_REMASTER_SCREEN_WEIGHTS, path, sizeof path)) {
		Aeron_LogWarn("tie.remastered", "The cutscenes keep their original art: " TIE_REMASTER_SCREEN_WEIGHTS " is missing");
		return 0;
	}
	const int jobs = options->jobs > 0 ? options->jobs : Aeron_CpuThreadCount();
	for (size_t i = 0; i < sizeof games / sizeof games[0] && !Cancelled(progress); ++i) {
		const int made = games[i][0] ? Cutscenes_Import(games[i], path, dir, jobs, &follow, failed, problem, sizeof problem) : 0;
		if (made) {
			Aeron_LogInfo("tie.remastered", "%d cutscenes restored in %.0f s", made,
						  (double)(Aeron_NowUs() - started) / 1000000.0);
			return made;
		}
	}
	if (!Cancelled(progress))
		Aeron_LogWarn("tie.remastered", "The cutscenes keep their original art: %s", problem);
	return 0;
}

static void StartMapScreens(void* context, int images) { SetPhase(context, TIE_REMASTER_PHASE_MAP_SCREENS, images); }

/* Restores the screens around the briefing map, or keeps the ones that came with the screens of `current`, the import in
 * use. Returns how many there are; without them the original ones stay, so this never stops the import either. */
static int ImportMapScreens(const TieRemasterImportOptions* options, const char* target, const char* current,
							TieRemasterImportProgress* progress) {
	const char* const games[] = { options->tie95, options->tie98 };
	const ScreensProgress follow = { progress, StartMapScreens, StepScreens, ScreensCancelled };
	const uint64_t started = Aeron_NowUs();
	char dir[TIE_REMASTER_PATH_MAX], map[TIE_REMASTER_PATH_MAX], path[TIE_REMASTER_PATH_MAX];
	char problem[TIE_REMASTER_PATH_MAX + 128] = "the folder of the original game isn't set";
	SetPhase(progress, TIE_REMASTER_PHASE_MAP_SCREENS, 0);
	if (!PathFormat(dir, sizeof dir, "%s/screens", target) || !PathFormat(map, sizeof map, "%s/MAP", dir))
		return 0;
	const int kept = current && IsDir(map) ? TieRemasterFolder_MapScreens(current) : 0;
	if (kept)
		return kept;
	RemoveTree(map); /* an older importer made them */
	if (!cnn_network_path(TIE_REMASTER_SCREEN_WEIGHTS, path, sizeof path)) {
		Aeron_LogWarn("tie.remastered", "The briefing map keeps its original screen: " TIE_REMASTER_SCREEN_WEIGHTS " is missing");
		return 0;
	}
	const int jobs = options->jobs > 0 ? options->jobs : Aeron_CpuThreadCount();
	for (size_t i = 0; i < sizeof games / sizeof games[0] && !Cancelled(progress); ++i) {
		const int made = games[i][0] ? MapScreens_Import(games[i], path, dir, jobs, &follow, problem, sizeof problem) : 0;
		if (made) {
			Aeron_LogInfo("tie.remastered", "%d map screens restored in %.0f s", made,
						  (double)(Aeron_NowUs() - started) / 1000000.0);
			return made;
		}
		RemoveTree(map);
	}
	if (!Cancelled(progress))
		Aeron_LogWarn("tie.remastered", "The briefing map keeps its original screen: %s", problem);
	return 0;
}

static bool WriteManifest(const char* target, const char* source, int music, int cubes, int missions, int clips,
						  int cockpits, int ships, int sounds, int map_icons, int screens, int cutscenes,
						  int failed_cutscenes, int map_screens, TieRemasterImportProgress* progress) {
	char path[TIE_REMASTER_PATH_MAX], text[2 * TIE_REMASTER_PATH_MAX + 512], quoted[2 * TIE_REMASTER_PATH_MAX];
	char date[32];
	const time_t now = time(NULL);
	const struct tm* utc = gmtime(&now);
	if (!utc || !strftime(date, sizeof date, "%Y-%m-%d", utc))
		snprintf(date, sizeof date, "unknown");
	size_t q = 0;
	for (const char* c = source; *c && q + 2 < sizeof quoted; ++c) {
		if (*c == '"' || *c == '\\')
			quoted[q++] = '\\';
		quoted[q++] = *c;
	}
	quoted[q] = '\0';
	const int length = snprintf(text, sizeof text,
								"# Written by the OpenTIE Remastered importer. Do not edit.\n"
								"format: %d\nimported: %s\nsource: \"%s\"\nsky_version: %d\n"
								"music_files: %d\nsky_cubes: %d\nsky_missions: %d\n"
								"explosions_version: %d\nexplosion_clips: %d\n"
								"cockpit_version: %d\ncockpits: %d\n"
								"ships_version: %d\nships: %d\nbolts_version: %d\n"
								"sounds_version: %d\nsound_files: %d\n"
								"map_version: %d\nmap_icons: %d\n"
								"screens_version: %d\nscreens: %d\n"
								"cutscenes_version: %d\ncutscenes: %d\n"
								"map_screens_version: %d\nmap_screens: %d\n",
								TIE_REMASTER_FORMAT, date, quoted, TIE_REMASTER_SKY_VERSION, music, cubes, missions,
								TIE_REMASTER_EXPLOSIONS_VERSION, clips, TIE_REMASTER_COCKPIT_VERSION, cockpits,
								TIE_REMASTER_SHIPS_VERSION, ships, TIE_REMASTER_BOLTS_VERSION,
								TIE_REMASTER_SOUNDS_VERSION, sounds, TIE_REMASTER_MAP_VERSION, map_icons,
								TIE_REMASTER_SCREENS_VERSION, screens,
								failed_cutscenes ? 0 : TIE_REMASTER_CUTSCENES_VERSION, /* 0: the next import tries again */
								cutscenes, map_screens ? TIE_REMASTER_MAP_SCREENS_VERSION : 0, map_screens);
	if (!PathFormat(path, sizeof path, "%s/%s", target, TIE_REMASTER_MANIFEST) || length <= 0 ||
		(size_t)length >= sizeof text || !WriteWholeFile(path, text, (size_t)length))
		return Fail(progress, "Could not write %s.", path);
	return true;
}

void TieRemasterImport_ProgressInit(TieRemasterImportProgress* progress, TieRemasterImportProgress* beside) {
	memset(progress, 0, sizeof *progress);
	memset(beside, 0, sizeof *beside);
	progress->beside = beside;
	beside->beside = progress;
}

const char* TieRemasterImport_PhaseName(TieRemasterImportPhase phase) {
	static const char* const names[TIE_REMASTER_PHASE_COUNT] = { "Checking the folders", "Importing music",
																  "Converting skyboxes", "Converting explosions",
																  "Converting ships", "Converting cockpits",
																  "Computing the cockpit light", "Importing sounds",
																  "Importing the map icons",
																  "Restoring the dialogue screens", "Restoring the cutscenes",
																  "Restoring the map screens", "Finishing" };
	return (unsigned)phase < TIE_REMASTER_PHASE_COUNT ? names[phase] : "";
}

/* The parts that only need the CPU, which are made while the GPU computes the cockpit light. */
typedef struct BesideParts {
	const TieRemasterImportOptions* options;
	const char* target;
	const char* current; /* the import in use, or NULL */
	TieRemasterReuse* reuse;
	TieRemasterImportProgress* progress; /* their own */
	int jobs;
	int cubes, listed, skipped, clips, sounds, map_icons, screens;
	int cutscenes; /* how many were kept from the import in use */
	bool ok;
} BesideParts;

static int MakeBesideParts(void* user) {
	BesideParts* parts = user;
	const TieRemasterImportOptions* options = parts->options;
	TieRemasterImportProgress* progress = parts->progress;
	parts->ok = ImportSkyboxes(options->source, parts->target, parts->jobs, parts->reuse, progress, &parts->cubes,
							   &parts->listed, &parts->skipped);
	bc7_codec_set_max_threads(1); /* each of the explosions' threads encodes its own pictures */
	if (parts->ok && !Cancelled(progress))
		parts->ok = ImportExplosions(options->source, parts->target, parts->jobs, progress, &parts->clips);
	bc7_codec_set_max_threads(0);
	if (parts->ok && !Cancelled(progress))
		parts->ok = ImportSounds(options->source, parts->target, progress, &parts->sounds);
	if (parts->ok && !Cancelled(progress))
		parts->map_icons = ImportMapIcons(options->source, parts->target, progress);
	if (parts->ok && !Cancelled(progress))
		parts->screens =
			ImportScreens(options, parts->target, parts->current, parts->jobs, progress, &parts->cutscenes);
	if (!parts->ok)
		Aeron_AtomicStore(&progress->cancel, 1); /* stops the light */
	SetPhase(progress, TIE_REMASTER_PHASE_CHECK, 0);
	return 0;
}

/* Makes the cockpit light, and the other parts beside it. Each side gets half of the threads, so that together they
 * don't take the ones that `jobs` leaves free. */
static bool ImportLightAndBesideParts(BesideParts* parts, TieRemasterImportProgress* progress) {
	const int jobs = parts->options->jobs > 0 ? parts->options->jobs : Aeron_CpuThreadCount();
	parts->jobs = jobs > 1 ? jobs / 2 : 1;
	SetReportProgram(NULL);
	ToolLog_SetSink(LogToolLine, NULL);
	AeronThread* thread = Aeron_ThreadCreate("remastered-import-beside", MakeBesideParts, parts);
	if (!thread)
		MakeBesideParts(parts);
	ImportCockpitLight(parts->target, parts->jobs, parts->reuse, progress);
	if (thread)
		Aeron_ThreadJoin(thread);
	ToolLog_SetSink(NULL, NULL);
	return parts->ok || Fail(progress, "%s", parts->progress->message);
}

TieRemasterImportResult TieRemasterImport_Run(const TieRemasterImportOptions* options,
											  TieRemasterImportProgress* progress) {
	TieRemasterImportResult result = TIE_REMASTER_IMPORT_FAILED;
	char target[TIE_REMASTER_PATH_MAX], note[256];
	bool staged = false, ok = true;
	int music = 0, cockpits = 0, ships = 0;
	BesideParts beside = { .options = options, .progress = progress->beside };
	TieRemasterReuse* reuse = NULL;
	progress->message[0] = '\0';
	SetPhase(progress, TIE_REMASTER_PHASE_CHECK, 0);

	if (!TieRemasterImport_Check(options, note, sizeof note)) {
		Fail(progress, "%s", note);
		goto done;
	}
	const TieRemasterStatus status = TieRemasterFolder_Status(options->destination, NULL, 0);
	staged = status == TIE_REMASTER_STATUS_READY || status == TIE_REMASTER_STATUS_OLD_FORMAT;
	if (!PathFormat(target, sizeof target, staged ? "%s.staging" : "%s", options->destination)) {
		Fail(progress, "The destination path is too long.");
		goto done;
	}
	if (staged && IsDir(target))
		RemoveTree(target); /* an earlier staging that was never applied */
	if (!MakeDirs(target)) {
		Fail(progress, "Could not create %s. Check that the destination can be written to.", target);
		goto done;
	}

	reuse = TieRemasterReuse_Open(options->source, staged ? options->destination : NULL);
	beside.target = target;
	beside.current = staged ? options->destination : NULL;
	beside.reuse = reuse;
	ok = ImportMusic(options->source, target, progress, &music);
	if (ok && !Cancelled(progress))
		ok = ImportShips(options->source, target, options->jobs, reuse, progress, &ships);
	if (ok && !Cancelled(progress)) /* after the ships: it also builds their effect pictures */
		ok = ImportCockpits(options->source, target, progress, &cockpits);
	if (ok && !Cancelled(progress))
		ok = ImportLightAndBesideParts(&beside, progress);
	int cutscenes = beside.cutscenes, failed_cutscenes = 0;
	if (ok && !cutscenes && !Cancelled(progress)) /* after the light: both need the GPU */
		cutscenes = ImportCutscenes(options, target, progress, &failed_cutscenes);
	int map_screens = 0;
	if (ok && !Cancelled(progress))
		map_screens = ImportMapScreens(options, target, beside.current, progress);
	if (ok && !Cancelled(progress)) {
		SetPhase(progress, TIE_REMASTER_PHASE_FINISH, 1);
		TieRemasterReuse_Save(reuse, target);
		ok = WriteManifest(target, options->source, music, beside.cubes, beside.listed, beside.clips, cockpits, ships,
						   beside.sounds, beside.map_icons, beside.screens, cutscenes, failed_cutscenes, map_screens,
						   progress);
		Step(progress);
	}
	if (!ok) {
		if (staged)
			RemoveTree(target);
		goto done;
	}
	if (Cancelled(progress)) {
		if (staged)
			RemoveTree(target);
		result = TIE_REMASTER_IMPORT_CANCELLED;
		snprintf(progress->message, sizeof progress->message, "The import was cancelled.");
		goto done;
	}
	result = TIE_REMASTER_IMPORT_OK;
	snprintf(progress->message, sizeof progress->message,
			 "Imported %d music files, %d skyboxes for %d missions%s, %d explosions, %d cockpits, %d ships, "
			 "%d sounds, %d map icons, %d dialogue screens, %d map screens and %d cutscenes%s.",
			 music, beside.cubes, beside.listed, beside.skipped ? " (the rest keep the original sky)" : "", beside.clips,
			 cockpits, ships, beside.sounds, beside.map_icons, beside.screens, map_screens, cutscenes,
			 beside.screens && map_screens && cutscenes && !failed_cutscenes ? "" : " (the rest keep the original art, see the log)");

done:
	TieRemasterReuse_Close(reuse);
	Aeron_AtomicStore(&progress->result, (int)result);
	Aeron_AtomicStore(&progress->finished, 1);
	return result;
}
