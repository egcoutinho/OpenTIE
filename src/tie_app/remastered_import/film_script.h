#ifndef TIE_APP_REMASTERED_IMPORT_FILM_SCRIPT_H
#define TIE_APP_REMASTERED_IMPORT_FILM_SCRIPT_H

/*
 * Plays a film of the original game (a FILM resource) without drawing it: for
 * each of its cels, which pieces show, with which picture, and with which
 * colors. It follows landru/film.c, landru/actor.c and landru/fade.c.
 */

#include "tie_app/remastered_import/lfd_art.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The colors as the game keeps them, with 6 bits for each component. */
typedef struct FilmPalette {
	uint8_t rgb[256][3];
} FilmPalette;

/* A piece that the film moves. */
typedef struct FilmActor {
	uint32_t type; /* TIE_FOURCC: DELT, ANIM, or CUST for the video of a video scene */
	char name[9];
	int index; /* its place among the film's objects */
	int states; /* how many pictures it has; set it before playing the film */

	/* While the film plays: */
	int x, y, z;
	int state;
	int clip[4]; /* the part of the screen that it can draw in: left, top, right, bottom */
	int effect; /* the film's first variable: 15 for a glow, 123 for the video */
	bool visible;
	bool flip_x, flip_y;
	int frames; /* how many frames of the video it has shown */

	const uint8_t* script;
	size_t script_size, at;
	int xv, yv, xf, yf, xvf, yvf;
	int clip_v[4];
	int state_v, state_f, state_vf;
} FilmActor;

typedef struct FilmScript FilmScript;

/* Reads the film `name`. Its palettes are looked for in the `count` files of `archives`, in their order. Returns NULL
 * when the film isn't there, is damaged, or without memory. */
FilmScript* FilmScript_Open(const LfdArchive* const* archives, int count, const char* name);
void FilmScript_Close(FilmScript* film);

/* Makes the colors that the film's palettes ask for go around, as tie/play1.c does in two scenes: it makes the lights of
 * a city blink. Call it before playing the film. */
void FilmScript_StartCycles(FilmScript* film);

FilmActor* FilmScript_Actors(FilmScript* film, int* count);

/* The places of the actors in FilmScript_Actors, in the order that the game draws them in this cel. */
const int* FilmScript_Order(const FilmScript* film);

/* Goes to the next cel, the first one at the first call. Returns false after the last one. */
bool FilmScript_Step(FilmScript* film);

/* The number that the game gives to the cel while it shows: 1 for the first one. */
int FilmScript_Cel(const FilmScript* film);

/* The colors on the screen in this cel. */
const FilmPalette* FilmScript_Shown(const FilmScript* film);

/* The colors to restore the pictures of this cel with. While the film goes from some colors to others, this cel is the
 * part `*to` (0 to 1) of the way from `*from` to the returned ones; otherwise `*from` is NULL. */
const FilmPalette* FilmScript_Colors(const FilmScript* film, const FilmPalette** from, float* to);

#endif
