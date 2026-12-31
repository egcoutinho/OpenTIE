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
/* The explosions. The original has four small ones, 19..22, and two for a part
 * that breaks off, 23 and 24. The table keeps the small ones as 19, and TFTC-C's
 * only break as 23. */
#define TFTC_BIG_EXPLOSION 18
#define TFTC_SMALL_EXPLOSION 19
#define TFTC_SMALL_EXPLOSION_LAST 22
#define TFTC_BREAK 23
#define TFTC_BREAK_LAST 24
#define TFTC_SPARKS 25
/* The engine keeps a voice of its own, after the others, so no sound takes it. */
#define TFTC_ENGINE_VOICE TFTC_VOICES
/* And so do the loops of the other ships: the hums and the wash of the engines. */
#define TFTC_FIRST_LOOP (TFTC_ENGINE_VOICE + 1)
#define TFTC_LOOPS 8
#define TFTC_ALL_VOICES (TFTC_FIRST_LOOP + TFTC_LOOPS)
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
#define TFTC_FADE_US 300000.0f
/* The ships of a flight group jump almost together, and are heard once. */
#define TFTC_JUMP_TOGETHER_US 1000000u
/* How much of the end of a loop is mixed into its start, in seconds. */
#define TFTC_LOOP_MIX 0.05f
/* 3D sound: the last part of the distance at which a sound is heard, where it
 * fades out, as OpenXWA does. */
#define TFTC_FADE_START 0.75f
/* Farther than anything in a mission. */
#define TFTC_ANY_DISTANCE 1.0e9f

/* A WAV file of the folder. */
typedef struct TieTftcSoundFile {
	char path[96];
	AeronClip clip; /* 0 when the file can't be read */
	int rate;		/* samples per second */
	uint32_t frames;
	float mono_level; /* see TieTftcSounds_MonoLevel */
} TieTftcSoundFile;

/* A line of the table: a sound of a ship, or with species 0, the one for every
 * ship. Lines with the same species and sound are versions of it, and any one
 * of them plays each time. A line that is also a small explosion is here twice. */
typedef struct TieTftcSound {
	uint8_t species;
	uint8_t sound_id;
	uint8_t volume; /* 0..127 */
	float level;	/* on top of the volume, 1 for the file as it is */
	AeronClip clip;
	int rate;
	uint32_t frames;
	float mono_level;
	bool played; /* a small explosion that waits for the others */
} TieTftcSound;

typedef struct TieTftcSoundVoice {
	AeronClip clip;	  /* 0 when the slot is free */
	AeronVoice voice; /* 0 while it is held */
	size_t held_at;	  /* the frame to go on from after a pause */
	float gain;		  /* without the sound volume of the options */
	float pan;
	bool placed; /* has a place, so with 3D sound it plays there */
	TieTftcPlace place;
	float gain_3d; /* as gain, without the distance and the side */
	float pitch;
	float fade; /* 1, down to 0 while it fades out, and up from 0 for a loop */
	bool fading;
	bool loop;
	int priority;
	uint16_t sound_id;
	uint16_t source;
	unsigned frame; /* s_frame when it started */
	uint64_t started_us;
} TieTftcSoundVoice;

static bool s_enabled;
static bool s_chosen = true;
static bool s_loaded;
static TieSound3d s_3d;
static TieTftcSoundFile* s_files;
static size_t s_file_count;
static TieTftcSound* s_sounds;
static size_t s_sound_count;
static TieTftcSoundVoice s_voices[TFTC_ALL_VOICES];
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

/* Mixes the end of a loop into its start, because some of TFTC-C's click when
 * they go round. Takes 16-bit samples and returns how many frames are left. */
