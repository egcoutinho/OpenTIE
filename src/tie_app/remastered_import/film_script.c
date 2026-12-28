#include "tie_app/remastered_import/film_script.h"

#include <aeron/byte_order.h>

#include <SDL3/SDL_stdinc.h>

#include <stdlib.h>
#include <string.h>

/* What a film's object is for, and the commands of its script (landru/film.h). */
enum { OBJECT_VIEW = 2, OBJECT_ACTOR = 3, OBJECT_PALETTE = 4 };
enum {
	COMMAND_END = 2,
	COMMAND_TIME = 3,
	COMMAND_POSITION = 4,
	COMMAND_SPEED = 5,
	COMMAND_Z = 6,
	COMMAND_STATE = 7,
	COMMAND_STATE_SPEED = 8,
	COMMAND_EFFECT = 9,
	COMMAND_CLIP = 11,
	COMMAND_CLIP_SPEED = 12,
	COMMAND_SHOW = 13,
	COMMAND_FLIP = 14,
	COMMAND_SET_PALETTE = 15,
	COMMAND_SET_COLOR = 16,
	COMMAND_DEFAULT_PALETTE = 17,
	COMMAND_FADE = 18,
};
enum { FADE_CUT = 1, FADE_THROUGH_COLOR = 2, FADE_TO_COLOR = 3, FADE_FROM_COLOR = 4, FADE_PALETTES = 5 };
enum { SCREEN_WIDTH = 320, SCREEN_HEIGHT = 200 };
enum { OBJECT_HEADER = 22, COMMAND_ARGUMENTS = 8, VIEW_COLORS = 256, MAX_CYCLES = 16 };

/* The film's view or one of its palettes. */
typedef struct Script {
	int kind;
	LfdResource palette;
	const uint8_t* data;
	size_t size, at;
} Script;

/* An object is an actor or another script, in the order of the film. */
typedef struct Slot {
	bool actor;
	int index;
} Slot;

/* A range of colors that goes around by one place every `rate` cels (landru/pal.c). */
typedef struct Cycle {
	int low, high, direction, rate;
	int moved; /* places */
} Cycle;

struct FilmScript {
	int cels, cel; /* `cel` is the next one */
	Slot* slots;
	int slot_count;
	FilmActor* actors;
	int actor_count;
	int* order; /* the actors, in the order that they are drawn in */
	Script* scripts;
	int script_count;
	LfdResource standard; /* the palette that the film starts with */
	/* The colors where the running fade starts, the ones it goes to, and the ones on the screen. */
	FilmPalette from, to, shown;
	Cycle cycles[MAX_CYCLES];
	int cycle_count;
	FilmPalette screen; /* `shown`, after the cycles */
	int fade_wipe, fade_kind; /* waiting to start, when one isn't 0 */
	bool fading; /* between two palettes, over several cels */
	int fade_step, fade_steps;
	float fade_done; /* how far the fade was in this cel; 1 without a fade */
};

