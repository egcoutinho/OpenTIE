#include "tie_app/settings/remastered_import_ui.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "aeron/log.h"
#include "aeron/sync.h"
#include "aeron/time.h"

#include "tie_app/remastered_import/import.h"
#include "tie_app/settings/launch_options.h"
#include "tie_remaster/flight/remastered_mode.h"

/* Where the time goes in an import, for the progress bar. The skies, the explosions, the sounds and the screens of the
 * dialogues aren't here, because they are made beside the cockpit light, which takes longer than all of them. */
#define IMPORT_MUSIC_SHARE 0.01f
/* Converting and cooking the ships, less than half a minute. */
#define IMPORT_SHIP_SHARE 0.03f
/* Converting and cooking the seven cockpits. */
#define IMPORT_COCKPIT_SHARE 0.01f
/* Restoring the cutscenes, about four minutes. */
#define IMPORT_CUTSCENE_SHARE 0.265f
/* Restoring the map screens, a few seconds. */
#define IMPORT_MAP_SCREEN_SHARE 0.005f
#define IMPORT_FINISH_SHARE 0.01f
/* The light of the cockpits' lamps is most of the import: about ten minutes. */
#define IMPORT_COCKPIT_LIGHT_SHARE \
	(1.0f - IMPORT_MUSIC_SHARE - IMPORT_SHIP_SHARE - IMPORT_COCKPIT_SHARE - IMPORT_CUTSCENE_SHARE - \
	 IMPORT_MAP_SCREEN_SHARE - IMPORT_FINISH_SHARE)

typedef enum ImportView {
	VIEW_IDLE,
	VIEW_RUNNING,
	VIEW_DONE,
} ImportView;

typedef enum ImportUse {
	USE_NONE,
	USE_NOW,        /* in the running game */
	USE_NEXT_START, /* waits in "<folder>.staging" */
	USE_RESTART,    /* the folder is in place, the running game can't read it */
} ImportUse;

static struct {
	ImportView view;
	int modal_open;   /* the window of a finished import */
	int confirm_stop; /* asking whether to stop */
	int stopping;     /* stop asked for, waiting for the thread */
	bool staged;      /* this import goes next to one that exists */
	ImportUse use;    /* what became of a finished import */
	AeronThread* thread;
	TieRemasterImportOptions options;
	TieRemasterImportProgress progress;
	TieRemasterImportProgress beside; /* the parts that are made beside the cockpit light */
	uint64_t started_us;
	uint64_t duration_us;
	TieRemasterImportResult result;
	char summary[512];
	char start_error[600];
	unsigned generation;
	/* What the button last checked, so the folders aren't read every frame. */
	bool check_valid;
	bool check_ok;
	TieRemasterImportOptions checked;
	char check_message[300];
} g_import;

/* ---- Small helpers ------------------------------------------------------ */

static void BuildOptions(TieRemasterImportOptions* out, const TieAppLaunchOptions* launch,
						 const char* destination) {
	memset(out, 0, sizeof *out);
	snprintf(out->source, sizeof out->source, "%s", launch->tftc_data);
	snprintf(out->destination, sizeof out->destination, "%s", destination ? destination : "");
	TieRemasterFolder_TrimSeparators(out->destination);
	snprintf(out->tie95, sizeof out->tie95, "%s", launch->tie95_data);
	snprintf(out->tie98, sizeof out->tie98, "%s", launch->tie98_data);
}

static bool SameOptions(const TieRemasterImportOptions* a, const TieRemasterImportOptions* b) {
	return strcmp(a->source, b->source) == 0 && strcmp(a->destination, b->destination) == 0 &&
		   strcmp(a->tie95, b->tie95) == 0 && strcmp(a->tie98, b->tie98) == 0;
}

/* Keeps two threads free for the game: the sky conversion would otherwise
 * use them all and the music and the frame rate would stutter. */
static int ImportJobs(void) {
	const int cpus = Aeron_CpuThreadCount();
	return cpus > 3 ? cpus - 2 : 1;
}

static void FormatDuration(double seconds, char* out, size_t capacity) {
	const unsigned total = seconds > 0.0 ? (unsigned)seconds : 0u;
	snprintf(out, capacity, "%u:%02u", total / 60u, total % 60u);
}

static void FormatRemaining(double seconds, char* out, size_t capacity) {
	if (seconds < 90.0) {
		int rounded = (int)(seconds / 5.0 + 0.5) * 5;
		if (rounded < 5)
			rounded = 5;
		snprintf(out, capacity, "about %d s", rounded);
	} else {
		snprintf(out, capacity, "about %d min", (int)(seconds / 60.0 + 0.5));
	}
}

