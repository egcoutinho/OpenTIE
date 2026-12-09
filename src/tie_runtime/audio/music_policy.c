#include "tie_runtime/audio/music_policy.h"
#include "tie_runtime/audio/imuse_session.h"
#include "tie_runtime/audio/tftc_music.h"

#include "tie/fscript.h"
#include "tie/gamesnd.h"
#include "tie/mfscript.h"
#include "tie/option.h"
#include "tie/tie.h"

static uint64_t music_clock_us;

TieMusicSource TieMusicPolicy_Source(void) { return TieAudio_Config()->music_source; }

bool TieMusicPolicy_UsesImuse(void) { return TieMusicPolicy_Source() == TIE_MUSIC_IMUSE; }
bool TieMusicPolicy_UsesTie98(void) { return TieMusicPolicy_Source() == TIE_MUSIC_TIE98; }
bool TieMusicPolicy_UsesTftc(void) { return TieMusicPolicy_Source() == TIE_MUSIC_TFTC; }
bool TieMusicPolicy_LoadsFlightMidi(void) { return TieMusicPolicy_UsesImuse() || TieMusicPolicy_UsesTftc(); }
void TieMusicPolicy_ResetClock(void) { music_clock_us = 0; }

void TieMusicPolicy_AdvanceTime(int32_t delta_us) {
	if (delta_us > 0)
		music_clock_us += (uint32_t)delta_us;
}

uint32_t TieMusicPolicy_NowMs(void) { return (uint32_t)(music_clock_us / 1000u); }

void TieMusicPolicy_UpdateFlightMusic(void) {
	if (TieMusicPolicy_UsesTie98())
		tie_updatemusic_tie98();
	else
		tie_updatemusic();
}

void TieMusicPolicy_UpdateFrame(void) {
	/* The TFTC player is updated whatever the source, so a piece still
	 * fading out after a switch to iMUSE ends; idle, it does nothing. */
	if (TieMusicPolicy_UsesTftc())
		TieTftcMusic_SetMidiCue(fscript_TftcCuePlaying());
	TieTftcMusic_Update(musicenabled ? TieImuseSession_MusicGain() : 0.0f);
}

void TieMusicPolicy_SwitchSource(TieMusicSource source) {
	if (source == TieMusicPolicy_Source())
		return;
	TieTftcMusic_PlayRoom(NULL);
	TieAudio_SetMusicSource(source);
	if (tie_switchflightmusic(source == TIE_MUSIC_TFTC))
		return;
	if (frontendflag == 1)
		mfscript_RestartMusic();
}

void TieMusicPolicy_Shutdown(void) { TieTftcMusic_Shutdown(); }