FilmScript* FilmScript_Open(const LfdArchive* const* archives, int count, const char* name) {
	LfdResource film = { 0 }, standard = { 0 };
	for (int i = 0; i < count && !film.data; ++i)
		film = LfdArt_Find(archives[i], TIE_FOURCC('F', 'I', 'L', 'M'), name);
	for (int i = 0; i < count && !standard.data; ++i)
		standard = LfdArt_Find(archives[i], TIE_FOURCC('P', 'L', 'T', 'T'), "standard");
	if (!film.data || !standard.data || film.size < 6)
		return NULL;
	const int objects = Aeron_ReadU16Le(film.data + 4);
	FilmScript* script = calloc(1, sizeof *script);
	if (!script)
		return NULL;
	script->cels = Aeron_ReadU16Le(film.data + 2);
	script->standard = standard;
	script->slots = calloc((size_t)objects + 1, sizeof *script->slots);
	script->actors = calloc((size_t)objects + 1, sizeof *script->actors);
	script->scripts = calloc((size_t)objects + 1, sizeof *script->scripts);
	script->order = calloc((size_t)objects + 1, sizeof *script->order);
	bool ok = script->slots && script->actors && script->scripts && script->order;
	size_t at = 6;
	for (int i = 0; ok && i < objects; ++i) {
		if (film.size - at < OBJECT_HEADER) {
			ok = false;
			break;
		}
		const uint8_t* object = film.data + at;
		const uint32_t type = TIE_FOURCC(object[0], object[1], object[2], object[3]);
		const int kind = Aeron_ReadU16Le(object + 16);
		const size_t size = Aeron_ReadU16Le(object + 20);
		char object_name[9] = "";
		memcpy(object_name, object + 4, 8);
		SDL_strlwr(object_name);
		at += OBJECT_HEADER;
		if (size > film.size - at) {
			ok = false;
			break;
		}
		if (kind == OBJECT_ACTOR) {
			FilmActor* actor = &script->actors[script->actor_count];
			*actor = (FilmActor) { .type = type, .index = i, .states = 1, .clip = { 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT },
								   .script = film.data + at, .script_size = size };
			memcpy(actor->name, object_name, sizeof actor->name);
			script->slots[script->slot_count++] = (Slot) { true, script->actor_count++ };
		} else if (kind == OBJECT_VIEW || kind == OBJECT_PALETTE) {
			Script* other = &script->scripts[script->script_count];
			*other = (Script) { .kind = kind, .data = film.data + at, .size = size };
			for (int a = 0; kind == OBJECT_PALETTE && a < count && !other->palette.data; ++a)
				other->palette = LfdArt_Find(archives[a], TIE_FOURCC('P', 'L', 'T', 'T'), object_name);
			script->slots[script->slot_count++] = (Slot) { false, script->script_count++ };
		}
		at += size;
	}
	/* The game puts each actor before the ones that it has with the same depth. */
	for (int i = 0; ok && i < script->actor_count; ++i)
		script->order[i] = script->actor_count - 1 - i;
	if (ok)
		return script;
	FilmScript_Close(script);
	return NULL;
}

void FilmScript_Close(FilmScript* film) {
	if (!film)
		return;
	free(film->slots);
	free(film->actors);
	free(film->scripts);
	free(film->order);
	free(film);
}

void FilmScript_StartCycles(FilmScript* film) {
	for (int i = 0; i < film->script_count; ++i) {
		const LfdResource palette = film->scripts[i].palette;
		if (palette.size < 2 || palette.data[1] < palette.data[0])
			continue;
		size_t at = 2 + 3 * (size_t)(palette.data[1] - palette.data[0] + 1);
		int count = at < palette.size ? palette.data[at++] : 0;
		for (; count > 0 && palette.size - at >= 4 && film->cycle_count < MAX_CYCLES; --count, at += 4) {
			const int speed = Aeron_ReadU16Le(palette.data + at);
			const int start = palette.data[at + 2], end = palette.data[at + 3];
			const Cycle cycle = { start < end ? start : end, start < end ? end : start, start < end ? 1 : -1,
								  speed ? 4915 / speed : 0, 0 };
			bool known = !cycle.rate; /* two palettes can ask for the same */
			for (int c = 0; c < film->cycle_count; ++c)
				known |= film->cycles[c].low == cycle.low && film->cycles[c].high == cycle.high;
			if (!known)
				film->cycles[film->cycle_count++] = cycle;
		}
	}
}

FilmActor* FilmScript_Actors(FilmScript* film, int* count) {
	*count = film->actor_count;
	return film->actors;
}

const int* FilmScript_Order(const FilmScript* film) { return film->order; }

/* ---- Scripts -------------------------------------------------------------- */

typedef struct Command {
	int kind;
	int arguments[COMMAND_ARGUMENTS]; /* the ones it doesn't have are 0 */
	const uint8_t* bytes;
	size_t size;
} Command;

static bool ReadCommand(const uint8_t* script, size_t size, size_t* at, Command* command) {
	if (*at > size || size - *at < 4)
		return false;
	const size_t length = Aeron_ReadU16Le(script + *at);
	if (length < 4 || length > size - *at)
		return false;
	*command = (Command) { .kind = Aeron_ReadU16Le(script + *at + 2), .bytes = script + *at + 4, .size = length - 4 };
	for (size_t i = 0; i < COMMAND_ARGUMENTS && i * 2 + 2 <= command->size; ++i)
		command->arguments[i] = Aeron_ReadI16Le(command->bytes + i * 2);
	*at += length;
	return true;
}

/* A script is a series of times, each with the commands of that cel. Goes past the time when it is `cel`. */
static bool AtCel(const uint8_t* script, size_t size, size_t* at, int cel) {
	Command command;
	size_t next = *at;
	if (!ReadCommand(script, size, &next, &command) || command.kind != COMMAND_TIME || command.arguments[0] != cel)
		return false;
	*at = next;
	return true;
}

