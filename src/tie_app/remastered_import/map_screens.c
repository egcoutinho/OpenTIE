#include "tie_app/remastered_import/map_screens.h"

#include "bc7_codec.h"
#include "imgbake/palette.h"
#include "tool_threads.h"
#include "util.h"

#include "tie_app/remastered_import/lfd_art.h"
#include "tie_app/remastered_import/picture_restore.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
	SCREEN_WIDTH = 320,
	SCREEN_HEIGHT = 200,
	BACKGROUNDS = 2,
	MAX_PIECES = 3,
	MAX_STATES = 32,
	/* The map in the screen, and the color behind its stars. */
	MAP_LEFT = 14,
	MAP_RIGHT = 306,
	MAP_HEIGHT = 147,
	MAP_COLOR = 16,
	PATH_CAP = 1100,
};

/* The screens, as tie/map.c puts them together. The restored screen has the backgrounds and what fills the map. It takes
 * the place of the first background, which the game draws under all the rest but the other one, and that one is beside it
 * or doesn't change. `y` and `rest` are where a piece ends up and the picture that it shows there: the pieces after it
 * are restored with it behind them. */
static const struct {
	const char* film; /* the name that the game gives the scene */
	const char* palette;
	const char* backgrounds[BACKGROUNDS];
	const char* map; /* NULL for the stars */
	int map_top;
	struct {
		const char* name; /* NULL when there are no more */
		bool moves; /* an ANIM */
		int y, rest;
	} pieces[MAX_PIECES];
} kScreens[] = {
	{ "brief",
	  "brfpnl",
	  { "brfmap1", "brfmap2" },
	  NULL,
	  19,
	  { { "pnlhldr", true, 85, 2 }, { "brfpnl", false, 11, 0 }, { "brfbutns", true, 12, 0 } } },
	{ "combat_a",
	  "combatvr",
	  { "cmbtmap1", "cmbtmap3" },
	  "cmbtmap2",
	  7,
	  { { "title", false, 0, 0 }, { "cmbticns", true, 0, 0 } } },
	{ "combat_b",
	  "brfpnl",
	  { "cmbtmap1", "cmbtmap3" },
	  "cmbtmap2",
	  7,
	  { { "title", false, 0, 0 }, { "cmbticns", true, 0, 0 } } },
	{ "train",
	  "brfpnl",
	  { "trnmap1", "trnmap3" },
	  NULL,
	  7,
	  { { "trntitle", false, 0, 0 }, { "cmbticns", true, 0, 0 } } },
};
enum { SCREENS = sizeof kScreens / sizeof kScreens[0] };

typedef struct Screen {
	Palette palette;
	/* The colors of the screen's pixels: with nothing over it, then with one more piece in each. */
	uint8_t colors[MAX_PIECES + 1][SCREEN_WIDTH * SCREEN_HEIGHT];
	LfdPicture pieces[MAX_PIECES][MAX_STATES];
	int states[MAX_PIECES];
} Screen;

/* A picture to restore: a whole screen, or a state of a piece. */
typedef struct Job {
	int screen;
	int piece; /* -1 for the whole screen */
	int state;
	bool failed;
} Job;

typedef struct Import {
	const char* dir;
	const ScreensProgress* progress;
	PictureRestorer* restorer;
	Screen* screens;
	Job jobs[SCREENS * (1 + MAX_PIECES * MAX_STATES)];
	int job_count;
} Import;

/* ---- The original art ----------------------------------------------------- */

/* Draws a picture inside of `clip`: left, top, right and bottom. */
static void Draw(uint8_t* colors, const LfdPicture* picture, int offset_y, const int clip[4]) {
	for (int y = 0; picture->colors && y < picture->height; ++y) {
		for (int x = 0; x < picture->width; ++x) {
			const int color = picture->colors[y * picture->width + x];
			const int at_x = picture->left + x, at_y = picture->top + offset_y + y;
			if (color >= 0 && at_x >= clip[0] && at_y >= clip[1] && at_x < clip[2] && at_y < clip[3])
				colors[at_y * SCREEN_WIDTH + at_x] = (uint8_t)color;
		}
	}
}

static bool DrawNamed(uint8_t* colors, const LfdArchive* archive, const char* name, int offset_y, const int clip[4]) {
	const LfdResource from = LfdArt_Find(archive, TIE_FOURCC('D', 'E', 'L', 'T'), name);
	LfdPicture picture = { 0 };
	const bool ok = from.data && LfdArt_DecodePicture(&picture, from);
	if (ok)
		Draw(colors, &picture, offset_y, clip);
	free(picture.colors);
	return ok;
}

