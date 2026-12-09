#ifndef TIE_MUSIC_POLICY_H
#define TIE_MUSIC_POLICY_H

#include "tie_runtime/audio/config.h"
#include "tie_runtime/diagnostics/diagnostics.h"
#include "tie_runtime/display/classic_display.h"
#include "tie_runtime/display/classic_framebuffer.h"
#include "tie_runtime/flight_assets/model_types.h"
#include "tie_runtime/input/input.h"
#include "tie_runtime/runtime/exports.h"
#include "tie_runtime/runtime/profile.h"
#include "tie_runtime/storage/storage.h"

#include <stdbool.h>
#include <stdint.h>

TieMusicSource TieMusicPolicy_Source(void);
bool TieMusicPolicy_UsesImuse(void);
bool TieMusicPolicy_UsesTie98(void);
/* TFTC-C's digital soundtrack, driven by TIE's own music logic. */
bool TieMusicPolicy_UsesTftc(void);
/* TIE's flight MIDI music (adlib.lfd) is loaded: for iMUSE, and for TFTC,
 * which plays its objective cues. */
bool TieMusicPolicy_LoadsFlightMidi(void);
void TieMusicPolicy_ResetClock(void);
void TieMusicPolicy_AdvanceTime(int32_t delta_us);
uint32_t TieMusicPolicy_NowMs(void);
/* Per-frame flight music update for the selected soundtrack: adaptive iMUSE
 * (TIE_updatemusic), TIE98 digital CD music, or TFTC-C's soundtrack. */
void TieMusicPolicy_UpdateFlightMusic(void);
/* Per-frame upkeep of a soundtrack that streams outside iMUSE (TFTC). */
void TieMusicPolicy_UpdateFrame(void);
/* Switch the running music between iMUSE and TFTC: what plays stops, and
 * the new source starts the music for the same moment (front end state,
 * sequence and cue, or flight state) from the start of its piece. In
 * flight, the message bar says which source now plays. */
void TieMusicPolicy_SwitchSource(TieMusicSource source);
void TieMusicPolicy_Shutdown(void);

#endif
