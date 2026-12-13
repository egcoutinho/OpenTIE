#ifndef TIE_RUNTIME_AUDIO_CONFIG_H
#define TIE_RUNTIME_AUDIO_CONFIG_H

#include <stdbool.h>

#include "tie_runtime/runtime/profile_types.h"

typedef enum TieMidiBackendKind {
	TIE_MIDI_BACKEND_NONE,
	TIE_MIDI_BACKEND_FLUIDSYNTH,
	TIE_MIDI_BACKEND_FM4_OPL3,
	TIE_MIDI_BACKEND_SC55,
} TieMidiBackendKind;

struct ImuseNukedSc55Romset;

typedef struct TieMidiBackendConfig {
	TieMidiBackendKind kind;
	const char* soundfont_path;
	const struct ImuseNukedSc55Romset* sc55_romset;
} TieMidiBackendConfig;

typedef struct TieAudioConfig {
	TieMidiBackendConfig midi_backend;
	bool sb16_filter_enabled;
	bool prefer_tie95_frontend_voices;
	TieMusicSource music_source;
	int music_ducking_volume_percent;
	int midi_level_db; /* synthesizer output level in dB, 0 = unchanged */
} TieAudioConfig;

bool TieMidiBackend_Available(TieMidiBackendKind kind);
void TieAudio_Configure(const TieAudioConfig* config);
const TieAudioConfig* TieAudio_Config(void);
bool TieAudio_SetMusicDuckingVolumePercent(int percent);
void TieAudio_SetMidiLevelDb(int level_db);
/* A live music source switch (TieMusicPolicy_SwitchSource). */
void TieAudio_SetMusicSource(TieMusicSource source);

#endif
