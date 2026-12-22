#ifndef TIE_APP_REMASTERED_IMPORT_COCKPIT_NAMES_H
#define TIE_APP_REMASTERED_IMPORT_COCKPIT_NAMES_H

/*
 * The names that the cockpit conversion needs to turn a Dynamic Cockpit
 * (.dc) file into screens: the sources a screen can show and the HUD areas it
 * can hide. They are the game's own tables, copied from OpenXWA
 * (src/xwa_runtime/models/names.c), because the runtime resolves the names
 * that the converter writes into the glb with the same tables.
 */

#include "xwau_names.h"

/* Fills `out` with the screen source and HUD area names. Every other list of
 * `out` stays empty. */
void TieRemasterCockpitNames_Fill(XwauNames* out);

#endif /* TIE_APP_REMASTERED_IMPORT_COCKPIT_NAMES_H */
