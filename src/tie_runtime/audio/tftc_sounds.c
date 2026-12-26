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
/* The flight sounds that aren't weapons, by the number of the original one. The
 * original has six fly-by sounds, 42..47. TFTC-C has one for each ship, and the
 * table keeps them all as 42. */
#define TFTC_FLY_BY 42
#define TFTC_FLY_BY_LAST 47
#define TFTC_HYPER_START 48
#define TFTC_HYPER_ZOOM 49
#define TFTC_HYPER_END 50
#define TFTC_ENGINE 109
/* The engine keeps a voice of its own, after the others, so no sound takes it. */
#define TFTC_ENGINE_VOICE TFTC_VOICES
/* The sample rate at which XWA plays the engine's file, whatever the file's
 * own: from idle to full throttle. */
#define TFTC_ENGINE_IDLE_HZ 11000.0f
#define TFTC_ENGINE_FULL_HZ 33000.0f
/* TFTC-C's engine files are quieter than the one of the original, which plays at
 * 30% unless the options say otherwise. So 30% is TFTC-C's full volume here,
 * and that is as loud as the original at 30%. */
#define TFTC_ENGINE_LEVEL (1.0f / 0.3f)
/* XWA's jump is longer: its trip alone lasts 5.5 s, as TFTC-C's zoom does, and
 * TIE's lasts 1 s. So the arrival fades out what is left of the start and the
 * zoom. */
#define TFTC_JUMP_FADE_US 300000.0f

/* A WAV file of the folder. */
typedef struct TieTftcSoundFile {
	char path[96];
	AeronClip clip; /* 0 when the file can't be read */
	int rate;		/* samples per second */
} TieTftcSoundFile;

/* A line of the table: a sound of a ship, or with species 0, the one for every
 * ship. Lines with the same species and sound are versions of it, and any one
 * of them plays each time. */
typedef struct TieTftcSound {
	uint8_t species;
	uint8_t sound_id;
	uint8_t volume; /* 0..127 */
	AeronClip clip;
	int rate;
} TieTftcSound;

typedef struct TieTftcSoundVoice {
	AeronClip clip;	  /* 0 when the slot is free */
	AeronVoice voice; /* 0 while it is held */
	size_t held_at;	  /* the frame to go on from after a pause */
	float gain;		  /* without the sound volume of the options */
	float pan;
	float pitch;
	float fade; /* 1, down to 0 while it fades out */
	bool fading;
	bool loop;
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
static TieTftcSoundVoice s_voices[TFTC_VOICES + 1]; /* the last one is the engine's */
static unsigned s_frame;
static uint32_t s_random = 1;
static float s_speech_level = 1.0f;
static uint64_t s_update_us; /* when the sounds were last updated */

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
static AeronClip TieTftcSounds_CreateClip(const uint8_t* wav, size_t size, int* out_rate) {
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
			*out_rate = rate;
			return Aeron_AudioClipCreate(data, frames, rate, channels, bits == 8 ? AERON_PCM_U8 : AERON_PCM_S16);
		}
		if (length > left)
			return 0;
		at += 8 + (size_t)length + (length & 1);
	}
	return 0;
}

/* A file of the table, which many lines can share. NULL when it can't be
 * played. The next call can move it. */
