#include "tie_runtime/audio/tftc_sounds.h"

#include "aeron/audio.h"
#include "aeron/byte_order.h"
#include "aeron/log.h"
#include "aeron/time.h"
#include "tie_runtime/audio/imuse_session.h"
#include "tie_runtime/storage/storage.h"

#include <imuse/commands.h>
#include <imuse/groups.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* As XWA: up to 32 sounds at once. */
#define TFTC_VOICES 32
/* XWA lowers the priority of a playing sound by 1 every 8 game ticks of
 * 1/236 s, unless it is the player's, so new sounds win over old ones. */
#define TFTC_PRIORITY_DECAY_US 33898u
#define TFTC_PLAYER_PRIORITY 126
/* A sound younger than this may not have reached the mixer yet. */
#define TFTC_JUST_STARTED_US 100000u
/* Many more of these sounds play at once than of the original ones. 4 dB less
 * leaves the voices as clear as with the original sounds. */
#define TFTC_LEVEL 0.63f
/* While somebody speaks, the sounds go down to this part of their level, as the
 * music does, and then come back. The times are those of the whole way. */
#define TFTC_SPEECH_LEVEL 0.63f
#define TFTC_SPEECH_DOWN_US 100000.0f
#define TFTC_SPEECH_UP_US 500000.0f

/* A WAV file of the folder. */
typedef struct TieTftcSoundFile {
	char path[96];
	AeronClip clip; /* 0 when the file can't be read */
} TieTftcSoundFile;

/* A line of the table: the sound of a ship's weapon, or with species 0, the
 * one for every ship. Lines with the same species and sound are versions of
 * it, and each shot plays any one of them. */
typedef struct TieTftcSound {
	uint8_t species;
	uint8_t sound_id;
	uint8_t volume; /* 0..127 */
	AeronClip clip;
} TieTftcSound;

typedef struct TieTftcSoundVoice {
	AeronClip clip;	  /* 0 when the slot is free */
	AeronVoice voice; /* 0 while it is held */
	size_t held_at;	  /* the frame to go on from after a pause */
	float gain;		  /* without the sound volume of the options */
	float pan;
	int priority;
	uint16_t sound_id;
	uint16_t source;
	unsigned frame; /* s_frame when it started */
	uint64_t started_us;
} TieTftcSoundVoice;

static bool s_enabled;
static bool s_loaded;
static TieTftcSoundFile* s_files;
static size_t s_file_count;
static TieTftcSound* s_sounds;
static size_t s_sound_count;
static TieTftcSoundVoice s_voices[TFTC_VOICES];
static unsigned s_frame;
static uint32_t s_random = 1;
static float s_speech_level = 1.0f;
static uint64_t s_speech_us; /* when s_speech_level was last updated */

/* ---- Files ---------------------------------------------------------------- */

/* The bytes of a file, followed by a 0. */
static uint8_t* TieTftcSounds_ReadFile(const char* path, size_t* size) {
	TieFile* file = TieStorage_Open(TIE_FILE_ROOT_REMASTERED, path, "rb");
	if (!file)
		return NULL;
	const int32_t length = TieStorage_FileLength(file);
	uint8_t* data = length > 0 ? malloc((size_t)length + 1) : NULL;
	if (data && TieStorage_Read(data, 1, (size_t)length, file) != (size_t)length) {
		free(data);
		data = NULL;
	}
	TieStorage_Close(file);
	if (!data)
		return NULL;
	data[length] = 0;
	*size = (size_t)length;
	return data;
}

