#include "tie_app/setup/remastered_folder.h"

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_stdinc.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool IsDir(const char* path) {
	SDL_PathInfo info;
	return SDL_GetPathInfo(path, &info) && info.type == SDL_PATHTYPE_DIRECTORY;
}

static bool EndsWithSeparator(const char* path) {
	const size_t n = strlen(path);
	return n && (path[n - 1] == '/' || path[n - 1] == '\\');
}

/* ---- Listing and removing ------------------------------------------------------ */

typedef struct NameList {
	char** items;
	size_t count;
} NameList;

static SDL_EnumerationResult CollectName(void* user, const char* dirname, const char* name) {
	(void)dirname;
	NameList* list = user;
	char** grown = realloc(list->items, (list->count + 1) * sizeof *grown);
	if (!grown)
		return SDL_ENUM_FAILURE;
	list->items = grown;
	list->items[list->count] = SDL_strdup(name);
	if (!list->items[list->count])
		return SDL_ENUM_FAILURE;
	++list->count;
	return SDL_ENUM_CONTINUE;
}

static void FreeNames(NameList* list) {
	for (size_t i = 0; i < list->count; ++i)
		SDL_free(list->items[i]);
	free(list->items);
	memset(list, 0, sizeof *list);
}

/* Children first, then the folder. Only used on folders the importer made
 * itself ("<folder>.staging" and "<folder>.old"). */
static void RemoveTree(const char* path) {
	SDL_PathInfo info;
	if (!SDL_GetPathInfo(path, &info))
		return;
	if (info.type == SDL_PATHTYPE_DIRECTORY) {
		NameList names = { 0 };
		SDL_EnumerateDirectory(path, CollectName, &names);
		for (size_t i = 0; i < names.count; ++i) {
			char child[TIE_REMASTER_PATH_MAX];
			if (snprintf(child, sizeof child, "%s/%s", path, names.items[i]) < (int)sizeof child)
				RemoveTree(child);
		}
		FreeNames(&names);
	}
	SDL_RemovePath(path);
}

/* ---- Default folder -------------------------------------------------------------- */

bool TieRemasterFolder_Default(const char* tie98, const char* tie95, char* out, size_t cap) {
	const char* games = tie98 && tie98[0] ? tie98 : tie95;
	if (!games || !games[0])
		return false;
	char parent[TIE_REMASTER_PATH_MAX];
	if (snprintf(parent, sizeof parent, "%s", games) >= (int)sizeof parent)
		return false;
	size_t n = strlen(parent);
	while (n > 1 && (parent[n - 1] == '/' || parent[n - 1] == '\\'))
		parent[--n] = '\0';
	while (n > 0 && parent[n - 1] != '/' && parent[n - 1] != '\\')
		--n;
	if (n == 0)
		return false;
	parent[n] = '\0'; /* keeps the separator */
	return snprintf(out, cap, "%sTFRemastered", parent) < (int)cap;
}

/* ---- Status -------------------------------------------------------------------------- */

static char* ReadManifest(const char* folder) {
	char path[TIE_REMASTER_PATH_MAX];
	if (snprintf(path, sizeof path, "%s/%s", folder, TIE_REMASTER_MANIFEST) >= (int)sizeof path)
		return NULL;
	size_t size = 0;
	void* data = SDL_LoadFile(path, &size);
	if (!data)
		return NULL;
	/* SDL_LoadFile ends the data with a zero byte. */
	return data;
}

/* Reads the number of the line that starts with `key`, such as "format:". */
static bool ReadNumber(const char* text, const char* key, int* number) {
	const size_t length = strlen(key);
	for (const char* line = text; line && *line;) {
		if (strncmp(line, key, length) == 0) {
			*number = atoi(line + length);
			return true;
		}
		line = strchr(line, '\n');
		if (line)
			++line;
	}
	return false;
}