/* How much of the whole import is done, 0 to 1. */
static float Progress(void) {
	static const float start[TIE_REMASTER_PHASE_COUNT] = {
		[TIE_REMASTER_PHASE_SHIPS] = IMPORT_MUSIC_SHARE,
		[TIE_REMASTER_PHASE_COCKPITS] = IMPORT_MUSIC_SHARE + IMPORT_SHIP_SHARE,
		[TIE_REMASTER_PHASE_COCKPIT_LIGHT] = IMPORT_MUSIC_SHARE + IMPORT_SHIP_SHARE + IMPORT_COCKPIT_SHARE,
		[TIE_REMASTER_PHASE_CUTSCENES] = 1.0f - IMPORT_FINISH_SHARE - IMPORT_MAP_SCREEN_SHARE - IMPORT_CUTSCENE_SHARE,
		[TIE_REMASTER_PHASE_MAP_SCREENS] = 1.0f - IMPORT_FINISH_SHARE - IMPORT_MAP_SCREEN_SHARE,
		[TIE_REMASTER_PHASE_FINISH] = 1.0f - IMPORT_FINISH_SHARE,
	};
	static const float span[TIE_REMASTER_PHASE_COUNT] = {
		[TIE_REMASTER_PHASE_MUSIC] = IMPORT_MUSIC_SHARE,
		[TIE_REMASTER_PHASE_SHIPS] = IMPORT_SHIP_SHARE,
		[TIE_REMASTER_PHASE_COCKPITS] = IMPORT_COCKPIT_SHARE,
		[TIE_REMASTER_PHASE_COCKPIT_LIGHT] = IMPORT_COCKPIT_LIGHT_SHARE,
		[TIE_REMASTER_PHASE_CUTSCENES] = IMPORT_CUTSCENE_SHARE,
		[TIE_REMASTER_PHASE_MAP_SCREENS] = IMPORT_MAP_SCREEN_SHARE,
		[TIE_REMASTER_PHASE_FINISH] = IMPORT_FINISH_SHARE,
	};
	const int phase = Aeron_AtomicLoad(&g_import.progress.phase);
	const int done = Aeron_AtomicLoad(&g_import.progress.done);
	const int total = Aeron_AtomicLoad(&g_import.progress.total);
	if (phase < 0 || phase >= TIE_REMASTER_PHASE_COUNT)
		return 0.0f;
	float inside = total > 0 ? (float)done / (float)total : 0.0f;
	if (inside > 1.0f)
		inside = 1.0f;
	return start[phase] + span[phase] * inside;
}

/* ---- The thread ------------------------------------------------------------- */

static int ImportThread(void* user) {
	(void)user;
	TieRemasterImport_Run(&g_import.options, &g_import.progress);
	return 0;
}

/* A finished import goes into use at once: a staged one replaces the folder
 * now, and the mode reads it again. What can't be done stays for later. */
static ImportUse UseImport(void) {
	const char* folder = g_import.options.destination;
	if (g_import.staged && !TieRemasterFolder_ApplyStaged(folder)) {
		Aeron_LogWarn("tie.remastered", "The new import could not replace %s now; it is applied at the next start",
					  folder);
		return USE_NEXT_START;
	}
	if (!TieRemasteredMode_Reload(folder)) {
		Aeron_LogInfo("tie.remastered", "The new import in %s is used at the next start", folder);
		return USE_RESTART;
	}
	return USE_NOW;
}

/* Takes the result of an import that has ended. */
static void Poll(void) {
	if (g_import.view != VIEW_RUNNING || !Aeron_AtomicLoad(&g_import.progress.finished))
		return;
	Aeron_ThreadJoin(g_import.thread);
	g_import.thread = NULL;
	g_import.result = (TieRemasterImportResult)Aeron_AtomicLoad(&g_import.progress.result);
	g_import.use = g_import.result == TIE_REMASTER_IMPORT_OK ? UseImport() : USE_NONE;
	snprintf(g_import.summary, sizeof g_import.summary, "%s", g_import.progress.message);
	g_import.duration_us = Aeron_NowUs() - g_import.started_us;
	g_import.view = VIEW_DONE;
	g_import.modal_open = 1;
	g_import.confirm_stop = 0;
	g_import.stopping = 0;
	g_import.check_valid = false;
	++g_import.generation;
	Aeron_LogInfo("tie.remastered", "Import %s: %s",
				  g_import.result == TIE_REMASTER_IMPORT_OK		  ? "finished"
				  : g_import.result == TIE_REMASTER_IMPORT_CANCELLED ? "cancelled"
																	  : "failed",
				  g_import.summary);
}