static bool NextCommand(const uint8_t* script, size_t size, size_t* at, Command* command) {
	size_t next = *at;
	if (!ReadCommand(script, size, &next, command) || command->kind == COMMAND_TIME || command->kind == COMMAND_END)
		return false;
	*at = next;
	return true;
}

static void WrapState(FilmActor* actor) {
	const int states = actor->states > 0 ? actor->states : 1;
	actor->state = (actor->state % states + states) % states;
}

static void StepActor(FilmActor* actor, int cel, bool fade_waits) {
	Command command;
	actor->frames += actor->visible && !fade_waits; /* tie/play1.c: the video stops for the fades */
	actor->xf += actor->xvf;
	actor->yf += actor->yvf;
	actor->x += actor->xv + actor->xf / 256;
	actor->y += actor->yv + actor->yf / 256;
	actor->xf %= 256;
	actor->yf %= 256;
	for (int i = 0; i < 4; ++i)
		actor->clip[i] += actor->clip_v[i];
	actor->state_f += actor->state_vf;
	actor->state += actor->state_v + actor->state_f / 256;
	actor->state_f %= 256;
	WrapState(actor);
	if (!AtCel(actor->script, actor->script_size, &actor->at, cel))
		return;
	while (NextCommand(actor->script, actor->script_size, &actor->at, &command)) {
		const int* values = command.arguments;
		switch (command.kind) {
			case COMMAND_POSITION:
				actor->x = values[0];
				actor->y = values[1];
				actor->xf = values[2];
				actor->yf = values[3];
				break;
			case COMMAND_SPEED:
				actor->xv = values[0];
				actor->yv = values[1];
				actor->xvf = values[2];
				actor->yvf = values[3];
				break;
			case COMMAND_Z:
				actor->z = values[0];
				break;
			case COMMAND_STATE:
				actor->state = values[0];
				actor->state_f = values[1];
				WrapState(actor);
				break;
			case COMMAND_STATE_SPEED:
				actor->state_v = values[0];
				actor->state_vf = values[1];
				break;
			case COMMAND_EFFECT:
				actor->effect = values[0];
				break;
			case COMMAND_CLIP:
				memcpy(actor->clip, values, sizeof actor->clip);
				break;
			case COMMAND_CLIP_SPEED:
				memcpy(actor->clip_v, values, sizeof actor->clip_v);
				break;
			case COMMAND_SHOW:
				actor->visible = values[0] != 0;
				break;
			case COMMAND_FLIP:
				actor->flip_x = values[0] != 0;
				actor->flip_y = values[1] != 0;
				break;
			default:
				break;
		}
	}
}

/* Sets the colors from `first` to `last`, from `rgb` or, without it, all to `r`, `g` and `b`. */
static void SetColors(FilmPalette* palette, int first, int last, const uint8_t* rgb, int r, int g, int b) {
	for (int i = first; i <= last && i < VIEW_COLORS; ++i) {
		palette->rgb[i][0] = rgb ? rgb[(i - first) * 3] >> 2 : (uint8_t)r;
		palette->rgb[i][1] = rgb ? rgb[(i - first) * 3 + 1] >> 2 : (uint8_t)g;
		palette->rgb[i][2] = rgb ? rgb[(i - first) * 3 + 2] >> 2 : (uint8_t)b;
	}
}

static void SetPalette(FilmPalette* palette, LfdResource from) {
	if (from.size < 2 || from.data[1] < from.data[0] || from.size < 2 + 3 * (size_t)(from.data[1] - from.data[0] + 1))
		return;
	SetColors(palette, from.data[0], from.data[1], from.data + 2, 0, 0, 0);
}

/* Puts the actors with the largest depth first, and keeps the order of the ones with the same depth. */
static void SortActors(FilmScript* film) {
	for (int i = 1; i < film->actor_count; ++i) {
		const int actor = film->order[i];
		int at = i;
		for (; at > 0 && film->actors[film->order[at - 1]].z < film->actors[actor].z; --at)
			film->order[at] = film->order[at - 1];
		film->order[at] = actor;
	}
}

