#ifndef TIE_APP_REMASTERED_IMPORT_H
#define TIE_APP_REMASTERED_IMPORT_H

/*
 * The Remastered importer. It converts what OpenTIE's Remastered mode needs
 * from a TFTC-C installation into one folder of its own, "TFRemastered", so
 * the TFTC-C folder isn't needed again after the import:
 *
 *   TFRemastered/
 *     remastered.yaml   written last; its presence marks a complete import
 *     Music/            the TFTC-C soundtrack, copied as it is
 *     skyboxes/         one KTX2 cube for each sky, and missions.tsv
 *
 * An import into a folder that already holds a complete import goes to
 * "<folder>.staging", and TieRemasterImport_ApplyStaged swaps it in at the
 * next start, so the files in use are never replaced.
 */

#include <stdbool.h>
#include <stddef.h>

#define TIE_REMASTER_PATH_MAX 1100
#define TIE_REMASTER_FORMAT 1
#define TIE_REMASTER_MANIFEST "remastered.yaml"

typedef enum TieRemasterImportPhase {
	TIE_REMASTER_PHASE_CHECK,
	TIE_REMASTER_PHASE_MUSIC,
	TIE_REMASTER_PHASE_SKYBOXES,
	TIE_REMASTER_PHASE_FINISH,
	TIE_REMASTER_PHASE_COUNT,
} TieRemasterImportPhase;

typedef enum TieRemasterImportResult {
	TIE_REMASTER_IMPORT_OK,
	TIE_REMASTER_IMPORT_CANCELLED,
	TIE_REMASTER_IMPORT_FAILED,
} TieRemasterImportResult;

/* What a destination folder holds. */
typedef enum TieRemasterStatus {
	TIE_REMASTER_STATUS_NONE,       /* missing or empty */
	TIE_REMASTER_STATUS_READY,      /* a complete import in the current format */
	TIE_REMASTER_STATUS_OLD_FORMAT, /* a complete import in another format: import again */
	TIE_REMASTER_STATUS_INCOMPLETE, /* an import that didn't finish */
	TIE_REMASTER_STATUS_FOREIGN,    /* files that aren't an import: never written to */
} TieRemasterStatus;

/* Progress of a running import. Another thread reads the numbers with
 * Aeron_AtomicLoad and stops the import with Aeron_AtomicStore(&cancel, 1).
 * `message` is only valid once `finished` is set. */
typedef struct TieRemasterImportProgress {
	volatile int cancel;
	volatile int finished;
	volatile int result; /* TieRemasterImportResult */
	volatile int phase;  /* TieRemasterImportPhase */
	volatile int done;   /* steps done in this phase */
	volatile int total;  /* steps in this phase; 0 when not known yet */
	char message[512];   /* why it failed, or a summary when it worked */
} TieRemasterImportProgress;

typedef struct TieRemasterImportOptions {
	char source[TIE_REMASTER_PATH_MAX];      /* the TFTC-C folder */
	char destination[TIE_REMASTER_PATH_MAX]; /* the TFRemastered folder */
	int jobs;                                /* threads for the sky conversion; 0 = the baker's default */
} TieRemasterImportOptions;

/* The default destination: "TFRemastered" in the folder that holds the TIE98
 * installation, or else the TIE95 one. Returns false when neither is set. */
bool TieRemasterImport_DefaultDestination(const char* tie98, const char* tie95, char* out, size_t cap);

/* Whether `source` is a TFTC-C folder the import can read. */
bool TieRemasterImport_CheckSource(const char* source, char* message, size_t cap);

/* What `folder` holds, with a one-line description in `detail` ("Imported
 * 2026-12-15", ...). Either output can be NULL. */
TieRemasterStatus TieRemasterImport_Status(const char* folder, char* detail, size_t cap);

/* Whether an import into `options` can start. Returns false with the reason
 * in `message`; true can still come with a note (an existing import that the
 * new one will replace at the next start). */
bool TieRemasterImport_Check(const TieRemasterImportOptions* options, char* message, size_t cap);

void TieRemasterImport_ProgressInit(TieRemasterImportProgress* progress);
const char* TieRemasterImport_PhaseName(TieRemasterImportPhase phase);

/* Runs the import on the calling thread and sets `progress->finished` at the
 * end. Run it on a thread of its own to keep a window alive. */
TieRemasterImportResult TieRemasterImport_Run(const TieRemasterImportOptions* options,
											  TieRemasterImportProgress* progress);

/* At start: if "<folder>.staging" holds a complete import, replaces `folder`
 * with it. Returns true when it did. */
bool TieRemasterImport_ApplyStaged(const char* folder);

#endif /* TIE_APP_REMASTERED_IMPORT_H */
