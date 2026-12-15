/* Development command line for the Remastered importer: the same import that
 * the Game tab runs, without the window.
 *
 *   remastered_import --source <TFTC-C folder> [--destination <folder>] [--jobs N]
 */
#include "tie_app/remastered_import/import.h"

#include <SDL3/SDL_timer.h>
#include <aeron/sync.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int RunThread(void* user) {
	struct {
		const TieRemasterImportOptions* options;
		TieRemasterImportProgress* progress;
	}* job = user;
	TieRemasterImport_Run(job->options, job->progress);
	return 0;
}

int main(int argc, char** argv) {
	TieRemasterImportOptions options;
	memset(&options, 0, sizeof options);
	for (int i = 1; i + 1 < argc; i += 2) {
		if (!strcmp(argv[i], "--source"))
			snprintf(options.source, sizeof options.source, "%s", argv[i + 1]);
		else if (!strcmp(argv[i], "--destination"))
			snprintf(options.destination, sizeof options.destination, "%s", argv[i + 1]);
		else if (!strcmp(argv[i], "--jobs"))
			options.jobs = atoi(argv[i + 1]);
		else
			options.source[0] = '\0';
	}
	if (!options.source[0] || !options.destination[0]) {
		fprintf(stderr, "usage: remastered_import --source <TFTC-C folder> --destination <folder> [--jobs N]\n");
		return 2;
	}
	char message[512];
	if (!TieRemasterImport_Check(&options, message, sizeof message)) {
		fprintf(stderr, "%s\n", message);
		return 1;
	}
	if (message[0])
		fprintf(stderr, "%s\n", message);

	TieRemasterImportProgress progress;
	TieRemasterImport_ProgressInit(&progress);
	struct {
		const TieRemasterImportOptions* options;
		TieRemasterImportProgress* progress;
	} job = { &options, &progress };
	AeronThread* thread = Aeron_ThreadCreate("remastered import", RunThread, &job);
	if (!thread) {
		fprintf(stderr, "Could not start the import thread.\n");
		return 1;
	}
	int last_phase = -1, last_done = -1;
	while (!Aeron_AtomicLoad(&progress.finished)) {
		const int phase = Aeron_AtomicLoad(&progress.phase), done = Aeron_AtomicLoad(&progress.done);
		if (phase != last_phase || done != last_done) {
			fprintf(stderr, "%s - %d of %d\n", TieRemasterImport_PhaseName((TieRemasterImportPhase)phase), done,
					Aeron_AtomicLoad(&progress.total));
			last_phase = phase;
			last_done = done;
		}
		SDL_Delay(200);
	}
	Aeron_ThreadJoin(thread);
	fprintf(stderr, "%s\n", progress.message);
	return progress.result == TIE_REMASTER_IMPORT_OK ? 0 : 1;
}
