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
 *     skyboxes/         one KTX2 cube for each sky, missions.tsv and suns.tsv
 *     explosions/       one flat flipbook for each big explosion (group_<n>.yaml and its two KTX2
 *                       files), and explosions.tsv
 *     cockpits/         one cooked GLB for each craft's 3D cockpit, with its Dynamic Cockpit screens
 *     ships/            one cooked GLB for each ship model that is drawn in the missions
 *     sounds/           the flight sound effects, and sounds.tsv, which says what each one is for
 *     map/              the icons of the briefing map and the in-flight map (map_icons.h)
 *     screens/          the screens of the dialogues, the maps and the cutscenes, restored from the original
 *                       game (screens.h, cutscenes.h, map_screens.h)
 *     reuse.txt         what the slow parts were made from (reuse.h)
 *
 * An import into a folder that already holds a complete import goes to
 * "<folder>.staging", and TieRemasterFolder_ApplyStaged swaps it in at the
 * next start, so the files in use are never replaced. It keeps the skies, the
 * ships and the cockpits' light of the import in use when they would come out
 * the same.
 */

#include <stdbool.h>
#include <stddef.h>

#include "tie_app/setup/remastered_folder.h"


typedef enum TieRemasterImportPhase {
	TIE_REMASTER_PHASE_CHECK,
	TIE_REMASTER_PHASE_MUSIC,
	TIE_REMASTER_PHASE_SKYBOXES,
	TIE_REMASTER_PHASE_EXPLOSIONS,
	TIE_REMASTER_PHASE_SHIPS,
	TIE_REMASTER_PHASE_COCKPITS,
	TIE_REMASTER_PHASE_COCKPIT_LIGHT,
	TIE_REMASTER_PHASE_SOUNDS,
	TIE_REMASTER_PHASE_MAP,
	TIE_REMASTER_PHASE_SCREENS,
	TIE_REMASTER_PHASE_CUTSCENES,
	TIE_REMASTER_PHASE_MAP_SCREENS,
	TIE_REMASTER_PHASE_FINISH,
	TIE_REMASTER_PHASE_COUNT,
} TieRemasterImportPhase;

typedef enum TieRemasterImportResult {
	TIE_REMASTER_IMPORT_OK,
	TIE_REMASTER_IMPORT_CANCELLED,
	TIE_REMASTER_IMPORT_FAILED,
} TieRemasterImportResult;

/* Progress of a running import. Another thread reads the numbers with
 * Aeron_AtomicLoad and stops the import with Aeron_AtomicStore(&cancel, 1).
 * `message` is only valid once `finished` is set.
 *
 * While the GPU computes the cockpit light, the parts that only need the CPU
 * are made beside it. `beside` has their phase and steps; its phase is
 * TIE_REMASTER_PHASE_CHECK while nothing runs beside. */
typedef struct TieRemasterImportProgress {
	volatile int cancel;
	volatile int finished;
	volatile int result; /* TieRemasterImportResult */
	volatile int phase;  /* TieRemasterImportPhase */
	volatile int done;   /* steps done in this phase */
	volatile int total;  /* steps in this phase; 0 when not known yet */
	char message[512];   /* why it failed, or a summary when it worked */
	struct TieRemasterImportProgress* beside;
} TieRemasterImportProgress;

/* Free space the destination's drive needs: the import is about 2 GB, and
 * the rest is room for the files made on the way. */
#define TIE_REMASTER_IMPORT_MIN_FREE_GB 4

typedef struct TieRemasterImportOptions {
	char source[TIE_REMASTER_PATH_MAX];      /* the TFTC-C folder */
	char destination[TIE_REMASTER_PATH_MAX]; /* the TFRemastered folder */
	/* The original installations, when known: the destination can't be, or contain, one. The screens of the dialogues
	 * and the maps, and the cutscenes, are restored from the first that has them. */
	char tie95[TIE_REMASTER_PATH_MAX];
	char tie98[TIE_REMASTER_PATH_MAX];
	int jobs; /* threads for the ships, the skies, the screens and the cutscenes; 0 = the default */
} TieRemasterImportOptions;

/* Whether `source` is a TFTC-C folder the import can read. */
bool TieRemasterImport_CheckSource(const char* source, char* message, size_t cap);

/* Whether an import into `options` can start. Returns false with the reason
 * in `message`; true can still come with a note (an existing import that the
 * new one will replace at the next start). */
bool TieRemasterImport_Check(const TieRemasterImportOptions* options, char* message, size_t cap);

/* Both must stay valid until the import has finished. */
void TieRemasterImport_ProgressInit(TieRemasterImportProgress* progress, TieRemasterImportProgress* beside);
const char* TieRemasterImport_PhaseName(TieRemasterImportPhase phase);

/* Runs the import on the calling thread and sets `progress->finished` at the
 * end. Run it on a thread of its own to keep a window alive. */
TieRemasterImportResult TieRemasterImport_Run(const TieRemasterImportOptions* options,
											  TieRemasterImportProgress* progress);

#endif /* TIE_APP_REMASTERED_IMPORT_H */
