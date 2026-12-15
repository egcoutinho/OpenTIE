#include "tie_app/remastered_import/import.h"

#include "env_bake.h"
#include "util.h"
#include "xwau_config.h"
#include "xwau_cube_faces.h"
#include "xwau_skyboxes.h"

#include <aeron/sync.h>

#include <SDL3/SDL_filesystem.h>

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Raise it when a change makes the same TFTC-C files give different output. */
#define TIE_REMASTER_SKY_VERSION 1
/* How bright the sky is drawn. TFTC-C's faces are dark sRGB images with no unit;
 * 2 was chosen by eye in the first mission (XWA's 40 washes the sky out). */
#define TIE_REMASTER_SKY_INTENSITY 2.0f
#define TIE_REMASTER_SKY_MAX_FACE 2048
#define TIE_REMASTER_MAX_MISSIONS 256

/* ---- Small helpers ------------------------------------------------------ */

static bool Fail(TieRemasterImportProgress* progress, const char* format, ...) {
	va_list args;
	va_start(args, format);
	vsnprintf(progress->message, sizeof progress->message, format, args);
	va_end(args);
	return false;
}

static bool Cancelled(const TieRemasterImportProgress* progress) {
	return Aeron_AtomicLoad((volatile int*)&progress->cancel) != 0;
}

static void SetPhase(TieRemasterImportProgress* progress, TieRemasterImportPhase phase, int total) {
	Aeron_AtomicStore(&progress->done, 0);
	Aeron_AtomicStore(&progress->total, total);
	Aeron_AtomicStore(&progress->phase, (int)phase);
}

static void Step(TieRemasterImportProgress* progress) { Aeron_AtomicAdd(&progress->done, 1); }

static bool EndsWithSeparator(const char* path) {
	const size_t n = strlen(path);
	return n && (path[n - 1] == '/' || path[n - 1] == '\\');
}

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

bool TieRemasterImport_DefaultDestination(const char* tie98, const char* tie95, char* out, size_t cap) {
	const char* games = tie98 && tie98[0] ? tie98 : tie95;
	if (!games || !games[0])
		return false;
	char parent[TIE_REMASTER_PATH_MAX];
	snprintf(parent, sizeof parent, "%s", games);
	size_t n = strlen(parent);
	while (n > 1 && (parent[n - 1] == '/' || parent[n - 1] == '\\'))
		parent[--n] = '\0';
	while (n > 0 && parent[n - 1] != '/' && parent[n - 1] != '\\')
		--n;
	if (n == 0)
		return false;
	parent[n] = '\0'; /* keeps the separator */
	return PathFormat(out, cap, "%sTFRemastered", parent);
}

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

static bool ReadFormat(const char* folder, int* format) {
	char path[TIE_REMASTER_PATH_MAX];
	if (!PathFormat(path, sizeof path, "%s/%s", folder, TIE_REMASTER_MANIFEST))
		return false;
	size_t size = 0;
	char* text = ReadWholeFile(path, &size);
	if (!text)
		return false;
	bool found = false;
	for (const char* line = text; line && *line;) {
		if (strncmp(line, "format:", 7) == 0) {
			*format = atoi(line + 7);
			found = true;
			break;
		}
		line = strchr(line, '\n');
		if (line)
			++line;
	}
	free(text);
	return found;
}

static void ReadImportedDate(const char* folder, char* out, size_t cap) {
	char path[TIE_REMASTER_PATH_MAX];
	out[0] = '\0';
	if (!PathFormat(path, sizeof path, "%s/%s", folder, TIE_REMASTER_MANIFEST))
		return;
	size_t size = 0;
	char* text = ReadWholeFile(path, &size);
	if (!text)
		return;
	const char* line = strstr(text, "imported:");
	if (line)
		sscanf(line + 9, " %31[0-9-]", out);
	free(text);
	(void)cap;
}

