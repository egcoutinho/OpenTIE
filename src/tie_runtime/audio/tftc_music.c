#include "tie_runtime/audio/tftc_music.h"

#include "aeron/audio.h"
#include "aeron/log.h"
#include "aeron/time.h"
#include "tie_runtime/audio/imuse_session.h"
#include "tie_runtime/audio/tftc_imc.h"

#include <stdint.h>
#include <string.h>

/* tie_updatemusic's states and TFTC's piece for each, as TFTC's own iMUSE
 * hook (xwa_hook_imuse, PlayEnemyIFFMusic) plays them: the "Reb" versions,
 * enemy Rebels (TIE state 3) StEmpire, neutral IFFs (state 4) StPirate,
 * IFF Red (state 5) StRival. */
enum {
	TFTC_STATE_INTRO = 1,
	TFTC_STATE_REBELS = 3,
	TFTC_STATE_RED = 5,
	TFTC_STATE_FAILURE = 10,
	TFTC_STATE_COUNT = 12
};

static const char* const s_state_files[TFTC_STATE_COUNT] = {
	NULL,
	"Music/STINTROREB.IMC", /* 1 intro */
	"Music/STWAITREB.IMC",	/* 2 waiting */
	"Music/STEMPIRE.IMC",	/* 3 rebellion: enemy Rebels */
	"Music/STPIRATE.IMC",	/* 4 police: neutral IFFs */
	"Music/STRIVAL.IMC",	/* 5 intrigue: IFF Red */
	"Music/STCHALREB.IMC",	/* 6 challenge */
	"Music/STCONFREB.IMC",	/* 7 confident */
	"Music/STPANICREB.IMC", /* 8 panic */
	"Music/STCLIMREB.IMC",	/* 9 climax */
	"Music/STFAILREB.IMC",	/* 10 failure */
	"Music/STSUCCREB.IMC",	/* 11 success */
};

/* TFTC's ramp into the first enemy contact, as its iMUSE hook plays it
 * between the intro and the Empire, Rival or Pirate piece. */
static const char s_ramp_file[] = "Music/SQRAMPREB.IMC";

/* The first front end piece fades in over this. */
#define TFTC_FADE_US 2000000u
/* Front end music makes way for the next screen's this quickly. */
#define TFTC_ROOM_FADE_US 300000u
/* A flight piece crossfades to the next over this: XWA's iMUSE switches
 * streams with an 800 ms crossfade (ImSwitchStream's default). */
#define TFTC_SWITCH_US 800000u
/* The least time a flight state plays before another replaces it, except
 * failure and success. XWA has none and switches as soon as its music logic
 * asks; kept as a knob in case play shows it is needed. */
#define TFTC_HOLD_US 0u
/* Decoded audio kept queued ahead of the mixer. */
#define TFTC_BUFFER_SECONDS 2
#define TFTC_DECODE_FRAMES 4096

typedef struct TieTftcVoice {
	TieTftcImc* imc;
	AeronAudioStream stream;
	const char* file;
	float fade_from;
	float fade_to;
	uint64_t fade_start_us;
	uint32_t fade_us;
} TieTftcVoice;

static TieTftcVoice s_voice;  /* what plays now */
static TieTftcVoice s_fading; /* what it replaced, fading out */
static int s_state;			  /* the flight state s_voice plays; 0 in the front end */
static int s_pending;		  /* the flight state asked for */
static uint64_t s_state_us;	  /* when s_state started */
static bool s_ramp;			  /* s_voice plays the ramp; s_state follows it */
static bool s_room_requested;
static bool s_paused;
static float s_volume = 1.0f;

static void TieTftcVoice_Close(TieTftcVoice* v) {
	if (v->stream)
		Aeron_AudioStreamClose(v->stream);
	TieTftcImc_Close(v->imc);
	memset(v, 0, sizeof *v);
}

static float TieTftcVoice_Fade(const TieTftcVoice* v, uint64_t now) {
	const uint64_t elapsed = now - v->fade_start_us;
	if (elapsed >= v->fade_us)
		return v->fade_to;
	return v->fade_from + (v->fade_to - v->fade_from) * (float)elapsed / (float)v->fade_us;
}

/* Tops the stream up; false once the piece has ended and drained. */
static bool TieTftcVoice_Fill(TieTftcVoice* v) {
	static int16_t pcm[2 * TFTC_DECODE_FRAMES];
	bool ended = false;
	while (Aeron_AudioStreamWritableFrames(v->stream) >= TFTC_DECODE_FRAMES) {
		const size_t frames = TieTftcImc_Read(v->imc, pcm, TFTC_DECODE_FRAMES);
		if (!frames) {
			ended = true;
			break;
		}
		Aeron_AudioStreamWrite(v->stream, pcm, frames);
	}
	return !ended || Aeron_AudioStreamQueuedFrames(v->stream) > 0;
}

/* Starts `file` as the current piece, fading in over `fade_us`, and moves
 * the current one to fading out over the same time. */