static size_t TieTftcSounds_CloseLoop(uint8_t* pcm, size_t frames, size_t channels, size_t mix) {
	if (frames < 4 * mix)
		return frames;
	const size_t left = frames - mix;
	for (size_t i = 0; i < mix * channels; ++i) {
		const float part = (float)(i / channels) / (float)mix;
		const float start = (int16_t)Aeron_ReadU16Le(pcm + 2 * i);
		const float end = (int16_t)Aeron_ReadU16Le(pcm + 2 * (left * channels + i));
		Aeron_WriteU16Le(pcm + 2 * i, (uint16_t)(int16_t)(start * part + end * (1.0f - part)));
	}
	return left;
}

/* Aeron plays a 3D sound from the mean of its two channels, which is up to 4 dB
 * quieter than both when they differ. This makes up for it. */
static float TieTftcSounds_MonoLevel(const uint8_t* pcm, size_t frames, int bits) {
	double both = 0.0, mean = 0.0;
	for (size_t i = 0; i < frames; ++i) {
		const double left = bits == 8 ? pcm[2 * i] - 128.0 : (int16_t)Aeron_ReadU16Le(pcm + 4 * i);
		const double right = bits == 8 ? pcm[2 * i + 1] - 128.0 : (int16_t)Aeron_ReadU16Le(pcm + 4 * i + 2);
		both += (left * left + right * right) / 2.0;
		mean += (left + right) * (left + right) / 4.0;
	}
	return mean > 0.0 ? fminf((float)sqrt(both / mean), 2.0f) : 1.0f;
}

