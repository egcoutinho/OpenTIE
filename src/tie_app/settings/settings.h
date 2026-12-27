/*
 * tie_settings — the remaster settings menu (AeronUi).
 *
 * A modal overlay above the game layers. Live settings are applied through
 * typed option owners; the flight engine is queued for the next flight, and
 * the remaining launch-only settings stay pending until restart.
 * Escape opens the menu in flight; outside flight it belongs to the frontend.
 * Gamepad Start opens this menu outside flight. Escape closes an open menu.
 * While open, the frame loop skips the host input pump and TieRuntime_Tick and pauses audio.
 */
#ifndef TIE_APP_SETTINGS_H
#define TIE_APP_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>

#include "aeron/aeron.h"

#include "tie_app/config/app_config.h"
#include "tie_app/ui.h"

/* Borrows the application UI and config for the process lifetime. */
bool TieSettings_Init(TieUi* ui, TieAppConfigState* config, bool has_tie95, bool has_tie98,
					  bool has_remastered, char* error, size_t error_capacity);
void TieSettings_Shutdown(void);

/* Nonzero when init succeeded and the menu can be opened. */
bool TieSettings_Available(void);
/* Nonzero while the menu is open (game input + tick must be gated). */
bool TieSettings_Open(void);
/* Nonzero while AeronUi is capturing a controller control for rebinding. */
bool TieSettings_CapturesController(void);
/* Includes the keyboard capture completion/cancellation frame. */
bool TieSettings_CapturesKeyboard(void);
void TieSettings_Show(void);
void TieSettings_Toggle(void);

/* Flushes option owners and commits open binding drafts. */
bool TieSettings_Flush(char* error, size_t error_capacity);
/* Switch the running music between iMUSE and TFTC-C and save the choice.
 * False, changing nothing, when the switch is not possible: no valid TFTC-C
 * folder, CD Music running, or `source` already playing. */
bool TieSettings_SwitchMusicSource(TieMusicSource source);
/* The music source hotkey: iMUSE <-> TFTC-C. Does nothing while CD Music
 * is chosen and waits for a restart. */
void TieSettings_ToggleMusicSource(void);
/* The sound effects hotkey: the original ones <-> TFTC-C's, and saves the
 * choice. Needs Remastered mode, and says so when it is off. */
void TieSettings_ToggleSoundEffects(void);
/* The 3D sound hotkey: off, speakers, headphones and off again, and saves the
 * choice. Needs TFTC-C's sound effects, and says so when they don't play. */
void TieSettings_CycleSound3d(void);
/* The rumble hotkey: off, then strength 2, 4, 6 and 8 of 8, and saves the
 * choice. */
void TieSettings_CycleRumble(void);
/* The Remastered hotkey: switches the whole mode (not the music) on or off
 * and saves the choice. Needs the TIE98 flight engine in this run, and says so
 * when it cannot switch. */
void TieSettings_ToggleRemastered(void);

/* Builds and submits the menu UI for this frame. Call after
 * TieRemaster_Frame so the menu layer composites above the game.
 * No-op while closed. */
void TieSettings_Frame(const AeronInputSnapshot* input, float dt_seconds);

#endif /* TIE_APP_SETTINGS_H */