static void TieTftcMusic_Start(const char* file, uint32_t fade_us) {
	const uint64_t now = Aeron_NowUs();
	TieTftcVoice_Close(&s_fading);
	if (s_voice.stream) {
		s_fading = s_voice;
		s_fading.fade_from = TieTftcVoice_Fade(&s_voice, now);
		s_fading.fade_to = 0.0f;
		s_fading.fade_start_us = now;
		s_fading.fade_us = fade_us;
	} else {
		TieTftcImc_Close(s_voice.imc);
	}
	memset(&s_voice, 0, sizeof s_voice);
	if (!file)
		return;
	/* Kept even when the file fails, so it is not retried every frame. */
	s_voice.file = file;
	s_voice.imc = TieTftcImc_Open(file);
	if (!s_voice.imc)
		return;
	const int rate = TieTftcImc_Rate(s_voice.imc);
	s_voice.stream = Aeron_AudioStreamOpen(rate, 2, AERON_PCM_S16, (size_t)rate * TFTC_BUFFER_SECONDS, 0.0f);
	if (!s_voice.stream) {
		Aeron_LogWarn("tie.music", "TFTC music: no audio stream for %s", file);
		TieTftcImc_Close(s_voice.imc);
		s_voice.imc = NULL;
		return;
	}
	s_voice.fade_from = 0.0f;
	s_voice.fade_to = 1.0f;
	s_voice.fade_start_us = now;
	s_voice.fade_us = fade_us;
	TieTftcVoice_Fill(&s_voice);
	if (!s_paused)
		Aeron_AudioStreamPlay(s_voice.stream);
	Aeron_LogInfo("tie.music", "TFTC music: %s", file);
}

/* Plays the ramp once, then s_state's piece. */
static void TieTftcMusic_StartRamp(void) {
	TieTftcMusic_Start(s_ramp_file, TFTC_SWITCH_US);
	if (s_voice.stream) {
		TieTftcImc_SetLooping(s_voice.imc, false);
		s_ramp = true;
	} else {
		TieTftcMusic_Start(s_state_files[s_state], TFTC_SWITCH_US);
	}
}

void TieTftcMusic_SetFlightState(int tie_state) {
	s_pending = tie_state > 0 && tie_state < TFTC_STATE_COUNT ? tie_state : 0;
}

void TieTftcMusic_StopFlight(void) {
	s_pending = 0;
	s_state = 0;
	s_ramp = false;
	TieTftcMusic_Start(NULL, TFTC_ROOM_FADE_US);
}

void TieTftcMusic_PlayRoom(const char* file) {
	s_room_requested = true;
	s_pending = 0;
	s_state = 0;
	s_ramp = false;
	if (file && s_voice.file && strcmp(file, s_voice.file) == 0)
		return;
	if (!file && !s_voice.file)
		return;
	TieTftcMusic_Start(file, file && !s_voice.stream ? TFTC_FADE_US : TFTC_ROOM_FADE_US);
}

void TieTftcMusic_BeginRoomChange(void) { s_room_requested = false; }

void TieTftcMusic_EndRoomChange(void) {
	if (!s_room_requested)
		TieTftcMusic_PlayRoom(NULL);
}

void TieTftcMusic_Pause(bool paused) {
	s_paused = paused;
	TieTftcVoice* voices[] = { &s_voice, &s_fading };
	for (size_t i = 0; i < sizeof voices / sizeof voices[0]; i++) {
		if (!voices[i]->stream)
			continue;
		if (paused)
			Aeron_AudioStreamPause(voices[i]->stream);
		else
			Aeron_AudioStreamPlay(voices[i]->stream);
	}
}

void TieTftcMusic_Update(int volume) {
	const uint64_t now = Aeron_NowUs();
	s_volume = (float)(volume < 0 ? 0 : volume > 16 ? 16 : volume) / 16.0f;

	/* A flight state change, once the current state has had its time. */
	if (s_pending && s_pending != s_state &&
		(!s_state || s_pending >= TFTC_STATE_FAILURE || now >= s_state_us + TFTC_HOLD_US)) {
		const int from = s_state;
		s_state = s_pending;
		s_state_us = now;
		if (s_ramp && s_state < TFTC_STATE_FAILURE) {
			/* The ramp plays out; its end starts the new state's piece. */
		} else if (from == TFTC_STATE_INTRO && s_state >= TFTC_STATE_REBELS && s_state <= TFTC_STATE_RED) {
			TieTftcMusic_StartRamp();
		} else {
			s_ramp = false;
			TieTftcMusic_Start(s_state_files[s_state], TFTC_SWITCH_US);
		}
	}

	/* The "Music Volume During Speech" setting, as iMUSE applies it to MIDI. */
	const float gain = s_volume * TieImuseSession_MusicDuckGain();
	if (s_fading.stream) {
		if (now - s_fading.fade_start_us >= s_fading.fade_us || !TieTftcVoice_Fill(&s_fading))
			TieTftcVoice_Close(&s_fading);
		else
			Aeron_AudioStreamSetGain(s_fading.stream, gain * TieTftcVoice_Fade(&s_fading, now));
	}
	if (s_voice.stream) {
		if (TieTftcVoice_Fill(&s_voice)) {
			Aeron_AudioStreamSetGain(s_voice.stream, gain * TieTftcVoice_Fade(&s_voice, now));
		} else if (s_ramp) {
			/* The ramp has ended: on to the state it led into. */
			s_ramp = false;
			TieTftcMusic_Start(s_state ? s_state_files[s_state] : NULL, TFTC_SWITCH_US);
		} else {
			/* Keeps its file, so a finished piece is not restarted. */
			const char* file = s_voice.file;
			TieTftcVoice_Close(&s_voice);
			s_voice.file = file;
		}
	}
}

void TieTftcMusic_Shutdown(void) {
	TieTftcVoice_Close(&s_voice);
	TieTftcVoice_Close(&s_fading);
	s_state = 0;
	s_pending = 0;
	s_ramp = false;
}