/* The importer only leaves PCM files of 8 or 16 bits, with 1 or 2 channels. */
static AeronClip TieTftcSounds_CreateClip(TieTftcSoundFile* file, uint8_t* wav, size_t size, bool loop) {
	int channels = 0, rate = 0, bits = 0;
	if (size < 12 || memcmp(wav, "RIFF", 4) != 0 || memcmp(wav + 8, "WAVE", 4) != 0)
		return 0;
	for (size_t at = 12; at + 8 <= size;) {
		uint8_t* data = wav + at + 8;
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
			size_t frames = (length < left ? length : left) / (size_t)(channels * bits / 8);
			if (!frames)
				return 0;
			if (loop && bits == 16)
				frames = TieTftcSounds_CloseLoop(data, frames, (size_t)channels, (size_t)((float)rate * TFTC_LOOP_MIX));
			file->rate = rate;
			file->frames = (uint32_t)frames;
			file->mono_level = channels == 2 ? TieTftcSounds_MonoLevel(data, frames, bits) : 1.0f;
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
static const TieTftcSoundFile* TieTftcSounds_File(const char* path, bool loop) {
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
	file->clip = wav ? TieTftcSounds_CreateClip(file, wav, size, loop) : 0;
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
 * lasers before the space bomb, the heavy rocket and the mag pulse. Its
 * explosions follow; for the small ones, 25..32, see TieTftcSounds_SmallLevel.
 * Returns 0 for a sound that isn't used. */
static uint8_t TieTftcSounds_FromXwa(unsigned number) {
	if (number >= 4 && number <= 14)
		return (uint8_t)number;
	if (number >= 17 && number <= 19)
		return (uint8_t)(number - 2);
	switch (number) {
		case 24:
			return TFTC_BIG_EXPLOSION;
		case 33:
			return TFTC_BREAK;
		case 34:
			return TFTC_SPARKS;
		case 35:
			return TIE_TFTC_EXPLOSION_UTILITY;
		case 36:
			return TIE_TFTC_EXPLOSION_FIGHTER;
		case 37:
			return TIE_TFTC_EXPLOSION_FREIGHTER;
		case 38:
		case 39:
			return TIE_TFTC_EXPLOSION_STARSHIP;
		default:
			return 0;
	}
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
		{ "jump_out", TIE_TFTC_JUMP_OUT },
		{ "jump_in", TIE_TFTC_JUMP_IN },
		{ "ambient", TIE_TFTC_HUM },
		{ "engine_wash", TIE_TFTC_ENGINE_WASH },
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

/* TFTC-C's explosions are up to 10 dB quieter than the ones of the original.
 * This makes each kind as loud as the one it replaces. The sparks already are. */
static float TieTftcSounds_ExplosionLevel(uint16_t sound_id) {
	switch (sound_id) {
		case TFTC_BIG_EXPLOSION:
		case TIE_TFTC_EXPLOSION_FIGHTER:
			return 2.5f;
		case TFTC_BREAK:
			return 3.2f;
		case TIE_TFTC_EXPLOSION_UTILITY:
			return 2.2f;
		case TIE_TFTC_EXPLOSION_FREIGHTER:
			return 2.0f;
		case TIE_TFTC_EXPLOSION_STARSHIP:
			return 1.35f;
		default:
			return 1.0f;
	}
}

/* All but one of TFTC-C's eight small explosions are nearly only bass, and can
 * hardly be heard. So that one, 28, takes turns with three other explosions: the
 * break, 33, the container's, 35, and the fighter's, 36. While a ship breaks up,
 * they are about as loud above 300 Hz as the small ones of the original. Returns
 * 0 for the other sounds. */
static float TieTftcSounds_SmallLevel(unsigned number) {
	switch (number) {
		case 28:
			return 1.85f;
		case 33:
			return 3.0f;
		case 35:
			return 1.75f;
		case 36:
			return 1.5f;
		default:
			return 0.0f;
	}
}

static void TieTftcSounds_Add(TieTftcSound sound) {
	TieTftcSound* sounds = realloc(s_sounds, (s_sound_count + 1) * sizeof *sounds);
	if (!sounds)
		return;
	s_sounds = sounds;
	s_sounds[s_sound_count++] = sound;
}

static void TieTftcSounds_AddLine(const char* line) {
	char bank[16], name[80], path[96];
	unsigned species, number, volume, distance;
	if (sscanf(line, "%15s %u %u %u %u %79s", bank, &species, &number, &volume, &distance, name) != 6)
		return;
	const uint8_t sound_id = TieTftcSounds_SoundId(bank, number);
	const float small_level = strcmp(bank, "generic") == 0 ? TieTftcSounds_SmallLevel(number) : 0.0f;
	if ((!sound_id && small_level == 0.0f) || species > UINT8_MAX || volume > 127)
		return;
	/* TFTC-C ends the charged shots of the TIE Advanced and the TIE Defender with
	 * a hiss of more than a second. They use the sound of the other TIEs. */
	const bool hiss = strcmp(name, "Sfx_Weapon/EmpireLaserChChChhh.wav") == 0;
	snprintf(path, sizeof path, "sounds/%s", hiss ? "Sfx_Weapon/EmpireLaserHigh1.wav" : name);
	const bool loop = sound_id == TIE_TFTC_HUM || sound_id == TIE_TFTC_ENGINE_WASH;
	const TieTftcSoundFile* file = TieTftcSounds_File(path, loop);
	if (!file)
		return;
	TieTftcSound sound = {
		.species = (uint8_t)species,
		.volume = (uint8_t)volume,
		.clip = file->clip,
		.rate = file->rate,
		.frames = file->frames,
		.mono_level = file->mono_level,
	};
	if (sound_id) {
		sound.sound_id = sound_id;
		sound.level = TieTftcSounds_ExplosionLevel(sound_id);
		/* The Nebulon-B's hum is 8 dB louder than those of the other ships. */
		if (strcmp(name, "Sfx_StarshipAmbient/MediumAmbient.wav") == 0)
			sound.level = 0.4f;
		TieTftcSounds_Add(sound);
	}
	if (small_level > 0.0f) {
		sound.sound_id = TFTC_SMALL_EXPLOSION;
		sound.level = small_level;
		TieTftcSounds_Add(sound);
	}
}

bool TieTftcSounds_Active(void) { return s_enabled && s_chosen; }

void TieTftcSounds_Load(void) {
	if (!TieTftcSounds_Active() || s_loaded)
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

void TieTftcSounds_SetChosen(bool on) {
	if (s_chosen == on)
		return;
	s_chosen = on;
	if (!on)
		TieTftcSounds_StopAll();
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

/* As XWA: a small explosion isn't heard again until all of them have played. */
static const TieTftcSound* TieTftcSounds_FindSmallExplosion(void) {
	for (int round = 0; round < 2; ++round) {
		TieTftcSound* found = NULL;
		uint32_t left = 0;
		for (size_t i = 0; i < s_sound_count; ++i)
			if (s_sounds[i].sound_id == TFTC_SMALL_EXPLOSION && !s_sounds[i].played &&
				TieTftcSounds_Random() % ++left == 0)
				found = &s_sounds[i];
		if (found) {
			found->played = true;
			return found;
		}
		for (size_t i = 0; i < s_sound_count; ++i)
			s_sounds[i].played = false;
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

static AeronAudioSource3D TieTftcSoundVoice_Source(const TieTftcSoundVoice* v) {
	const TieTftcPlace* place = &v->place;
	const bool any_distance = place->heard_to <= 0.0f;
	return (AeronAudioSource3D) {
		.pos = { place->pos[0], place->pos[1], place->pos[2] },
		.min_dist = any_distance ? TFTC_ANY_DISTANCE : place->full_to,
		.max_dist = any_distance ? TFTC_ANY_DISTANCE : place->heard_to,
		.mute_beyond_max = !any_distance,
		.fade_start = any_distance ? 0.0f : TFTC_FADE_START * place->heard_to,
	};
}

/* Starts a voice, or goes on with one that was held. */
static void TieTftcSoundVoice_Start(TieTftcSoundVoice* v, float volume) {
	volume *= v->fade;
	if (v->placed && s_3d != TIE_SOUND_3D_OFF) {
		const AeronAudioSource3D source = TieTftcSoundVoice_Source(v);
		v->voice = Aeron_AudioVoicePlay3DSource(v->clip, v->gain_3d * volume, v->pitch, v->loop, &source, v->held_at);
	} else {
		v->voice = Aeron_AudioVoicePlayFrom(v->clip, v->gain * volume, v->pan, v->pitch, v->loop, v->held_at);
	}
	if (!v->voice)
		memset(v, 0, sizeof *v);
}

/* Takes a voice out of the mixer. TieTftcSounds_Update goes on with it. */
static void TieTftcSoundVoice_Hold(TieTftcSoundVoice* v, uint64_t now) {
	v->held_at = Aeron_AudioVoiceStopAndGetPosition(v->voice);
	v->voice = 0;
	/* 0 is a sound that had just ended, or one that hadn't begun. */
	if (!v->held_at && now - v->started_us > TFTC_JUST_STARTED_US)
		TieTftcSoundVoice_Stop(v);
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

bool TieTftcSounds_Play(uint16_t sound_id, uint8_t species, uint16_t source, float level, int pan, int priority,
						const TieTftcPlace* place) {
	if (!TieTftcSounds_Active())
		return false;
	TieTftcSounds_Load();
	const bool fly_by = sound_id >= TFTC_FLY_BY && sound_id <= TFTC_FLY_BY_LAST;
	if (fly_by)
		sound_id = TFTC_FLY_BY;
	else if (sound_id >= TFTC_SMALL_EXPLOSION && sound_id <= TFTC_SMALL_EXPLOSION_LAST)
		sound_id = TFTC_SMALL_EXPLOSION;
	else if (sound_id == TFTC_BREAK_LAST)
		sound_id = TFTC_BREAK;
	const TieTftcSound* sound = sound_id == TFTC_SMALL_EXPLOSION ? TieTftcSounds_FindSmallExplosion()
																 : TieTftcSounds_Find(sound_id, species);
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
	/* As the original's four, each small explosion plays once at a time: the next
	 * one starts it again. A big ship sets off up to 12 a second while it breaks
	 * up, and all of them together would cover the rest and take every voice. */
	if (sound_id == TFTC_SMALL_EXPLOSION)
		for (size_t i = 0; i < TFTC_VOICES; ++i)
			if (s_voices[i].sound_id == sound_id && s_voices[i].clip == sound->clip)
				TieTftcSoundVoice_Stop(&s_voices[i]);
	const uint64_t now = Aeron_NowUs();
	if (sound_id == TIE_TFTC_JUMP_OUT || sound_id == TIE_TFTC_JUMP_IN)
		for (size_t i = 0; i < TFTC_VOICES; ++i)
			if (s_voices[i].clip && s_voices[i].sound_id == sound_id && s_voices[i].source == source &&
				now - s_voices[i].started_us < TFTC_JUMP_TOGETHER_US)
				return true;
	TieTftcSoundVoice* v = TieTftcSounds_Slot(priority, now);
	if (!v)
		return true;
	/* iMUSE pans with the same power on every side: a sound in the middle
	 * plays at 0.7 on both. Aeron takes the level of the louder side and a
	 * balance, which is how much of it the other side loses. */
	const float angle = (float)pan / 127.0f * 1.57079633f;
	const float left = cosf(angle), right = sinf(angle);
	const float volume = (float)sound->volume / 127.0f;
	v->clip = sound->clip;
	v->gain = fminf(level * volume, 1.0f) * sound->level * (left > right ? left : right);
	v->pan = left > right ? right / left - 1.0f : 1.0f - left / right;
	v->pitch = 1.0f;
	v->fade = 1.0f;
	v->priority = priority;
	v->sound_id = sound_id;
	v->source = source;
	v->frame = s_frame;
	v->started_us = now;
	if (place) {
		v->placed = true;
		v->place = *place;
		v->gain_3d = fminf(place->level * volume, 1.0f) * sound->level * sound->mono_level;
	}
	TieTftcSoundVoice_Start(v, TieTftcSounds_Volume());
	return true;
}

void TieTftcSounds_FadeOut(uint16_t sound_id) {
	for (size_t i = 0; i < TFTC_VOICES; ++i)
		if (s_voices[i].sound_id == sound_id)
			s_voices[i].fading = true;
}

bool TieTftcSounds_HasFlyBy(uint8_t species) {
	if (!TieTftcSounds_Active())
		return false;
	TieTftcSounds_Load();
	for (size_t i = 0; i < s_sound_count; ++i)
		if (s_sounds[i].sound_id == TFTC_FLY_BY && s_sounds[i].species == species)
			return true;
	return false;
}

bool TieTftcSounds_PlayEngine(uint8_t species, int throttle, float level) {
	if (!TieTftcSounds_Active())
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
	TieTftcSoundVoice_Start(v, TieTftcSounds_Volume());
	return true;
}

void TieTftcSounds_SetLoops(const TieTftcLoop* loops, size_t count) {
	if (!TieTftcSounds_Active())
		return;
	TieTftcSounds_Load();
	/* A loop that isn't asked for again fades out. */
	for (size_t i = TFTC_FIRST_LOOP; i < TFTC_ALL_VOICES; ++i)
		s_voices[i].fading = true;
	for (size_t k = 0; k < count; ++k) {
		const TieTftcSound* sound = TieTftcSounds_Find(loops[k].sound_id, loops[k].species);
		if (!sound)
			continue;
		const float gain_3d = loops[k].level * (float)sound->volume / 127.0f * sound->level;
		/* In the middle, as iMUSE plays it: see TieTftcSounds_Play. */
		const float gain = gain_3d * 0.70710678f;
		TieTftcSoundVoice* same = NULL;
		TieTftcSoundVoice* quietest = &s_voices[TFTC_FIRST_LOOP]; /* a free one has no gain */
		for (size_t i = TFTC_FIRST_LOOP; i < TFTC_ALL_VOICES; ++i) {
			if (s_voices[i].clip == sound->clip &&
				(s_3d == TIE_SOUND_3D_OFF || s_voices[i].source == loops[k].object))
				same = &s_voices[i];
			if (s_voices[i].gain < quietest->gain)
				quietest = &s_voices[i];
		}
		if (!same && gain > quietest->gain) {
			TieTftcSoundVoice_Stop(quietest);
			same = quietest;
			same->clip = sound->clip; /* TieTftcSounds_Update starts it */
			same->pitch = 1.0f;
			same->loop = true;
			same->started_us = Aeron_NowUs();
			/* So two ships with the same file don't play it in step. */
			same->held_at = TieTftcSounds_Random() % sound->frames;
			same->fading = true;
		}
		if (!same || (!same->fading && gain <= same->gain))
			continue;
		same->fading = false;
		same->gain = gain;
		same->gain_3d = gain_3d * sound->mono_level;
		same->source = loops[k].object;
		same->placed = true;
		same->place = (TieTftcPlace) { .object = TIE_TFTC_NO_OBJECT };
		memcpy(same->place.pos, loops[k].pos, sizeof same->place.pos);
	}
}

void TieTftcSounds_Move(const TieTftcListener* listener, void (*follow)(TieTftcPlace* place)) {
	AeronAudioListener ears = { 0 };
	memcpy(ears.pos, listener->pos, sizeof ears.pos);
	memcpy(ears.front, listener->front, sizeof ears.front);
	memcpy(ears.top, listener->up, sizeof ears.top);
	Aeron_Audio3DBeginBatch();
	Aeron_AudioSetListener(&ears);
	for (size_t i = 0; i < TFTC_ALL_VOICES; ++i) {
		TieTftcSoundVoice* v = &s_voices[i];
		if (!v->placed)
			continue;
		if (v->place.object != TIE_TFTC_NO_OBJECT)
			follow(&v->place);
		if (v->voice && s_3d != TIE_SOUND_3D_OFF) {
			const AeronAudioSource3D source = TieTftcSoundVoice_Source(v);
			Aeron_AudioVoiceSet3DSource(v->voice, &source);
		}
	}
	Aeron_Audio3DEndBatch();
}

void TieTftcSounds_Set3d(TieSound3d mode) {
	const bool other_voices = (mode == TIE_SOUND_3D_OFF) != (s_3d == TIE_SOUND_3D_OFF);
	const uint64_t now = Aeron_NowUs();
	for (size_t i = 0; other_voices && i < TFTC_ALL_VOICES; ++i)
		if (s_voices[i].placed && s_voices[i].voice)
			TieTftcSoundVoice_Hold(&s_voices[i], now);
	s_3d = mode;
	/* No doppler, as XWA: most of TFTC-C's fly-bys already have it. */
	Aeron_AudioSetDistanceModel(1.0f, 1.0f, 0.0f);
	Aeron_AudioSetSpatialSettings(&(AeronAudioSpatialSettings) {
		.mode = mode == TIE_SOUND_3D_HEADPHONES ? AERON_AUDIO_OUTPUT_HEADPHONES : AERON_AUDIO_OUTPUT_SPEAKERS,
	});
}

void TieTftcSounds_StopEngine(void) { TieTftcSoundVoice_Stop(&s_voices[TFTC_ENGINE_VOICE]); }

void TieTftcSounds_StopAll(void) {
	for (size_t i = 0; i < TFTC_ALL_VOICES; ++i)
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
	for (size_t i = 0; i < TFTC_ALL_VOICES; ++i) {
		TieTftcSoundVoice* v = &s_voices[i];
		if (!v->clip)
			continue;
		if (!paused)
			v->fade = fminf(v->fade + (v->fading ? -elapsed_us : elapsed_us) / TFTC_FADE_US, 1.0f);
		if ((v->fading && v->fade <= 0.0f) || (v->voice && !Aeron_AudioVoiceIsPlaying(v->voice))) {
			TieTftcSoundVoice_Stop(v);
		} else if (paused && v->voice) {
			TieTftcSoundVoice_Hold(v, now);
		} else if (!paused && !v->voice) {
			TieTftcSoundVoice_Start(v, volume);
		} else if (!paused) {
			const bool in_3d = v->placed && s_3d != TIE_SOUND_3D_OFF;
			Aeron_AudioVoiceSetGain(v->voice, (in_3d ? v->gain_3d : v->gain) * v->fade * volume);
		}
	}
}
