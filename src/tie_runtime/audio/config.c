#include "tie_runtime/audio/imuse_session.h"

static TieAudioConfig s_audio_config;

void TieAudio_Configure(const TieAudioConfig* config) {
	s_audio_config = config ? *config : (TieAudioConfig) { 0 };
}

const TieAudioConfig* TieAudio_Config(void) { return &s_audio_config; }

void TieAudio_SetMusicSource(TieMusicSource source) { s_audio_config.music_source = source; }

bool TieAudio_SetMusicDuckingVolumePercent(int percent) {
	if ((unsigned int)percent > 100u)
		return false;
	s_audio_config.music_ducking_volume_percent = percent;
	return true;
}

void TieAudio_SetMidiLevelDb(int level_db) { s_audio_config.midi_level_db = level_db; }
