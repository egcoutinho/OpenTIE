#include "tie_app/remastered_import/reuse.h"

#include "util.h"
#include "xwau_config.h"

#include "tie_app/setup/remastered_folder.h"

#include <aeron/log.h>
#include <aeron/sync.h>

#include <SDL3/SDL_filesystem.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The first line of the record. Change the number when the lines change. */
#define RECORD_START "# OpenTIE Remastered import record 1. Do not edit.\n"
/* The last line, so that a record that was cut short isn't used. */
#define RECORD_END "end\n"

typedef struct Lookup {
	uint64_t hash;  /* of `dir` and `rel`, to find it faster */
	uint64_t state; /* before the part read it */
	bool dir;
	char* rel;
} Lookup;

struct TieRemasterReuse {
	const char* source;
	const char* current;
	char* old;       /* the record of the import that is replaced, or NULL */
	TextBuffer text; /* the record of this import */
	AeronMutex* lock; /* guards `text`, `lookups` and `spoiled` */
	Lookup* lookups;
	size_t lookup_count;
	bool watching;
	bool spoiled;
};

/* ---- Files --------------------------------------------------------------- */

uint64_t TieRemasterReuse_Hash(uint64_t hash, const void* bytes, size_t size) {
	const uint8_t* p = bytes;
	for (size_t i = 0; i < size; ++i)
		hash = (hash ^ p[i]) * 1099511628211u;
	return hash;
}

/* The state of a file or a folder (reuse.h), or 0 when there is none. */
static uint64_t StateOf(const char* path) {
	SDL_PathInfo info;
	uint64_t hash = TIE_REMASTER_HASH_START;
	if (!SDL_GetPathInfo(path, &info))
		return 0;
	if (info.type != SDL_PATHTYPE_DIRECTORY) {
		hash = TieRemasterReuse_Hash(hash, &info.size, sizeof info.size);
		return TieRemasterReuse_Hash(hash, &info.modify_time, sizeof info.modify_time);
	}
	size_t count = 0;
	char** names = ListDir(path, true, &count);
	for (size_t i = 0; i < count; ++i) {
		char child[TIE_REMASTER_PATH_MAX];
		if (names[i][0] == '.')
			continue; /* files that the OS adds */
		const uint64_t state = PathFormat(child, sizeof child, "%s/%s", path, names[i]) ? StateOf(child) : 0;
		hash = TieRemasterReuse_Hash(hash, names[i], strlen(names[i]) + 1);
		hash = TieRemasterReuse_Hash(hash, &state, sizeof state);
	}
	FreeList(names, count);
	return hash;
}

static uint64_t SourceState(const char* source, bool dir, const char* rel) {
	char path[TIE_REMASTER_PATH_MAX];
	const bool found = dir ? Xwau_FindDir(source, rel, path, sizeof path) : Xwau_FindFile(source, rel, path, sizeof path);
	return found ? StateOf(path) : 0;
}

bool TieRemasterReuse_Copy(const char* from, const char* to) {
	if (!IsDir(from))
		return SDL_CopyFile(from, to);
	size_t count = 0;
	char** names = ListDir(from, false, &count);
	bool ok = names && MakeDirs(to);
	for (size_t i = 0; ok && i < count; ++i) {
		char source[TIE_REMASTER_PATH_MAX], target[TIE_REMASTER_PATH_MAX];
		ok = PathFormat(source, sizeof source, "%s/%s", from, names[i]) &&
			 PathFormat(target, sizeof target, "%s/%s", to, names[i]) && TieRemasterReuse_Copy(source, target);
	}
	FreeList(names, count);
	return ok;
}

/* ---- The record ----------------------------------------------------------- */

TieRemasterReuse* TieRemasterReuse_Open(const char* source, const char* current) {
	TieRemasterReuse* reuse = calloc(1, sizeof *reuse);
	if (!reuse || !(reuse->lock = Aeron_MutexCreate())) {
		free(reuse);
		return NULL;
	}
	reuse->source = source;
	reuse->current = current;
	char path[TIE_REMASTER_PATH_MAX];
	size_t size = 0;
	if (current && PathFormat(path, sizeof path, "%s/%s", current, TIE_REMASTER_REUSE_FILE) && IsFile(path))
		reuse->old = ReadWholeFile(path, &size);
	const size_t end = strlen(RECORD_END);
	if (reuse->old && (strncmp(reuse->old, RECORD_START, strlen(RECORD_START)) != 0 || size < end ||
					   strcmp(reuse->old + size - end, RECORD_END) != 0)) {
		free(reuse->old);
		reuse->old = NULL;
	}
	TextAppend(&reuse->text, "%s", RECORD_START);
	return reuse;
}

static void StopWatching(TieRemasterReuse* reuse) {
	if (reuse->watching)
		Xwau_SetLookupHook(NULL, NULL);
	reuse->watching = false;
}

static void FreeLookups(TieRemasterReuse* reuse) {
	for (size_t i = 0; i < reuse->lookup_count; ++i)
		free(reuse->lookups[i].rel);
	free(reuse->lookups);
	reuse->lookups = NULL;
	reuse->lookup_count = 0;
}