static void Start(TieAppLaunchOptions* launch, const char* destination, TieRemasteredImportPersistFn persist) {
	char error[512] = "";
	g_import.start_error[0] = '\0';
	g_import.use = USE_NONE;
	/* The folder is saved now, so a crash can't lose where the import went. A
	 * separator at the end is dropped: "<folder>.staging" must sit beside it. */
	snprintf(launch->remastered_folder, sizeof launch->remastered_folder, "%s", destination);
	TieRemasterFolder_TrimSeparators(launch->remastered_folder);
	if (!TieLaunchOptions_Set(launch) || !persist(error, sizeof error)) {
		snprintf(g_import.start_error, sizeof g_import.start_error, "Could not save the settings: %s",
				 error[0] ? error : "invalid settings.");
		return;
	}
	BuildOptions(&g_import.options, launch, destination);
	g_import.options.jobs = ImportJobs();
	const TieRemasterStatus status = TieRemasterFolder_Status(g_import.options.destination, NULL, 0);
	g_import.staged = status == TIE_REMASTER_STATUS_READY || status == TIE_REMASTER_STATUS_OLD_FORMAT;
	TieRemasterImport_ProgressInit(&g_import.progress, &g_import.beside);
	g_import.thread = Aeron_ThreadCreate("remastered-import", ImportThread, NULL);
	if (!g_import.thread) {
		snprintf(g_import.start_error, sizeof g_import.start_error, "Could not start the import.");
		return;
	}
	g_import.view = VIEW_RUNNING;
	g_import.confirm_stop = 0;
	g_import.stopping = 0;
	g_import.started_us = Aeron_NowUs();
	Aeron_LogInfo("tie.remastered", "Importing from %s into %s", g_import.options.source,
				  g_import.options.destination);
}

/* ---- The button --------------------------------------------------------- */

void TieRemasteredImportUi_Draw(AeronUiContext* ui, TieAppLaunchOptions* launch, const char* destination,
								TieRemasterStatus status, TieRemasteredImportPersistFn persist) {
	Poll();
	TieRemasterImportOptions wanted;
	BuildOptions(&wanted, launch, destination);
	/* Not while an import runs: both look up files in the TFTC-C folder, and the import notes what it looks up. */
	if (g_import.view != VIEW_RUNNING && (!g_import.check_valid || !SameOptions(&wanted, &g_import.checked))) {
		g_import.checked = wanted;
		g_import.check_ok = TieRemasterImport_Check(&wanted, g_import.check_message, sizeof g_import.check_message);
		g_import.check_valid = true;
		g_import.start_error[0] = '\0';
	}
	if (g_import.start_error[0])
		AeronUi_Error(ui, g_import.start_error);
	if (g_import.check_message[0] && status != TIE_REMASTER_STATUS_FOREIGN) {
		if (g_import.check_ok)
			AeronUi_Help(ui, g_import.check_message);
		else
			AeronUi_Error(ui, g_import.check_message);
	}
	const bool again = status == TIE_REMASTER_STATUS_READY || status == TIE_REMASTER_STATUS_OLD_FORMAT;
	if (AeronUi_ButtonEnabled(ui, again ? "Import Again" : "Import for Remastered",
							  g_import.check_ok && g_import.view == VIEW_IDLE))
		Start(launch, destination, persist);
}

/* ---- The window --------------------------------------------------------------- */

/* "Converting ships - 12 of 93" */
static void FormatPhase(TieRemasterImportProgress* progress, char* out, size_t capacity) {
	const int done = Aeron_AtomicLoad(&progress->done);
	const int total = Aeron_AtomicLoad(&progress->total);
	const char* name = TieRemasterImport_PhaseName((TieRemasterImportPhase)Aeron_AtomicLoad(&progress->phase));
	if (total > 0)
		snprintf(out, capacity, "%s - %d of %d", name, done, total);
	else
		snprintf(out, capacity, "%s", name);
}