TieRemasterStatus TieRemasterFolder_Status(const char* folder, char* detail, size_t cap) {
	char note[128] = "";
	TieRemasterStatus status = TIE_REMASTER_STATUS_NONE;
	NameList names = { 0 };
	if (folder && folder[0] && IsDir(folder))
		SDL_EnumerateDirectory(folder, CollectName, &names);
	bool ours = false, foreign = false, any = false;
	for (size_t i = 0; i < names.count; ++i) {
		const char* name = names.items[i];
		if (name[0] == '.')
			continue; /* files that the OS adds */
		any = true;
		if (!strcmp(name, "Music") || !strcmp(name, "skyboxes") || !strcmp(name, "explosions") ||
			!strcmp(name, "cockpits") || !strcmp(name, "ships") || !strcmp(name, "sounds") ||
			!strcmp(name, "map") || !strcmp(name, "screens") || !strcmp(name, TIE_REMASTER_REUSE_FILE) ||
			!strcmp(name, TIE_REMASTER_MANIFEST))
			ours = true;
		else
			foreign = true;
	}
	FreeNames(&names);
	if (any) {
		char* text = foreign || !ours ? NULL : ReadManifest(folder);
		int format = 0;
		if (foreign) {
			status = TIE_REMASTER_STATUS_FOREIGN;
		} else if (text && ReadNumber(text, "format:", &format)) {
			char date[32] = "";
			const char* line = strstr(text, "imported:");
			if (line)
				sscanf(line + 9, " %31[0-9-]", date);
			status = format == TIE_REMASTER_FORMAT ? TIE_REMASTER_STATUS_READY : TIE_REMASTER_STATUS_OLD_FORMAT;
			snprintf(note, sizeof note,
					 status == TIE_REMASTER_STATUS_READY ? "Imported %s." : "Imported %s, in an older format.",
					 date[0] ? date : "earlier");
		} else {
			status = TIE_REMASTER_STATUS_INCOMPLETE;
			snprintf(note, sizeof note, "An earlier import did not finish.");
		}
		SDL_free(text);
	}
	if (detail && cap)
		snprintf(detail, cap, "%s", note);
	return status;
}

bool TieRemasterFolder_Outdated(const char* folder) {
	static const struct {
		const char* key;
		int version;
	} kParts[] = {
		{ "sky_version:", TIE_REMASTER_SKY_VERSION },
		{ "explosions_version:", TIE_REMASTER_EXPLOSIONS_VERSION },
		{ "cockpit_version:", TIE_REMASTER_COCKPIT_VERSION },
		{ "ships_version:", TIE_REMASTER_SHIPS_VERSION },
		{ "bolts_version:", TIE_REMASTER_BOLTS_VERSION },
		{ "sounds_version:", TIE_REMASTER_SOUNDS_VERSION },
		{ "map_version:", TIE_REMASTER_MAP_VERSION },
		{ "screens_version:", TIE_REMASTER_SCREENS_VERSION },
		{ "cutscenes_version:", TIE_REMASTER_CUTSCENES_VERSION },
		{ "map_screens_version:", TIE_REMASTER_MAP_SCREENS_VERSION },
	};
	char* text = folder && folder[0] ? ReadManifest(folder) : NULL;
	bool outdated = false;
	for (size_t i = 0; text && i < sizeof kParts / sizeof kParts[0]; ++i) {
		int version = 0; /* an importer that didn't know this part yet wrote no line for it */
		ReadNumber(text, kParts[i].key, &version);
		outdated |= version < kParts[i].version;
	}
	SDL_free(text);
	return outdated;
}

/* The number of the line `key`, when the part that it counts is of the version `wanted`. */
static int ReadCount(const char* folder, const char* version_key, int wanted, const char* key) {
	char* text = folder && folder[0] ? ReadManifest(folder) : NULL;
	int version = 0, count = 0;
	if (text && ReadNumber(text, version_key, &version) && version == wanted)
		ReadNumber(text, key, &count);
	SDL_free(text);
	return count;
}

int TieRemasterFolder_Screens(const char* folder) {
	return ReadCount(folder, "screens_version:", TIE_REMASTER_SCREENS_VERSION, "screens:");
}

int TieRemasterFolder_Cutscenes(const char* folder) {
	return ReadCount(folder, "cutscenes_version:", TIE_REMASTER_CUTSCENES_VERSION, "cutscenes:");
}

int TieRemasterFolder_MapScreens(const char* folder) {
	return ReadCount(folder, "map_screens_version:", TIE_REMASTER_MAP_SCREENS_VERSION, "map_screens:");
}

/* ---- Applying a staged import at start ------------------------------------------- */

bool TieRemasterFolder_ApplyStaged(const char* folder) {
	char staging[TIE_REMASTER_PATH_MAX], old[TIE_REMASTER_PATH_MAX];
	if (!folder || !folder[0] || EndsWithSeparator(folder) ||
		snprintf(staging, sizeof staging, "%s.staging", folder) >= (int)sizeof staging ||
		snprintf(old, sizeof old, "%s.old", folder) >= (int)sizeof old || !IsDir(staging))
		return false;
	if (TieRemasterFolder_Status(staging, NULL, 0) != TIE_REMASTER_STATUS_READY) {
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

bool TieRemasterFolder_HasStaged(const char* folder) {
	char staging[TIE_REMASTER_PATH_MAX];
	return folder && folder[0] && !EndsWithSeparator(folder) &&
		   snprintf(staging, sizeof staging, "%s.staging", folder) < (int)sizeof staging && IsDir(staging);
}

void TieRemasterFolder_TrimSeparators(char* path) {
	if (!path)
		return;
	size_t n = strlen(path);
	while (n > 1 && (path[n - 1] == '/' || path[n - 1] == '\\') && !(n == 3 && path[1] == ':'))
		path[--n] = '\0';
}
