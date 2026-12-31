#ifndef TIE_APP_REMASTERED_IMPORT_MAP_SCREENS_H
#define TIE_APP_REMASTERED_IMPORT_MAP_SCREENS_H

/*
 * Restores the screens around the briefing map: the map of a mission's
 * briefing, the ones before and after a mission of the combat simulator, and
 * the result of the training simulator (tie/map.c). The art is in
 * RESOURCE/MAP.LFD, which is the same in TIE95 and TIE98. It goes beside the
 * dialogue screens (screens.h), in the same form:
 *
 *   screens/
 *     MAP/sprites/<film>.ktx2                    a whole screen, with nothing on its map
 *     MAP/atlas/<film>_<piece>/frame_NN.ktx2     what is drawn over it
 *     MAP/films/<film>/manifest.yaml             what tie_remaster/scene2d reads
 *
 * What moves on the map itself isn't here: the game draws it with the icons of
 * map_icons.h.
 */

#include "tie_app/remastered_import/screens.h"

/* Makes the screens in `dir` from the installation in `game`, with the network in `weights` and up to `jobs` threads.
 * Returns the number of screens, or 0 with the reason in `error`; `dir`/MAP is then left incomplete. */
int MapScreens_Import(const char* game, const char* weights, const char* dir, int jobs, const ScreensProgress* progress,
					  char* error, size_t cap);

#endif
