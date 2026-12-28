#ifndef TIE_APP_REMASTERED_IMPORT_CUTSCENES_H
#define TIE_APP_REMASTERED_IMPORT_CUTSCENES_H

/*
 * Restores the cutscenes of the original game (tie/play1.c) from the art of
 * the player's own installation. They go beside the dialogue screens
 * (screens.h), in the same form:
 *
 *   screens/
 *     <LFD>/cutscenes/<piece>_<n>.ktx2             a piece, with some colors
 *     <LFD>/cutscenes/<piece>_<n>/frame_NN.ktx2    the same for one that moves
 *     <LFD>/cutscenes/<video>/frame_NNNN.jpg       the frames of a video scene;
 *                                                  one that repeats the frame
 *                                                  before it has no file
 *     <LFD>/films/<film>/manifest.yaml             what tie_remaster/scene2d reads
 *
 * Some films change their colors while they play, for lightning or a change of
 * light, so a piece is restored once with each set of colors that it shows
 * with. A film's manifest is written last, so one without it isn't complete:
 * the game then plays the original scene.
 */

#include "tie_app/remastered_import/screens.h"

/* Makes the cutscenes in `dir` from the installation in `game`, with the
 * network in `weights` and up to `jobs` threads. Returns the number of films,
 * or 0 with the reason in `error`. `failed` gets how many films lack a
 * picture that could not be made; another import may make them. */
int Cutscenes_Import(const char* game, const char* weights, const char* dir, int jobs,
					 const ScreensProgress* progress, int* failed, char* error, size_t cap);

#endif