static const TieTftcSoundFile* TieTftcSounds_File(const char* path) {
	for (size_t i = 0; i < s_file_count; ++i)
		if (strcmp(s_files[i].path, path) == 0)
			return s_files[i].clip ? &s_files[i] : NULL;
	TieTftcSoundFile* files = realloc(s_files, (s_file_count + 1) * sizeof *files);
	if (!files)
		return NULL;
	s_files = files;
	TieTftcSoundFile* file = &s_files[s_file_count++];
	snprintf(file->path, sizeof file->path, "%s", path);
	size_t size = 0;
	uint8_t* wav = TieTftcSounds_ReadFile(path, &size);
	file->rate = 0;
	file->clip = wav ? TieTftcSounds_CreateClip(wav, size, &file->rate) : 0;
	free(wav);
	if (!file->clip) {
		Aeron_LogWarn("tie.audio", "TFTC sounds: %s can't be played", path);
		return NULL;
	}
	return file;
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

/* The flight sound of a line, or 0 when the game doesn't play it. */
static uint8_t TieTftcSounds_SoundId(const char* bank, unsigned number) {
	static const struct {
		const char* bank;
		uint8_t sound_id;
	} banks[] = {
		{ "fly_by", TFTC_FLY_BY },
		{ "hyper_start", TFTC_HYPER_START },
		{ "hyper_zoom", TFTC_HYPER_ZOOM },
		{ "hyper_end", TFTC_HYPER_END },
		{ "engine", TFTC_ENGINE },
	};
	if (strcmp(bank, "weapon") == 0)
		return (uint8_t)number;
	if (strcmp(bank, "generic") == 0)
		return TieTftcSounds_FromXwa(number);
	for (size_t i = 0; i < sizeof banks / sizeof banks[0]; ++i)
		if (strcmp(bank, banks[i].bank) == 0)
			return banks[i].sound_id;
	return 0;
}

static void TieTftcSounds_AddLine(const char* line) {
	char bank[16], name[80], path[96];
	unsigned species, number, volume, distance;
	if (sscanf(line, "%15s %u %u %u %u %79s", bank, &species, &number, &volume, &distance, name) != 6)
		return;
	const uint8_t sound_id = TieTftcSounds_SoundId(bank, number);
	if (!sound_id || species > UINT8_MAX || volume > 127)
		return;
	/* TFTC-C ends the charged shots of the TIE Advanced and the TIE Defender with
	 * a hiss of more than a second. They use the sound of the other TIEs. */
	const bool hiss = strcmp(name, "Sfx_Weapon/EmpireLaserChChChhh.wav") == 0;
	snprintf(path, sizeof path, "sounds/%s", hiss ? "Sfx_Weapon/EmpireLaserHigh1.wav" : name);
	const TieTftcSoundFile* file = TieTftcSounds_File(path);
	TieTftcSound* sounds = file ? realloc(s_sounds, (s_sound_count + 1) * sizeof *sounds) : NULL;
	if (!sounds)
		return;
	s_sounds = sounds;
	s_sounds[s_sound_count++] =
		(TieTftcSound) { (uint8_t)species, sound_id, (uint8_t)volume, file->clip, file->rate };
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

static void TieTftcSounds_UpdateSpeechLevel(float elapsed_us) {
	const float change = elapsed_us * (1.0f - TFTC_SPEECH_LEVEL);
	if (TieTftcSounds_Speech())
		s_speech_level = fmaxf(s_speech_level - change / TFTC_SPEECH_DOWN_US, TFTC_SPEECH_LEVEL);
	else
		s_speech_level = fminf(s_speech_level + change / TFTC_SPEECH_UP_US, 1.0f);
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
	const bool fly_by = sound_id >= TFTC_FLY_BY && sound_id <= TFTC_FLY_BY_LAST;
	if (fly_by)
		sound_id = TFTC_FLY_BY;
	const TieTftcSound* sound = TieTftcSounds_Find(sound_id, species);
	if (!sound)
		return false;
	if (TieTftcSounds_Paused())
		return true;
	if (sound_id == TFTC_HYPER_END)
		for (size_t i = 0; i < TFTC_VOICES; ++i)
			if (s_voices[i].sound_id == TFTC_HYPER_START || s_voices[i].sound_id == TFTC_HYPER_ZOOM)
				s_voices[i].fading = true;
	/* Lasers fired together ask for the same sound twice. The original plays
	 * it once, because the second one starts it again. And a ship that keeps
	 * coming in and out of the fly-by's range is heard once at a time. */
	for (size_t i = 0; i < TFTC_VOICES; ++i)
		if (s_voices[i].clip && s_voices[i].sound_id == sound_id && s_voices[i].source == source &&
			(s_voices[i].frame == s_frame || (fly_by && Aeron_AudioVoiceIsPlaying(s_voices[i].voice))))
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
	v->pitch = 1.0f;
	v->fade = 1.0f;
	v->priority = priority;
	v->sound_id = sound_id;
	v->source = source;
	v->frame = s_frame;
	v->started_us = now;
	v->voice = Aeron_AudioVoicePlay(v->clip, v->gain * TieTftcSounds_Volume(), v->pan, v->pitch, v->loop);
	if (!v->voice)
		memset(v, 0, sizeof *v);
	return true;
}

bool TieTftcSounds_HasFlyBy(uint8_t species) {
	if (!s_enabled)
		return false;
	TieTftcSounds_Load();
	for (size_t i = 0; i < s_sound_count; ++i)
		if (s_sounds[i].sound_id == TFTC_FLY_BY && s_sounds[i].species == species)
			return true;
	return false;
}

bool TieTftcSounds_PlayEngine(uint8_t species, int throttle, float level) {
	if (!s_enabled)
		return false;
	TieTftcSounds_Load();
	const TieTftcSound* sound = TieTftcSounds_Find(TFTC_ENGINE, species);
	if (!sound)
		return false;
	TieTftcSoundVoice* v = &s_voices[TFTC_ENGINE_VOICE];
	if (v->clip != sound->clip)
		TieTftcSoundVoice_Stop(v);
	/* In the middle, as iMUSE plays it: see TieTftcSounds_Play. */
	v->gain = level * TFTC_ENGINE_LEVEL * (float)sound->volume / 127.0f * 0.70710678f;
	v->pitch = (TFTC_ENGINE_IDLE_HZ + (TFTC_ENGINE_FULL_HZ - TFTC_ENGINE_IDLE_HZ) * (float)throttle / 100.0f) /
			   (float)sound->rate;
	if (v->voice)
		Aeron_AudioVoiceSetPitch(v->voice, v->pitch); /* TieTftcSounds_Update sets the gain */
	if (v->clip || TieTftcSounds_Paused())
		return true;
	v->clip = sound->clip;
	v->fade = 1.0f;
	v->loop = true;
	v->started_us = Aeron_NowUs();
	v->voice = Aeron_AudioVoicePlay(v->clip, v->gain * TieTftcSounds_Volume(), v->pan, v->pitch, v->loop);
	if (!v->voice)
		memset(v, 0, sizeof *v);
	return true;
}

void TieTftcSounds_StopEngine(void) { TieTftcSoundVoice_Stop(&s_voices[TFTC_ENGINE_VOICE]); }

void TieTftcSounds_StopAll(void) {
	for (size_t i = 0; i <= TFTC_ENGINE_VOICE; ++i)
		TieTftcSoundVoice_Stop(&s_voices[i]);
}

void TieTftcSounds_Update(void) {
	const uint64_t now = Aeron_NowUs();
	const float elapsed_us = (float)(now - s_update_us);
	s_update_us = now;
	TieTftcSounds_UpdateSpeechLevel(elapsed_us);
	const bool paused = TieTftcSounds_Paused();
	const float volume = TieTftcSounds_Volume();
	++s_frame;
	for (size_t i = 0; i <= TFTC_ENGINE_VOICE; ++i) {
		TieTftcSoundVoice* v = &s_voices[i];
		if (!v->clip)
			continue;
		if (v->fading && !paused)
			v->fade -= elapsed_us / TFTC_JUMP_FADE_US;
		if (v->fade <= 0.0f || (v->voice && !Aeron_AudioVoiceIsPlaying(v->voice))) {
			TieTftcSoundVoice_Stop(v);
		} else if (paused && v->voice) {
			v->held_at = Aeron_AudioVoiceStopAndGetPosition(v->voice);
			v->voice = 0;
			/* 0 is a sound that had just ended, or one that hadn't begun. */
			if (!v->held_at && now - v->started_us > TFTC_JUST_STARTED_US)
				TieTftcSoundVoice_Stop(v);
		} else if (!paused && !v->voice) {
			v->voice =
				Aeron_AudioVoicePlayFrom(v->clip, v->gain * v->fade * volume, v->pan, v->pitch, v->loop, v->held_at);
			if (!v->voice)
				memset(v, 0, sizeof *v);
		} else if (!paused) {
			Aeron_AudioVoiceSetGain(v->voice, v->gain * v->fade * volume);
		}
	}
}
