/*
 * tie_notice — a short text over the game that says what a hotkey did.
 *
 * It has a line of its own below the game's messages, so it never waits for
 * them or replaces one. It shows in every mode: flight, replay, map, pause and
 * menus.
 */
#ifndef TIE_APP_NOTICE_H
#define TIE_APP_NOTICE_H

#include <stdbool.h>

#include "aeron/scene/font_atlas.h"

/* `font` was loaded from the files `font_path`.fnt and .png, and stays valid
 * until TieNotice_Shutdown. On failure the notices don't show. */
bool TieNotice_Init(const AeronFontAtlas* font, const char* font_path);
void TieNotice_Shutdown(void);

/* Shows `text` for two seconds, in place of the notice before it. */
void TieNotice_Show(const char* text);

/* Hides the notice if it shows `text`. */
void TieNotice_Dismiss(const char* text);

/* Submits the notice for this frame, unless the settings window is open. Call
 * after the game's layers. */
void TieNotice_Frame(void);

#endif