TieRemasterStatus TieRemasterImport_Status(const char* folder, char* detail, size_t cap) {
	char note[128] = "";
	TieRemasterStatus status = TIE_REMASTER_STATUS_NONE;
	size_t count = 0;
	char** names = folder && folder[0] && IsDir(folder) ? ListDir(folder, false, &count) : NULL;
	bool ours = false, foreign = false, any = false;
	for (size_t i = 0; i < count; ++i) {
		if (names[i][0] == '.')
			continue; /* files that the OS adds */
		any = true;
		if (!strcmp(names[i], "Music") || !strcmp(names[i], "skyboxes") || !strcmp(names[i], "cockpits") ||
			!strcmp(names[i], "ships") || !strcmp(names[i], TIE_REMASTER_MANIFEST))
			ours = true;
		else
			foreign = true;
	}
	FreeList(names, count);
	if (any) {
		int format = 0;
		if (foreign)
			status = TIE_REMASTER_STATUS_FOREIGN;
		else if (ours && ReadFormat(folder, &format)) {
			char date[32];
			ReadImportedDate(folder, date, sizeof date);
			status = format == TIE_REMASTER_FORMAT ? TIE_REMASTER_STATUS_READY : TIE_REMASTER_STATUS_OLD_FORMAT;
			snprintf(note, sizeof note, status == TIE_REMASTER_STATUS_READY ? "Imported %s." : "Imported %s, in an older format.",
					 date[0] ? date : "earlier");
		} else
			status = TIE_REMASTER_STATUS_INCOMPLETE;
	}
	if (status == TIE_REMASTER_STATUS_INCOMPLETE)
		snprintf(note, sizeof note, "An earlier import did not finish.");
	if (detail && cap)
		snprintf(detail, cap, "%s", note);
	return status;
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
	char note[128];
	switch (TieRemasterImport_Status(dest, note, sizeof note)) {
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

typedef struct SkyMission {
	char key[16];     /* "b1m1" */
	char cube[96];    /* "d-34-1": the cube folder's name, in lower case */
	char folder[TIE_REMASTER_PATH_MAX];
	float rotation[3]; /* yaw, pitch, roll, in degrees */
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

static bool ImportSkyboxes(const char* source, const char* target, int jobs, TieRemasterImportProgress* progress,
						   int* cubes, int* listed, int* skipped) {
	char missions_dir[TIE_REMASTER_PATH_MAX], sky_dir[TIE_REMASTER_PATH_MAX], work_dir[TIE_REMASTER_PATH_MAX],
		tsv[TIE_REMASTER_PATH_MAX];
	if (!Xwau_FindDir(source, "Missions", missions_dir, sizeof missions_dir))
		return Fail(progress, "The TFTC-C folder has no Missions folder.");
	if (!PathFormat(sky_dir, sizeof sky_dir, "%s/skyboxes", target) ||
		!PathFormat(work_dir, sizeof work_dir, "%s/.work", sky_dir) ||
		!PathFormat(tsv, sizeof tsv, "%s/missions.tsv", sky_dir) || !MakeDirs(work_dir))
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
		/* A mission of the original game has one region, the first. Its sky
		 * is Region0's cube when that loads, and AllRegions' otherwise, as
		 * the XWA Upgrade does (xwau_skyboxes.h). */
		static const char* const kPrefixes[] = { "Region0", "AllRegions" };
		bool found = false, named = false;
		float xyz[3] = { 0 };
		for (size_t k = 0; k < sizeof kPrefixes / sizeof kPrefixes[0] && !found; ++k) {
			char key[48], written[TIE_REMASTER_PATH_MAX], paths[6][XWAU_CUBE_FACE_PATH_MAX];
			XwauSection_Text(&section, kPrefixes[k], written, sizeof written);
			if (!written[0])
				continue;
			named = true;
			if (!Xwau_FindDir(source, written, m->folder, sizeof m->folder) || !XwauCubeFaces_Find(m->folder, paths))
				continue;
			for (int axis = 0; axis < 3; ++axis) {
				snprintf(key, sizeof key, "%sRotation%c", kPrefixes[k], 'X' + axis);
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
			fclose(f);
		}
	}
	RemoveTree(work_dir);
	free(missions);
	return ok;
}

/* ---- Manifest and run ------------------------------------------------------------ */

static bool WriteManifest(const char* target, const char* source, int music, int cubes, int missions,
						  TieRemasterImportProgress* progress) {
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
								"music_files: %d\nsky_cubes: %d\nsky_missions: %d\n",
								TIE_REMASTER_FORMAT, date, quoted, TIE_REMASTER_SKY_VERSION, music, cubes, missions);
	if (!PathFormat(path, sizeof path, "%s/%s", target, TIE_REMASTER_MANIFEST) || length <= 0 ||
		(size_t)length >= sizeof text || !WriteWholeFile(path, text, (size_t)length))
		return Fail(progress, "Could not write %s.", path);
	return true;
}

void TieRemasterImport_ProgressInit(TieRemasterImportProgress* progress) {
	memset(progress, 0, sizeof *progress);
}

const char* TieRemasterImport_PhaseName(TieRemasterImportPhase phase) {
	static const char* const names[TIE_REMASTER_PHASE_COUNT] = { "Checking the folders", "Importing music",
																  "Converting skyboxes", "Finishing" };
	return (unsigned)phase < TIE_REMASTER_PHASE_COUNT ? names[phase] : "";
}

TieRemasterImportResult TieRemasterImport_Run(const TieRemasterImportOptions* options,
											  TieRemasterImportProgress* progress) {
	TieRemasterImportResult result = TIE_REMASTER_IMPORT_FAILED;
	char target[TIE_REMASTER_PATH_MAX], note[256];
	bool staged = false, ok = true;
	int music = 0, cubes = 0, listed = 0, skipped = 0;
	progress->message[0] = '\0';
	SetPhase(progress, TIE_REMASTER_PHASE_CHECK, 0);

	if (!TieRemasterImport_Check(options, note, sizeof note)) {
		Fail(progress, "%s", note);
		goto done;
	}
	const TieRemasterStatus status = TieRemasterImport_Status(options->destination, NULL, 0);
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

	ok = ImportMusic(options->source, target, progress, &music);
	if (ok && !Cancelled(progress))
		ok = ImportSkyboxes(options->source, target, options->jobs, progress, &cubes, &listed, &skipped);
	if (ok && !Cancelled(progress)) {
		SetPhase(progress, TIE_REMASTER_PHASE_FINISH, 1);
		ok = WriteManifest(target, options->source, music, cubes, listed, progress);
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
			 "Imported %d music files and %d skyboxes for %d missions%s. %s", music, cubes, listed,
			 skipped ? " (the rest keep the original sky)" : "",
			 staged ? "The new import replaces the old one the next time the game starts."
					: "Restart the game to use it.");

done:
	Aeron_AtomicStore(&progress->result, (int)result);
	Aeron_AtomicStore(&progress->finished, 1);
	return result;
}

/* ---- Applying a staged import at start --------------------------------------------- */

bool TieRemasterImport_ApplyStaged(const char* folder) {
	char staging[TIE_REMASTER_PATH_MAX], old[TIE_REMASTER_PATH_MAX];
	if (!folder || !folder[0] || EndsWithSeparator(folder) ||
		!PathFormat(staging, sizeof staging, "%s.staging", folder) ||
		!PathFormat(old, sizeof old, "%s.old", folder) || !IsDir(staging))
		return false;
	if (TieRemasterImport_Status(staging, NULL, 0) != TIE_REMASTER_STATUS_READY) {
		RemoveTree(staging); /* an import that did not finish */
		return false;
	}
	if (IsDir(old))
		RemoveTree(old);
	const bool had_folder = IsDir(folder);
	if (had_folder && !SDL_RenamePath(folder, old))
		return false;
	if (!SDL_RenamePath(staging, folder)) {
		if (had_folder)
			SDL_RenamePath(old, folder);
		return false;
	}
	if (had_folder)
		RemoveTree(old);
	return true;
}