void TieRemasterReuse_Close(TieRemasterReuse* reuse) {
	if (!reuse)
		return;
	StopWatching(reuse);
	FreeLookups(reuse);
	Aeron_MutexDestroy(reuse->lock);
	free(reuse->old);
	free(reuse->text.text);
	free(reuse);
}

void TieRemasterReuse_Save(TieRemasterReuse* reuse, const char* target) {
	char path[TIE_REMASTER_PATH_MAX];
	if (!reuse || !PathFormat(path, sizeof path, "%s/%s", target, TIE_REMASTER_REUSE_FILE))
		return;
	TextAppend(&reuse->text, "%s", RECORD_END);
	if (reuse->text.failed || !WriteWholeFile(path, reuse->text.text, reuse->text.length)) {
		remove(path);
		Aeron_LogWarn("tie.remastered", "Could not write %s; the next import makes everything again.", path);
	}
}

/* Writes the line of a part whose files have the state `state`. The lines of its lookups follow it, so the caller holds
 * the lock for all of them. */
static void AddPart(TieRemasterReuse* reuse, const char* part, uint64_t identity, uint64_t state, const int* counts,
					size_t count) {
	TextAppend(&reuse->text, "part %s %016llx %016llx", part, (unsigned long long)identity, (unsigned long long)state);
	for (size_t i = 0; i < count; ++i)
		TextAppend(&reuse->text, " %d", counts[i]);
	TextAppend(&reuse->text, "\n");
}

/* ---- Keeping a part -------------------------------------------------------- */

/* Copies the line at `*at` without its end, and moves on to the next one. Returns false at the end of the text. */
static bool NextLine(const char** at, char* line, size_t cap) {
	if (!**at)
		return false;
	const size_t length = strcspn(*at, "\n");
	snprintf(line, cap, "%.*s", (int)length, *at);
	*at += length + ((*at)[length] == '\n');
	return true;
}

/* Reads a "file" or "dir" line. Returns false for any other. */
static bool ReadLookup(const char* line, bool* dir, uint64_t* state, const char** rel) {
	char kind[8];
	unsigned long long value;
	int used = 0;
	if (sscanf(line, "%7s %16llx %n", kind, &value, &used) != 2 || !used)
		return false;
	*dir = strcmp(kind, "dir") == 0;
	*state = value;
	*rel = line + used;
	return *dir || strcmp(kind, "file") == 0;
}

static bool KeepNothing(const char* part, const char* why, const char* what) {
	Aeron_LogInfo("tie.remastered", "%s: made again, %s%s", part, why, what);
	return false;
}

bool TieRemasterReuse_Keep(TieRemasterReuse* reuse, const char* part, uint64_t identity, const char* target,
						   const char* made, int* counts, size_t count) {
	char line[TIE_REMASTER_PATH_MAX + 32], name[64];
	unsigned long long old_identity = 0, old_state = 0;
	int used = 0;
	bool found = false;
	const char* at = reuse && reuse->old ? reuse->old : "";
	while (!found && NextLine(&at, line, sizeof line))
		found = sscanf(line, "part %63s %16llx %16llx%n", name, &old_identity, &old_state, &used) == 3 &&
				strcmp(name, part) == 0;
	if (!found)
		return KeepNothing(part, "the import in use has no record of it", "");
	if (old_identity != identity)
		return KeepNothing(part, "the importer or the models it uses changed", "");
	const char* number = line + used;
	for (size_t i = 0; i < count; ++i) {
		char* end;
		counts[i] = (int)strtol(number, &end, 10);
		if (end == number)
			return KeepNothing(part, "its record can't be read", "");
		number = end;
	}

	char from[TIE_REMASTER_PATH_MAX], to[TIE_REMASTER_PATH_MAX], copy[TIE_REMASTER_PATH_MAX];
	if (!PathFormat(from, sizeof from, "%s/%s", reuse->current, made) ||
		!PathFormat(to, sizeof to, "%s/%s", target, made) ||
		!PathFormat(copy, sizeof copy, "%s/.reuse.%s.tmp", target, part))
		return false;
	if (StateOf(from) != old_state)
		return KeepNothing(part, "these files changed since the last import: ", from);

	const char* lookups = at;
	bool dir;
	uint64_t state;
	const char* rel = "";
	bool same = true, cached = false;
	for (const char* next = at; same && NextLine(&next, line, sizeof line) && ReadLookup(line, &dir, &state, &rel);) {
		if (!cached)
			Xwau_SetFolderCache(true); /* most lookups are in the same few folders */
		cached = true;
		same = SourceState(reuse->source, dir, rel) == state;
		if (same)
			at = next;
	}
	if (cached)
		Xwau_SetFolderCache(false);
	if (!same)
		return KeepNothing(part, "this changed in the TFTC-C folder: ", rel);

	/* Through a copy, because `to` can be a file that is still good when the copy fails. Its name starts with a dot, which
	 * TieRemasterFolder_Status ignores. */
	RemoveTree(copy);
	bool ok = TieRemasterReuse_Copy(from, copy);
	if (ok) {
		if (IsDir(to))
			RemoveTree(to); /* the rename replaces a file */
		ok = SDL_RenamePath(copy, to);
	}
	if (!ok) {
		RemoveTree(copy);
		return KeepNothing(part, "it couldn't be copied from ", from);
	}
	const uint64_t new_state = StateOf(to);
	Aeron_MutexLock(reuse->lock);
	AddPart(reuse, part, identity, new_state, counts, count);
	TextAppendBytes(&reuse->text, lookups, (size_t)(at - lookups));
	Aeron_MutexUnlock(reuse->lock);
	Aeron_LogInfo("tie.remastered", "%s: nothing changed, kept from the import in use", part);
	return true;
}