static bool LoadScreen(Screen* screen, int index, const LfdArchive* empire, const LfdArchive* player,
					   const LfdArchive* map) {
	static const int whole[4] = { 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT };
	const int top = kScreens[index].map_top;
	const int inside[4] = { MAP_LEFT, top, MAP_RIGHT, top + MAP_HEIGHT };
	uint8_t* colors = screen->colors[0];
	palette_black(&screen->palette);
	if (!LfdArt_OverlayPalette(&screen->palette, empire, "standard") ||
		!LfdArt_OverlayPalette(&screen->palette, player, "range") ||
		!LfdArt_OverlayPalette(&screen->palette, map, kScreens[index].palette))
		return false;
	for (int i = 0; i < BACKGROUNDS; ++i)
		if (!DrawNamed(colors, map, kScreens[index].backgrounds[i], 0, whole))
			return false;
	for (int y = inside[1]; y < inside[3]; ++y)
		memset(colors + y * SCREEN_WIDTH + inside[0], MAP_COLOR, (size_t)(inside[2] - inside[0]));
	if (kScreens[index].map ? !DrawNamed(colors, map, kScreens[index].map, top, inside)
							: !DrawNamed(colors, empire, "stars", top, inside))
		return false;
	for (int i = 0; i < MAX_PIECES && kScreens[index].pieces[i].name; ++i) {
		const bool moves = kScreens[index].pieces[i].moves;
		const LfdResource from =
			LfdArt_Find(map, moves ? TIE_FOURCC('A', 'N', 'I', 'M') : TIE_FOURCC('D', 'E', 'L', 'T'),
						kScreens[index].pieces[i].name);
		if (!from.data || !(moves ? LfdArt_DecodePart(screen->pieces[i], MAX_STATES, &screen->states[i], from)
								  : LfdArt_DecodePicture(screen->pieces[i], from)))
			return false;
		if (!moves)
			screen->states[i] = 1;
		if (kScreens[index].pieces[i].rest >= screen->states[i])
			return false;
		memcpy(screen->colors[i + 1], screen->colors[i], sizeof screen->colors[i]);
		Draw(screen->colors[i + 1], &screen->pieces[i][kScreens[index].pieces[i].rest], kScreens[index].pieces[i].y,
			 whole);
	}
	return true;
}

/* ---- Restoring ------------------------------------------------------------ */

/* Restores what `picture` has, or the whole screen without one. The network also sees the pixels of `behind` around it. */
static bool Restore(PictureRestorer* restorer, int thread, const Palette* palette, const uint8_t* behind,
					const LfdPicture* picture, int offset_y, const char* path) {
	const int left = picture ? picture->left : 0, top = picture ? picture->top + offset_y : 0;
	const int width = picture ? picture->width : SCREEN_WIDTH, height = picture ? picture->height : SCREEN_HEIGHT;
	const int seen_width = width + 2 * PICTURE_MARGIN, seen_height = height + 2 * PICTURE_MARGIN;
	const size_t pixels = (size_t)seen_width * (size_t)seen_height;
	uint8_t* rgb = calloc(pixels, 3);
	uint8_t* parts = calloc(pixels, 1);
	for (int at = 0; rgb && parts && at < seen_width * seen_height; ++at) {
		const int x = at % seen_width - PICTURE_MARGIN, y = at / seen_width - PICTURE_MARGIN;
		const int at_x = left + x, at_y = top + y;
		const bool inside = picture && x >= 0 && x < width && y >= 0 && y < height;
		const bool on_screen = at_x >= 0 && at_x < SCREEN_WIDTH && at_y >= 0 && at_y < SCREEN_HEIGHT;
		int color = inside ? picture->colors[y * width + x] : -1;
		if (color >= 0) {
			parts[at] = PICTURE_OWN;
		} else if (on_screen) {
			color = behind[at_y * SCREEN_WIDTH + at_x];
			parts[at] = picture ? PICTURE_BESIDE : PICTURE_OWN;
		}
		if (color >= 0)
			memcpy(rgb + at * 3, palette->rgba[color], 3);
	}
	const PictureSource source = { width, height, rgb, parts };
	const bool ok = rgb && parts && PictureRestorer_Piece(restorer, thread, &source, path);
	free(rgb);
	free(parts);
	return ok;
}

static void RunJob(void* context, int item, int thread) {
	Import* import = context;
	Job* job = &import->jobs[item];
	const Screen* screen = &import->screens[job->screen];
	const char* film = kScreens[job->screen].film;
	char path[PATH_CAP];
	if (import->progress->cancelled(import->progress->context))
		job->failed = true;
	else if (job->piece < 0)
		job->failed = !PathFormat(path, sizeof path, "%s/MAP/sprites/%s.ktx2", import->dir, film) ||
					  !Restore(import->restorer, thread, &screen->palette, screen->colors[0], NULL, 0, path);
	else
		job->failed = !PathFormat(path, sizeof path, "%s/MAP/atlas/%s_%s/frame_%02d.ktx2", import->dir, film,
								  kScreens[job->screen].pieces[job->piece].name, job->state) ||
					  !Restore(import->restorer, thread, &screen->palette, screen->colors[job->piece],
							   &screen->pieces[job->piece][job->state], kScreens[job->screen].pieces[job->piece].y, path);
	import->progress->step(import->progress->context);
}

