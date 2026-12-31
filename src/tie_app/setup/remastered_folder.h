#ifndef TIE_APP_SETUP_REMASTERED_FOLDER_H
#define TIE_APP_SETUP_REMASTERED_FOLDER_H

/*
 * The TFRemastered folder: what the Remastered importer writes and the game
 * reads.
 *
 *   TFRemastered/
 *     remastered.yaml   written last; its presence marks a complete import
 *     Music/            the TFTC-C soundtrack, copied as it is
 *     skyboxes/         one KTX2 cube for each sky, missions.tsv and suns.tsv
 *     explosions/       the flat flipbooks of the explosions and sparks, and explosions.tsv
 *     ships/bolts/      the laser bolts and warheads
 *     sounds/           the sound effects, and sounds.tsv
 *     map/              the icons of the maps, and icons.tsv
 *     screens/          the restored screens of the dialogues and the maps, and the restored cutscenes
 *     reuse.txt         what the slow parts were made from, for the next import
 *
 * Only the game's own needs are here (where the folder is, whether it is
 * usable, applying a staged re-import at start); the import itself is in
 * remastered_import/import.h. Written with SDL only, so it is always built.
 */

#include <stdbool.h>
#include <stddef.h>

#define TIE_REMASTER_PATH_MAX 1100
#define TIE_REMASTER_FORMAT 1
#define TIE_REMASTER_MANIFEST "remastered.yaml"
#define TIE_REMASTER_REUSE_FILE "reuse.txt"

/* The version of each part of the import, which the manifest records. Raise one when a change to the importer makes the
 * same TFTC-C files give different output: the settings then ask for a new import. */
#define TIE_REMASTER_SKY_VERSION 2
#define TIE_REMASTER_EXPLOSIONS_VERSION 7
#define TIE_REMASTER_COCKPIT_VERSION 11
#define TIE_REMASTER_SHIPS_VERSION 3
#define TIE_REMASTER_BOLTS_VERSION 1
#define TIE_REMASTER_SOUNDS_VERSION 1
#define TIE_REMASTER_MAP_VERSION 1
#define TIE_REMASTER_SCREENS_VERSION 2
#define TIE_REMASTER_CUTSCENES_VERSION 4
#define TIE_REMASTER_MAP_SCREENS_VERSION 1

/* What a folder holds. */
typedef enum TieRemasterStatus {
	TIE_REMASTER_STATUS_NONE,       /* missing or empty */
	TIE_REMASTER_STATUS_READY,      /* a complete import in the current format */
	TIE_REMASTER_STATUS_OLD_FORMAT, /* a complete import in another format: import again */
	TIE_REMASTER_STATUS_INCOMPLETE, /* an import that didn't finish */
	TIE_REMASTER_STATUS_FOREIGN,    /* files that aren't an import: never written to */
} TieRemasterStatus;

/* The default folder: "TFRemastered" in the folder that holds the TIE98
 * installation, or else the TIE95 one. Returns false when neither is set. */
bool TieRemasterFolder_Default(const char* tie98, const char* tie95, char* out, size_t cap);

/* What `folder` holds, with a one-line description in `detail` ("Imported
 * 2026-12-15.", ...). Either output can be NULL. */
TieRemasterStatus TieRemasterFolder_Status(const char* folder, char* detail, size_t cap);

/* Whether the import in `folder` was made by an older importer. It still works, without what was added since. */
bool TieRemasterFolder_Outdated(const char* folder);

/* How many restored dialogue screens the complete import in `folder` has; 0 when another version made them. */
int TieRemasterFolder_Screens(const char* folder);

/* The same for its restored cutscenes. */
int TieRemasterFolder_Cutscenes(const char* folder);

/* And for the restored screens around the briefing map. */
int TieRemasterFolder_MapScreens(const char* folder);

/* At start: if "<folder>.staging" holds a complete import, replaces `folder`
 * with it. Returns true when it did. */
bool TieRemasterFolder_ApplyStaged(const char* folder);

/* Whether "<folder>.staging" exists. After ApplyStaged failed, it means that
 * a complete import is waiting and could not be moved into place. */
bool TieRemasterFolder_HasStaged(const char* folder);

/* Removes the separators at the end of `path` ("D:\Games\TFRemastered\"),
 * but keeps a root ("/" or "C:/"). The staging folder is "<folder>.staging",
 * which is only beside the folder when the path doesn't end in a separator. */
void TieRemasterFolder_TrimSeparators(char* path);

#endif