/* ---- Recording a part ------------------------------------------------------- */

/* Notes what the part looks up, with its state from before the part reads it. */
static void NoteLookup(void* user, const char* game, const char* rel, bool dir, bool found) {
	static _Thread_local bool noting; /* SourceState looks it up again, which ends up here */
	TieRemasterReuse* reuse = user;
	/* The other installations that the importer reads are the ones that it writes itself (UseShipSkins). */
	if (noting || strcmp(game, reuse->source) != 0)
		return;
	noting = true;
	uint64_t hash = TieRemasterReuse_Hash(TIE_REMASTER_HASH_START, &dir, sizeof dir);
	hash = TieRemasterReuse_Hash(hash, rel, strlen(rel));
	Aeron_MutexLock(reuse->lock);
	bool known = false;
	for (size_t i = 0; i < reuse->lookup_count && !known; ++i)
		known = reuse->lookups[i].hash == hash && reuse->lookups[i].dir == dir &&
				strcmp(reuse->lookups[i].rel, rel) == 0;
	if (!known) {
		const uint64_t state = SourceState(reuse->source, dir, rel);
		char* copy = found == (state != 0) && !strpbrk(rel, "\r\n") ? StrDup(rel) : NULL;
		Lookup* lookup = copy ? ARRAY_PUSH(reuse->lookups, reuse->lookup_count) : NULL;
		if (lookup) {
			*lookup = (Lookup) { hash, state, dir, copy };
		} else {
			free(copy);
			reuse->spoiled = true;
		}
	}
	Aeron_MutexUnlock(reuse->lock);
	noting = false;
}

void TieRemasterReuse_Watch(TieRemasterReuse* reuse) {
	if (!reuse)
		return;
	FreeLookups(reuse);
	reuse->spoiled = false;
	reuse->watching = true;
	Xwau_SetLookupHook(NoteLookup, reuse);
}

void TieRemasterReuse_Spoil(TieRemasterReuse* reuse) {
	if (!reuse)
		return;
	Aeron_MutexLock(reuse->lock);
	reuse->spoiled = true;
	Aeron_MutexUnlock(reuse->lock);
}

void TieRemasterReuse_Record(TieRemasterReuse* reuse, const char* part, uint64_t identity, const char* target,
							 const char* made, const int* counts, size_t count) {
	char path[TIE_REMASTER_PATH_MAX];
	if (!reuse)
		return;
	StopWatching(reuse);
	Xwau_SetFolderCache(true);
	for (size_t i = 0; i < reuse->lookup_count && !reuse->spoiled; ++i) {
		const Lookup* lookup = &reuse->lookups[i];
		if (SourceState(reuse->source, lookup->dir, lookup->rel) == lookup->state)
			continue;
		reuse->spoiled = true;
		Aeron_LogWarn("tie.remastered", "%s: %s changed in the TFTC-C folder during the import; import again to use it",
					  part, lookup->rel);
	}
	Xwau_SetFolderCache(false);
	if (!reuse->spoiled && PathFormat(path, sizeof path, "%s/%s", target, made)) {
		const uint64_t state = StateOf(path);
		Aeron_MutexLock(reuse->lock);
		AddPart(reuse, part, identity, state, counts, count);
		for (size_t i = 0; i < reuse->lookup_count; ++i)
			TextAppend(&reuse->text, "%s %016llx %s\n", reuse->lookups[i].dir ? "dir" : "file",
					   (unsigned long long)reuse->lookups[i].state, reuse->lookups[i].rel);
		Aeron_MutexUnlock(reuse->lock);
	}
	FreeLookups(reuse);
	reuse->spoiled = false;
}

void TieRemasterReuse_Add(TieRemasterReuse* reuse, const char* part, uint64_t identity, const char* target,
						  const char* made) {
	char path[TIE_REMASTER_PATH_MAX];
	if (!reuse || !PathFormat(path, sizeof path, "%s/%s", target, made))
		return;
	const uint64_t state = StateOf(path);
	Aeron_MutexLock(reuse->lock);
	AddPart(reuse, part, identity, state, NULL, 0);
	Aeron_MutexUnlock(reuse->lock);
}