static void StepScript(FilmScript* film, Script* script, int cel) {
	Command command;
	if (!AtCel(script->data, script->size, &script->at, cel))
		return;
	while (NextCommand(script->data, script->size, &script->at, &command)) {
		if (script->kind == OBJECT_PALETTE) {
			if (command.kind == COMMAND_SET_PALETTE)
				SetPalette(&film->to, script->palette);
		} else if (command.kind == COMMAND_SET_COLOR && command.size >= 5) {
			const uint8_t* bytes = command.bytes;
			SetColors(&film->to, bytes[0], bytes[1], NULL, bytes[2], bytes[3], bytes[4]);
		} else if (command.kind == COMMAND_DEFAULT_PALETTE) {
			SetColors(&film->to, 0, VIEW_COLORS - 1, NULL, 0, 0, 0);
			SetPalette(&film->to, film->standard);
		} else if (command.kind == COMMAND_FADE) {
			film->fade_wipe = command.arguments[0] & 0xff;
			film->fade_kind = command.arguments[1] & 0xff;
		}
	}
}

/* ---- Fades ---------------------------------------------------------------- */

/* Starts the fade that waits. Only one between two palettes with a short wipe takes place while the film goes on; the
 * film stops for the others, and what counts is how they end. */
static void StartFade(FilmScript* film, bool new_colors) {
	const int wipe = film->fade_wipe, kind = film->fade_kind;
	film->fade_wipe = film->fade_kind = 0;
	if (!kind)
		return;
	film->from = film->shown;
	if (!new_colors)
		film->to = film->shown;
	if (kind == FADE_PALETTES && wipe < 4) {
		film->fading = true;
		film->fade_step = 0;
		film->fade_steps = wipe == 1 ? 1 : wipe == 2 ? 16 : 32;
	} else if (kind == FADE_TO_COLOR) {
		memset(&film->shown, 0, sizeof film->shown);
	} else {
		film->shown = film->to;
	}
}

static void StepColors(FilmScript* film) {
	const bool waiting = film->fade_wipe || film->fade_kind;
	film->fade_done = 1.0f;
	if (!film->fading) {
		if (memcmp(&film->from, &film->to, sizeof film->to) != 0) {
			if (waiting)
				StartFade(film, true);
			else
				film->shown = film->to;
		} else if (waiting) {
			StartFade(film, false);
		}
	}
	if (!film->fading)
		return;
	int done = film->fade_step * 256 / film->fade_steps;
	if (done < 1)
		done = 1;
	for (int i = 0; i < VIEW_COLORS; ++i)
		for (int c = 0; c < 3; ++c)
			film->shown.rgb[i][c] =
				(uint8_t)(film->from.rgb[i][c] + (film->to.rgb[i][c] - film->from.rgb[i][c]) * done / 256);
	film->fade_done = (float)done / 256.0f;
	film->fading = ++film->fade_step <= film->fade_steps;
}

static void StepCycles(FilmScript* film) {
	film->screen = film->shown;
	for (int i = 0; i < film->cycle_count; ++i) {
		Cycle* cycle = &film->cycles[i];
		const int colors = cycle->high - cycle->low + 1;
		if (film->cel % cycle->rate == 0)
			cycle->moved = (cycle->moved + cycle->direction + colors) % colors;
		for (int c = 0; c < colors; ++c)
			memcpy(film->screen.rgb[cycle->low + (c + cycle->moved) % colors], film->shown.rgb[cycle->low + c], 3);
	}
}

bool FilmScript_Step(FilmScript* film) {
	if (film->cel >= film->cels)
		return false;
	if (film->cel == 0) {
		SetPalette(&film->to, film->standard);
	} else if (!film->fading) {
		film->from = film->to = film->shown;
	}
	for (int i = 0; i < film->slot_count; ++i) {
		if (film->slots[i].actor)
			StepActor(&film->actors[film->slots[i].index], film->cel, film->fade_wipe || film->fade_kind);
		else
			StepScript(film, &film->scripts[film->slots[i].index], film->cel);
	}
	SortActors(film);
	if (film->cel == 0)
		film->from = film->shown = film->to; /* the colors of the scene before it aren't known */
	StepColors(film);
	StepCycles(film);
	++film->cel;
	return true;
}

const FilmPalette* FilmScript_Shown(const FilmScript* film) { return &film->screen; }

int FilmScript_Cel(const FilmScript* film) { return film->cel; }

const FilmPalette* FilmScript_Colors(const FilmScript* film, const FilmPalette** from, float* to) {
	const bool between = film->fade_done < 1.0f;
	*from = between ? &film->from : NULL;
	*to = film->fade_done;
	return between ? &film->to : &film->screen;
}
