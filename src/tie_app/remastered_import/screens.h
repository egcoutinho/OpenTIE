#ifndef TIE_APP_REMASTERED_IMPORT_SCREENS_H
#define TIE_APP_REMASTERED_IMPORT_SCREENS_H

/*
 * Restores the screens of the game's dialogues, the briefing officer and the
 * agent of the Secret Order, from the art of the player's own installation
 * (RESOURCE/TALK.LFD, which is the same in TIE95 and TIE98):
 *
 *   screens/
 *     fonts/font8.png, .fnt              the game's own letters, enlarged
 *     TALK/sprites/<film>.ktx2           a whole screen at 1280x800
 *     TALK/atlas/<film>_<part>/frame_NN.ktx2   what moves on it
 *     TALK/films/<film>/manifest.yaml    what tie_remaster/scene2d reads
 *
 * The manifests are written last, so a screen without one isn't complete.
 */

#include <stdbool.h>
#include <stddef.h>

/* How the caller follows the work; it can be cancelled between two images. */
typedef struct ScreensProgress {
	void* context;
	void (*start)(void* context, int images);
	void (*step)(void* context); /* called from several threads */
	bool (*cancelled)(void* context);
} ScreensProgress;

/* Makes `dir` from the installation in `game` with the network in `weights`
 * and up to `jobs` threads. Returns the number of screens, or 0 with the
 * reason in `error`; `dir` is then left incomplete. */
int Screens_Import(const char* game, const char* weights, const char* dir, int jobs, const ScreensProgress* progress,
				   char* error, size_t cap);

#endif