/* The importer only leaves PCM files of 8 or 16 bits, with 1 or 2 channels. */
static AeronClip TieTftcSounds_CreateClip(const uint8_t* wav, size_t size) {
	int channels = 0, rate = 0, bits = 0;
	if (size < 12 || memcmp(wav, "RIFF", 4) != 0 || memcmp(wav + 8, "WAVE", 4) != 0)
		return 0;
	for (size_t at = 12; at + 8 <= size;) {
		const uint8_t* data = wav + at + 8;
		const size_t left = size - at - 8;
		const uint32_t length = Aeron_ReadU32Le(wav + at + 4);
		if (memcmp(wav + at, "fmt ", 4) == 0 && length >= 16 && length <= left) {
			if (Aeron_ReadU16Le(data) != 1)
				return 0;
			channels = Aeron_ReadU16Le(data + 2);
			rate = (int)Aeron_ReadU32Le(data + 4);
			bits = Aeron_ReadU16Le(data + 14);
		} else if (memcmp(wav + at, "data", 4) == 0) {
			if (channels < 1 || channels > 2 || rate <= 0 || (bits != 8 && bits != 16))
				return 0;
			const size_t frames = (length < left ? length : left) / (size_t)(channels * bits / 8);
			if (!frames)
				return 0;
			return Aeron_AudioClipCreate(data, frames, rate, channels, bits == 8 ? AERON_PCM_U8 : AERON_PCM_S16);
		}
		if (length > left)
			return 0;
		at += 8 + (size_t)length + (length & 1);
	}
	return 0;
}

/* The clip of a file of the table, which many lines can share. */
static AeronClip TieTftcSounds_Clip(const char* path) {
	for (size_t i = 0; i < s_file_count; ++i)
		if (strcmp(s_files[i].path, path) == 0)
			return s_files[i].clip;
	TieTftcSoundFile* files = realloc(s_files, (s_file_count + 1) * sizeof *files);
	if (!files)
		return 0;
	s_files = files;
	TieTftcSoundFile* file = &s_files[s_file_count++];
	snprintf(file->path, sizeof file->path, "%s", path);
	size_t size = 0;
	uint8_t* wav = TieTftcSounds_ReadFile(path, &size);
	file->clip = wav ? TieTftcSounds_CreateClip(wav, size) : 0;
	free(wav);
	if (!file->clip)
		Aeron_LogWarn("tie.audio", "TFTC sounds: %s can't be played", path);
	return file->clip;
}

/* ---- The table ------------------------------------------------------------ */

/* TFTC-C's list for every ship is in the order of XWA's sound numbers. Those
 * of the weapons are the same as TIE's up to 14. XWA then has the Falcon's two
 * lasers before the space bomb, the heavy rocket and the mag pulse. Returns 0
 * for a sound that isn't a weapon's. */
static uint8_t TieTftcSounds_FromXwa(unsigned number) {
	if (number >= 4 && number <= 14)
		return (uint8_t)number;
	if (number >= 17 && number <= 19)
		return (uint8_t)(number - 2);
	return 0;
}

static void TieTftcSounds_AddLine(const char* line) {
	char bank[16], name[80], path[96];
	unsigned species, number, volume, distance;
	if (sscanf(line, "%15s %u %u %u %u %79s", bank, &species, &number, &volume, &distance, name) != 6)
		return;
	/* The table also has sounds that the game doesn't play yet. */
	uint8_t sound_id = 0;
	if (strcmp(bank, "weapon") == 0)
		sound_id = (uint8_t)number;
	else if (strcmp(bank, "generic") == 0)
		sound_id = TieTftcSounds_FromXwa(number);
	if (!sound_id || species > UINT8_MAX || volume > 127)
		return;
	/* TFTC-C ends the charged shots of the TIE Advanced and the TIE Defender with
	 * a hiss of more than a second. They use the sound of the other TIEs. */
	const char* file = strcmp(name, "Sfx_Weapon/EmpireLaserChChChhh.wav") == 0 ? "Sfx_Weapon/EmpireLaserHigh1.wav" : name;
	snprintf(path, sizeof path, "sounds/%s", file);
	const AeronClip clip = TieTftcSounds_Clip(path);
	TieTftcSound* sounds = clip ? realloc(s_sounds, (s_sound_count + 1) * sizeof *sounds) : NULL;
	if (!sounds)
		return;
	s_sounds = sounds;
	s_sounds[s_sound_count++] = (TieTftcSound) { (uint8_t)species, sound_id, (uint8_t)volume, clip };
}

