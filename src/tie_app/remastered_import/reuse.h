#ifndef TIE_APP_REMASTERED_IMPORT_REUSE_H
#define TIE_APP_REMASTERED_IMPORT_REUSE_H

/*
 * Lets an import keep the slow parts of the import that it replaces (the
 * skies, the ships and each cockpit's light) when nothing that they are made
 * from has changed.
 *
 * TFRemastered/reuse.txt records each of these parts:
 *
 *   part <name> <identity> <state of its files> <its counts>
 *   file <state> <path in the TFTC-C folder>
 *   dir <state> <path in the TFTC-C folder>
 *   end
 *
 * The identity stands for what doesn't come from the TFTC-C folder, such as
 * the versions of the code. The file and dir lines are every file and folder
 * that the part looked up there, also the missing ones, whose state is 0. The
 * state of a file is a hash of its size and modification time, and the state
 * of a folder is one of everything in it. A part isn't recorded when one of
 * them changed while it was being made.
 *
 * A part is only kept when all of this is still the same. Every function
 * accepts a NULL `reuse`, which keeps and records nothing.
 *
 * Only one part at a time can be watched. A part that looks nothing up in the
 * TFTC-C folder can be kept or added on other threads meanwhile.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct TieRemasterReuse TieRemasterReuse;

/* `source` is the TFTC-C folder, and `current` the import that is replaced, or NULL. Both must stay valid until
 * TieRemasterReuse_Close. Returns NULL when out of memory. */
TieRemasterReuse* TieRemasterReuse_Open(const char* source, const char* current);
void TieRemasterReuse_Close(TieRemasterReuse* reuse);

/* If `part` would come out the same as in the import that is replaced, copies `made`, its file or folder inside a
 * TFRemastered folder, into `target`, and reads back its `count` counts. Returns false when it has to be made again;
 * the counts then mean nothing. */
bool TieRemasterReuse_Keep(TieRemasterReuse* reuse, const char* part, uint64_t identity, const char* target,
						   const char* made, int* counts, size_t count);

/* Notes what is looked up in the TFTC-C folder until TieRemasterReuse_Record. */
void TieRemasterReuse_Watch(TieRemasterReuse* reuse);

/* Something in this part failed, so the next import must try again: TieRemasterReuse_Record won't record it. */
void TieRemasterReuse_Spoil(TieRemasterReuse* reuse);

/* Records a part that was just made, with what was looked up since TieRemasterReuse_Watch. */
void TieRemasterReuse_Record(TieRemasterReuse* reuse, const char* part, uint64_t identity, const char* target,
							 const char* made, const int* counts, size_t count);

/* Records a part that was just made and that looks nothing up in the TFTC-C folder, so it wasn't watched. */
void TieRemasterReuse_Add(TieRemasterReuse* reuse, const char* part, uint64_t identity, const char* target,
						  const char* made);

/* Writes the record into `target`. */
void TieRemasterReuse_Save(TieRemasterReuse* reuse, const char* target);

/* Adds `size` bytes to a hash (64-bit FNV-1a), which starts at TIE_REMASTER_HASH_START. */
#define TIE_REMASTER_HASH_START 14695981039346656037u
uint64_t TieRemasterReuse_Hash(uint64_t hash, const void* bytes, size_t size);

/* Copies a file, or a folder with everything in it. */
bool TieRemasterReuse_Copy(const char* from, const char* to);

#endif /* TIE_APP_REMASTERED_IMPORT_REUSE_H */