/* The list of pictures, and the folders where they go. */
static bool ListJobs(Import* import) {
	char path[PATH_CAP];
	bool ok = PathFormat(path, sizeof path, "%s/MAP/sprites", import->dir) && MakeDirs(path);
	for (int s = 0; ok && s < SCREENS; ++s) {
		import->jobs[import->job_count++] = (Job) { .screen = s, .piece = -1 };
		for (int p = 0; ok && p < MAX_PIECES && kScreens[s].pieces[p].name; ++p) {
			ok = PathFormat(path, sizeof path, "%s/MAP/atlas/%s_%s", import->dir, kScreens[s].film,
							kScreens[s].pieces[p].name) &&
				 MakeDirs(path);
			for (int state = 0; state < import->screens[s].states[p]; ++state)
				if (import->screens[s].pieces[p][state].colors) /* the game draws nothing for an empty one */
					import->jobs[import->job_count++] = (Job) { .screen = s, .piece = p, .state = state };
		}
	}
	return ok;
}

static bool WriteScreenManifest(const char* dir, int index) {
	const char* film = kScreens[index].film;
	char path[PATH_CAP];
	TextBuffer text = { 0 };
	TextAppend(&text,
			   "# Written by the OpenTIE Remastered importer. Do not edit.\n"
			   "complete: true\nopaque_background: false\n"
			   "source_space: { width: %d, height: %d, pixel_aspect: vga_4_3 }\n"
			   "actors:\n"
			   "  %s:\n    sprite: %s\n    filter: linear\n"
			   "    dst: { x: region_x, y: region_y, w: region_w, h: region_h }\n",
			   SCREEN_WIDTH, SCREEN_HEIGHT, kScreens[index].backgrounds[0], film);
	for (int i = 1; i < BACKGROUNDS; ++i)
		TextAppend(&text, "  %s: { hide: true }\n", kScreens[index].backgrounds[i]);
	for (int i = 0; i < MAX_PIECES && kScreens[index].pieces[i].name; ++i)
		TextAppend(&text, "  %s: { frames: %s_%s, filter: linear }\n", kScreens[index].pieces[i].name, film,
				   kScreens[index].pieces[i].name);
	const bool ok = !text.failed && PathFormat(path, sizeof path, "%s/MAP/films/%s", dir, film) && MakeDirs(path) &&
					PathFormat(path, sizeof path, "%s/MAP/films/%s/manifest.yaml", dir, film) &&
					WriteWholeFile(path, text.text, strlen(text.text));
	free(text.text);
	return ok;
}

/* ---- The import ----------------------------------------------------------- */

int MapScreens_Import(const char* game, const char* weights, const char* dir, int jobs, const ScreensProgress* progress,
					  char* error, size_t cap) {
	LfdArchive empire = { 0 }, player = { 0 }, map = { 0 };
	Import* import = calloc(1, sizeof *import);
	int made = 0;
	error[0] = '\0';
	if (!import || !(import->screens = calloc(SCREENS, sizeof *import->screens))) {
		snprintf(error, cap, "out of memory");
		goto done;
	}
	import->dir = dir;
	import->progress = progress;
	if (!LfdArt_Open(&empire, game, "RESOURCE/EMPIRE.LFD", error, cap) ||
		!LfdArt_Open(&player, game, "RESOURCE/PLAYER.LFD", error, cap) ||
		!LfdArt_Open(&map, game, "RESOURCE/MAP.LFD", error, cap))
		goto done;
	for (int i = 0; i < SCREENS; ++i) {
		if (!LoadScreen(&import->screens[i], i, &empire, &player, &map)) {
			snprintf(error, cap, "the art of %s in MAP.LFD can't be read", kScreens[i].film);
			goto done;
		}
	}
	if (!ListJobs(import)) {
		snprintf(error, cap, "%s can't be written", dir);
		goto done;
	}
	import->restorer = PictureRestorer_Open(weights, error, cap);
	if (!import->restorer)
		goto done;
	progress->start(progress->context, import->job_count);
	bc7_codec_set_max_threads(1); /* each thread encodes its own pictures */
	parallel_for_threads(import->job_count, jobs < PICTURE_RESTORE_THREADS ? jobs : PICTURE_RESTORE_THREADS, RunJob,
						 import);
	bc7_codec_set_max_threads(0);
	for (int i = 0; i < import->job_count; ++i) {
		if (import->jobs[i].failed) {
			snprintf(error, cap, "%s could not be restored", kScreens[import->jobs[i].screen].film);
			goto done;
		}
	}
	for (int i = 0; i < SCREENS; ++i) {
		if (!WriteScreenManifest(dir, i)) {
			snprintf(error, cap, "%s can't be written", dir);
			goto done;
		}
	}
	made = SCREENS;

done:
	for (int s = 0; import && import->screens && s < SCREENS; ++s)
		for (int p = 0; p < MAX_PIECES; ++p)
			for (int state = 0; state < MAX_STATES; ++state)
				free(import->screens[s].pieces[p][state].colors);
	if (import) {
		free(import->screens);
		PictureRestorer_Close(import->restorer);
	}
	free(import);
	LfdArt_Close(&empire);
	LfdArt_Close(&player);
	LfdArt_Close(&map);
	return made;
}