void TieTftcSounds_Load(void) {
	if (!s_enabled || s_loaded)
		return;
	s_loaded = true; /* also when it fails, so it isn't tried again at every shot */
	size_t size = 0;
	char* text = (char*)TieTftcSounds_ReadFile("sounds/sounds.tsv", &size);
	if (!text) {
		Aeron_LogWarn("tie.audio", "TFTC sounds: the Remastered folder has none; import it again to hear them");
		return;
	}
	for (char* line = text; line;) {
		char* end = strchr(line, '\n');
		if (end)
			*end++ = '\0';
		TieTftcSounds_AddLine(line);
		line = end;
	}
	free(text);
	Aeron_LogInfo("tie.audio", "TFTC sounds: %zu files for %zu sounds", s_file_count, s_sound_count);
}

void TieTftcSounds_SetEnabled(bool on) {
	TieTftcSounds_StopAll();
	for (size_t i = 0; i < s_file_count; ++i)
		Aeron_AudioClipDestroy(s_files[i].clip);
	free(s_files);
	free(s_sounds);
	s_files = NULL;
	s_sounds = NULL;
	s_file_count = s_sound_count = 0;
	s_loaded = false;
	s_enabled = on;
}

/* Not the game's own random numbers: replays depend on their order. */
static uint32_t TieTftcSounds_Random(void) {
	s_random = s_random * 1664525u + 1013904223u;
	return s_random >> 16;
}

/* The ship's own sound, or else the one for every ship. */
static const TieTftcSound* TieTftcSounds_Find(uint16_t sound_id, uint8_t species) {
	const uint8_t wanted[] = { species, 0 };
	for (size_t k = 0; k < 2; ++k) {
		const TieTftcSound* found = NULL;
		uint32_t versions = 0;
		/* Taking the nth version with a chance of 1/n makes all of them equally likely. */
		for (size_t i = 0; i < s_sound_count; ++i)
			if (s_sounds[i].sound_id == sound_id && s_sounds[i].species == wanted[k] &&
				TieTftcSounds_Random() % ++versions == 0)
				found = &s_sounds[i];
		if (found)
			return found;
	}
	return NULL;
}

/* ---- Voices --------------------------------------------------------------- */

/* The sound volume of the options, 0..1, times iMUSE's master volume, and
 * lower while somebody speaks. */
static float TieTftcSounds_Volume(void) {
	if (!im)
		return 0.0f;
	const float volume = (float)imuse_get_group_volume(im, IMUSE_GROUP_SFX) / (float)IMUSE_GROUP_MAX_VOL;
	return volume * TFTC_LEVEL * s_speech_level;
}

/* Whether a voice plays, found as iMUSE does to lower the music. */
static bool TieTftcSounds_Speech(void) {
	if (!im)
		return false;
	for (intptr_t id = imuse_next_sound(im, 0); id; id = imuse_next_sound(im, id))
		if (imuse_get_param(im, id, IMUSE_PARAM_SOUND_GROUP) == IMUSE_GROUP_VOICE)
			return true;
	return false;
}

static void TieTftcSounds_UpdateSpeechLevel(void) {
	const uint64_t now = Aeron_NowUs();
	const float elapsed = (float)(now - s_speech_us) * (1.0f - TFTC_SPEECH_LEVEL);
	s_speech_us = now;
	if (TieTftcSounds_Speech())
		s_speech_level = fmaxf(s_speech_level - elapsed / TFTC_SPEECH_DOWN_US, TFTC_SPEECH_LEVEL);
	else
		s_speech_level = fminf(s_speech_level + elapsed / TFTC_SPEECH_UP_US, 1.0f);
}

/* Pausing the game, or a replay, sets iMUSE's master volume to 0. */
static bool TieTftcSounds_Paused(void) { return !im || imuse_get_group_volume(im, IMUSE_GROUP_MASTER) == 0; }

static void TieTftcSoundVoice_Stop(TieTftcSoundVoice* v) {
	if (v->voice)
		Aeron_AudioVoiceStop(v->voice);
	memset(v, 0, sizeof *v);
}

static int TieTftcSoundVoice_Priority(const TieTftcSoundVoice* v, uint64_t now) {
	if (v->priority >= TFTC_PLAYER_PRIORITY)
		return v->priority;
	const uint64_t decay = (now - v->started_us) / TFTC_PRIORITY_DECAY_US;
	return decay < (uint64_t)v->priority ? v->priority - (int)decay : 0;
}