static void DrawRunning(AeronUiContext* ui) {
	const int phase = Aeron_AtomicLoad(&g_import.progress.phase);
	const bool beside = Aeron_AtomicLoad(&g_import.beside.phase) != TIE_REMASTER_PHASE_CHECK;
	/* The light is done first when it was kept from the import in use. */
	const bool only_beside = beside && phase == TIE_REMASTER_PHASE_COCKPIT_LIGHT &&
							 Aeron_AtomicLoad(&g_import.progress.done) >= Aeron_AtomicLoad(&g_import.progress.total);
	char line[200], elapsed[32], remaining[32];
	FormatPhase(only_beside ? &g_import.beside : &g_import.progress, line, sizeof line);
	AeronUi_Label(ui, line);
	/* The line stays when nothing is beside, so that the window doesn't jump. */
	line[0] = '\0';
	if (beside && !only_beside)
		FormatPhase(&g_import.beside, line, sizeof line);
	AeronUi_Help(ui, line[0] ? line : " ");

	const float progress = Progress();
	AeronUi_PercentageMeter(ui, "Import progress", progress);
	const double seconds = (double)(Aeron_NowUs() - g_import.started_us) / 1000000.0;
	FormatDuration(seconds, elapsed, sizeof elapsed);
	if (progress >= 0.10f && !only_beside)
		FormatRemaining(seconds * (1.0 - progress) / progress, remaining, sizeof remaining);
	else
		snprintf(remaining, sizeof remaining, "estimating...");
	snprintf(line, sizeof line, "Elapsed: %s     Time left: %s", elapsed, remaining);
	AeronUi_Help(ui, line);
	AeronUi_Spacer(ui, 8.0f);

	if (g_import.stopping) {
		AeronUi_Help(ui, phase == TIE_REMASTER_PHASE_COCKPIT_LIGHT && !only_beside
							 ? "Stopping... The two cockpits being lit have to finish first; it can take four minutes."
							 : "Stopping...");
	} else if (g_import.confirm_stop) {
		AeronUi_Error(ui, g_import.staged ? "Stop the import? The new import is discarded and the current one is kept."
										  : "Stop the import? The folder keeps the files written so far.");
		AeronUi_BeginColumns(ui, 2, NULL);
		if (AeronUi_Button(ui, "Keep Importing"))
			g_import.confirm_stop = 0;
		AeronUi_NextColumn(ui);
		if (AeronUi_Button(ui, "Stop Import")) {
			Aeron_AtomicStore(&g_import.progress.cancel, 1);
			g_import.stopping = 1;
			g_import.confirm_stop = 0;
		}
		AeronUi_EndColumns(ui);
	} else if (AeronUi_Button(ui, "Cancel Import")) {
		g_import.confirm_stop = 1;
	}
}

static void DrawDone(AeronUiContext* ui) {
	char took[32], line[96];
	if (g_import.result == TIE_REMASTER_IMPORT_OK) {
		AeronUi_Header(ui, "Import finished");
		AeronUi_Help(ui, g_import.summary);
		static const char* const use_text[] = {
			"",
			"The new import is in use now.",
			"The new import replaces the old one the next time the game starts.",
			"Restart the game to use it.",
		};
		AeronUi_Help(ui, use_text[g_import.use]);
	} else {
		AeronUi_Header(ui, g_import.result == TIE_REMASTER_IMPORT_CANCELLED ? "Import stopped" : "Import failed");
		if (g_import.result == TIE_REMASTER_IMPORT_FAILED)
			AeronUi_Error(ui, g_import.summary);
		else
			AeronUi_Help(ui, g_import.summary);
		if (!g_import.staged)
			AeronUi_Help(ui, "The folder keeps the files written so far. Importing again finishes it.");
	}
	FormatDuration((double)g_import.duration_us / 1000000.0, took, sizeof took);
	snprintf(line, sizeof line, "Time taken: %s", took);
	AeronUi_Help(ui, line);
	AeronUi_Spacer(ui, 8.0f);
	if (AeronUi_Button(ui, "OK##import-done"))
		g_import.modal_open = 0;
}

void TieRemasteredImportUi_DrawModal(AeronUiContext* ui) {
	Poll();
	if (g_import.view == VIEW_IDLE)
		return;
	const AeronUiWindowDesc window = { .width_ref = 900.0f, .centered = 1 };
	if (g_import.view == VIEW_DONE) {
		if (!AeronUi_BeginModal(ui, "IMPORT FOR REMASTERED - DONE", &g_import.modal_open, &window)) {
			if (!g_import.modal_open)
				g_import.view = VIEW_IDLE;
			return;
		}
		DrawDone(ui);
		AeronUi_EndModal(ui);
		return;
	}
	/* A running import can't be closed: Esc or the back button asks whether
	 * to stop, and asks again to go back. */
	int open = 1;
	if (!AeronUi_BeginModal(ui, "IMPORTING FOR REMASTERED", &open, &window)) {
		if (!open && !g_import.stopping)
			g_import.confirm_stop = !g_import.confirm_stop;
		return;
	}
	DrawRunning(ui);
	AeronUi_EndModal(ui);
}

bool TieRemasteredImportUi_Busy(void) {
	Poll();
	return g_import.view != VIEW_IDLE;
}

unsigned TieRemasteredImportUi_Generation(void) { return g_import.generation; }

void TieRemasteredImportUi_Refresh(void) { g_import.check_valid = false; }

void TieRemasteredImportUi_Shutdown(void) {
	if (g_import.thread) {
		Aeron_AtomicStore(&g_import.progress.cancel, 1);
		Aeron_ThreadJoin(g_import.thread);
	}
	memset(&g_import, 0, sizeof g_import);
}