/* A free slot, or else the one with the lowest priority, if that is lower
 * than `priority`. */
static TieTftcSoundVoice* TieTftcSounds_Slot(int priority, uint64_t now) {
	TieTftcSoundVoice* lowest = NULL;
	for (size_t i = 0; i < TFTC_VOICES; ++i) {
		TieTftcSoundVoice* v = &s_voices[i];
		if (!v->clip || (v->voice && !Aeron_AudioVoiceIsPlaying(v->voice))) {
			TieTftcSoundVoice_Stop(v);
			return v;
		}
		const int its = TieTftcSoundVoice_Priority(v, now);
		if (its < priority) {
			priority = its;
			lowest = v;
		}
	}
	if (lowest)
		TieTftcSoundVoice_Stop(lowest);
	return lowest;
}

bool TieTftcSounds_Play(uint16_t sound_id, uint8_t species, uint16_t source, float level, int pan, int priority) {
	if (!s_enabled)
		return false;
	TieTftcSounds_Load();
	const TieTftcSound* sound = TieTftcSounds_Find(sound_id, species);
	if (!sound)
		return false;
	if (TieTftcSounds_Paused())
		return true;
	/* Lasers fired together ask for the same sound twice. The original plays
	 * it once, because the second one starts it again. */
	for (size_t i = 0; i < TFTC_VOICES; ++i)
		if (s_voices[i].clip && s_voices[i].sound_id == sound_id && s_voices[i].source == source &&
			s_voices[i].frame == s_frame)
			return true;
	const uint64_t now = Aeron_NowUs();
	TieTftcSoundVoice* v = TieTftcSounds_Slot(priority, now);
	if (!v)
		return true;
	/* iMUSE pans with the same power on every side: a sound in the middle
	 * plays at 0.7 on both. Aeron takes the level of the louder side and a
	 * balance, which is how much of it the other side loses. */
	const float angle = (float)pan / 127.0f * 1.57079633f;
	const float left = cosf(angle), right = sinf(angle);
	float volume = level * (float)sound->volume / 127.0f;
	if (volume > 1.0f)
		volume = 1.0f;
	v->clip = sound->clip;
	v->gain = volume * (left > right ? left : right);
	v->pan = left > right ? right / left - 1.0f : 1.0f - left / right;
	v->priority = priority;
	v->sound_id = sound_id;
	v->source = source;
	v->frame = s_frame;
	v->started_us = now;
	v->voice = Aeron_AudioVoicePlay(v->clip, v->gain * TieTftcSounds_Volume(), v->pan, 1.0f, 0);
	if (!v->voice)
		memset(v, 0, sizeof *v);
	return true;
}

void TieTftcSounds_StopAll(void) {
	for (size_t i = 0; i < TFTC_VOICES; ++i)
		TieTftcSoundVoice_Stop(&s_voices[i]);
}

void TieTftcSounds_Update(void) {
	TieTftcSounds_UpdateSpeechLevel();
	const bool paused = TieTftcSounds_Paused();
	const float volume = TieTftcSounds_Volume();
	++s_frame;
	for (size_t i = 0; i < TFTC_VOICES; ++i) {
		TieTftcSoundVoice* v = &s_voices[i];
		if (!v->clip)
			continue;
		if (v->voice && !Aeron_AudioVoiceIsPlaying(v->voice)) {
			TieTftcSoundVoice_Stop(v);
		} else if (paused && v->voice) {
			v->held_at = Aeron_AudioVoiceStopAndGetPosition(v->voice);
			v->voice = 0;
			/* 0 is a sound that had just ended, or one that hadn't begun. */
			if (!v->held_at && Aeron_NowUs() - v->started_us > TFTC_JUST_STARTED_US)
				TieTftcSoundVoice_Stop(v);
		} else if (!paused && !v->voice) {
			v->voice = Aeron_AudioVoicePlayFrom(v->clip, v->gain * volume, v->pan, 1.0f, 0, v->held_at);
			if (!v->voice)
				memset(v, 0, sizeof *v);
		} else if (!paused) {
			Aeron_AudioVoiceSetGain(v->voice, v->gain * volume);
		}
	}
}
