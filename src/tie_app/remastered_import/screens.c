#include "tie_app/remastered_import/screens.h"

#include "imgbake/ktx2_writer.h"
#include "imgbake/palette.h"
#include "tool_threads.h"
#include "util.h"

#include "tie_app/remastered_import/lfd_art.h"
#include "tie_app/remastered_import/screen_upscale.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
	SCREEN_WIDTH = 320,
	SCREEN_HEIGHT = 200,
	MAX_PARTS = 2,
	MAX_FRAMES = 32,
	/* What the network sees around a moving part, so that the part continues the rest of the head. */
	PART_CONTEXT = 24,
	PATH_CAP = 1100,
};

/* The screens, as their films place the pieces. The background is drawn once, `text` (the side where the text goes)
 * on every frame, so the whole restored screen takes the place of `text`. */
static const struct {
	const char* film;
	const char* background;
	const char* text;
	const char* body;
	int x, y; /* the body's place */
	struct {
		const char* name; /* NULL when there are no more */
		int x, y;
	} parts[MAX_PARTS]; /* what moves: it is drawn over the body, and its first image is the face at rest */
} kScreens[] = {
	{ "brf_off", "offbak", "offtxt", "offcr21", 0, 10, { { "eyes", 0, 0 }, { "mouth", 0, 0 } } },
	{ "dbrf_off", "doffbak", "dofftxt", "offcr21", 0, 10, { { "eyes", 0, 0 }, { "mouth", 0, 0 } } },
	{ "brf_ss", "ssbak", "sstxt", "ssrobe9", -24, 12, { { "ssface", -24, 12 } } },
	{ "dbrf_ss", "dssbak", "dsstxt", "ssrobe9", -24, 12, { { "ssface", -24, 12 } } },
};
enum { SCREENS = sizeof kScreens / sizeof kScreens[0] };

typedef struct Screen {
	uint8_t rgb[SCREEN_WIDTH * SCREEN_HEIGHT * 3]; /* the whole screen, with the face at rest */
	Palette palette;
	LfdPicture parts[MAX_PARTS][MAX_FRAMES];
	int frames[MAX_PARTS]; /* how many pictures each part has */
} Screen;

/* An image to restore: a whole screen, or one image of a moving part. */
typedef struct Job {
	int screen;
	int part; /* -1 for the whole screen */
	int frame;
} Job;

typedef struct Import {
	const char* dir;
	const ScreenUpscaler* upscaler;
	const ScreensProgress* progress;
	Screen* screens; /* SCREENS of them */
	Job* jobs;
	int job_count;
	bool* failed; /* for each job */
} Import;

/* ---- The original art ----------------------------------------------------- */

static void Draw(uint8_t* rgb, const LfdPicture* picture, const Palette* palette, int offset_x, int offset_y) {
	for (int y = 0; picture->colors && y < picture->height; ++y) {
		for (int x = 0; x < picture->width; ++x) {
			const int color = picture->colors[y * picture->width + x];
			const int at_x = picture->left + offset_x + x, at_y = picture->top + offset_y + y;
			if (color >= 0 && at_x >= 0 && at_x < SCREEN_WIDTH && at_y >= 0 && at_y < SCREEN_HEIGHT)
				memcpy(rgb + (at_y * SCREEN_WIDTH + at_x) * 3, palette->rgba[color], 3);
		}
	}
}

static bool DrawNamed(uint8_t* rgb, const LfdArchive* archive, const char* name, const Palette* palette, int x, int y) {
	const LfdResource from = LfdArt_Find(archive, TIE_FOURCC('D', 'E', 'L', 'T'), name);
	LfdPicture picture = { 0 };
	const bool ok = from.data && LfdArt_DecodePicture(&picture, from);
	if (ok)
		Draw(rgb, &picture, palette, x, y);
	free(picture.colors);
	return ok;
}

/* Reads the pieces of a screen and draws it as the game does. */
static bool LoadScreen(Screen* screen, int index, const LfdArchive* empire, const LfdArchive* talk) {
	Palette* palette = &screen->palette;
	const int x = kScreens[index].x, y = kScreens[index].y;
	palette_black(palette);
	if (!LfdArt_OverlayPalette(palette, empire, "standard") || !LfdArt_OverlayPalette(palette, talk, kScreens[index].body) ||
		!LfdArt_OverlayPalette(palette, talk, kScreens[index].background) ||
		!DrawNamed(screen->rgb, talk, kScreens[index].background, palette, 0, 0) ||
		!DrawNamed(screen->rgb, talk, kScreens[index].text, palette, 0, 0) ||
		!DrawNamed(screen->rgb, talk, kScreens[index].body, palette, x, y))
		return false;
	for (int i = 0; i < MAX_PARTS && kScreens[index].parts[i].name; ++i) {
		const LfdResource from = LfdArt_Find(talk, TIE_FOURCC('A', 'N', 'I', 'M'), kScreens[index].parts[i].name);
		if (!from.data || !LfdArt_DecodePart(screen->parts[i], MAX_FRAMES, &screen->frames[i], from))
			return false;
		Draw(screen->rgb, &screen->parts[i][0], palette, kScreens[index].parts[i].x, kScreens[index].parts[i].y);
	}
	return true;
}

/* ---- Restoring ------------------------------------------------------------ */

/* Restores a rectangle of the screen and writes it as an opaque sRGB image. The network sees `context` more pixels on
 * each side, where the screen has them. */
static bool RestoreArea(const ScreenUpscaler* upscaler, const uint8_t* rgb, int left, int top, int width, int height,
						int context, const char* path) {
	const int x0 = left > context ? left - context : 0, y0 = top > context ? top - context : 0;
	const int x1 = left + width + context < SCREEN_WIDTH ? left + width + context : SCREEN_WIDTH;
	const int y1 = top + height + context < SCREEN_HEIGHT ? top + height + context : SCREEN_HEIGHT;
	const int seen_width = x1 - x0, seen_height = y1 - y0;
	const int out_width = width * SCREEN_UPSCALE, out_height = height * SCREEN_UPSCALE;
	uint8_t* seen = malloc((size_t)(seen_width * seen_height * 3));
	uint8_t* large = malloc((size_t)(seen_width * seen_height * 3 * SCREEN_UPSCALE * SCREEN_UPSCALE));
	uint8_t* rgba = malloc((size_t)(out_width * out_height * 4));
	bool ok = seen && large && rgba;
	for (int y = 0; ok && y < seen_height; ++y)
		memcpy(seen + y * seen_width * 3, rgb + ((y0 + y) * SCREEN_WIDTH + x0) * 3, (size_t)(seen_width * 3));
	ok = ok && ScreenUpscaler_Run(upscaler, seen, seen_width, seen_height, large);
	for (int y = 0; ok && y < out_height; ++y) {
		for (int x = 0; x < out_width; ++x) {
			const int from_x = (left - x0) * SCREEN_UPSCALE + x, from_y = (top - y0) * SCREEN_UPSCALE + y;
			uint8_t* pixel = rgba + (y * out_width + x) * 4;
			memcpy(pixel, large + (from_y * seen_width * SCREEN_UPSCALE + from_x) * 3, 3);
			pixel[3] = 255;
		}
	}
	const Ktx2WriteLevel level = { out_width, out_height, rgba, (size_t)(out_width * out_height * 4) };
	ok = ok && write_ktx2_rgba_mips(path, &level, 1, KTX2_TF_SRGB, true, KTX2_ALPHA_PREMULTIPLIED);
	free(seen);
	free(large);
	free(rgba);
	return ok;
}

static bool RestoreJob(const Import* import, const Job* job) {
	const Screen* screen = &import->screens[job->screen];
	const char* film = kScreens[job->screen].film;
	char path[PATH_CAP];
	if (job->part < 0)
		return PathFormat(path, sizeof path, "%s/TALK/sprites/%s.ktx2", import->dir, film) &&
			   RestoreArea(import->upscaler, screen->rgb, 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, 0, path);

	const LfdPicture* picture = &screen->parts[job->part][job->frame];
	const char* part = kScreens[job->screen].parts[job->part].name;
	const int x = kScreens[job->screen].parts[job->part].x, y = kScreens[job->screen].parts[job->part].y;
	uint8_t* rgb = malloc(sizeof screen->rgb);
	if (!rgb)
		return false;
	memcpy(rgb, screen->rgb, sizeof screen->rgb);
	Draw(rgb, picture, &screen->palette, x, y);
	const bool ok =
		PathFormat(path, sizeof path, "%s/TALK/atlas/%s_%s/frame_%02d.ktx2", import->dir, film, part, job->frame) &&
		RestoreArea(import->upscaler, rgb, picture->left + x, picture->top + y, picture->width, picture->height,
					PART_CONTEXT, path);
	free(rgb);
	return ok;
}

static void RunJob(void* context, int item, int thread) {
	(void)thread;
	Import* import = context;
	const ScreensProgress* progress = import->progress;
	import->failed[item] = progress->cancelled(progress->context) || !RestoreJob(import, &import->jobs[item]);
	progress->step(progress->context);
}

/* The list of images, and the folders where they go. An image that the screen doesn't hold whole can't be placed. */
static bool ListJobs(Import* import) {
	int total = SCREENS;
	for (int s = 0; s < SCREENS; ++s)
		for (int p = 0; p < MAX_PARTS; ++p)
			total += import->screens[s].frames[p];
	import->jobs = calloc((size_t)total, sizeof *import->jobs);
	import->failed = calloc((size_t)total, sizeof *import->failed);
	char path[PATH_CAP];
	bool ok = import->jobs && import->failed && PathFormat(path, sizeof path, "%s/TALK/sprites", import->dir) &&
			  MakeDirs(path);
	/* The whole screens first: they take the longest. */
	for (int s = 0; ok && s < SCREENS; ++s)
		import->jobs[import->job_count++] = (Job) { s, -1, 0 };
	for (int s = 0; ok && s < SCREENS; ++s) {
		for (int p = 0; ok && p < MAX_PARTS && kScreens[s].parts[p].name; ++p) {
			ok = PathFormat(path, sizeof path, "%s/TALK/atlas/%s_%s", import->dir, kScreens[s].film,
							kScreens[s].parts[p].name) &&
				 MakeDirs(path);
			for (int f = 0; ok && f < import->screens[s].frames[p]; ++f) {
				const LfdPicture* picture = &import->screens[s].parts[p][f];
				const int left = picture->left + kScreens[s].parts[p].x, top = picture->top + kScreens[s].parts[p].y;
				if (!picture->colors)
					continue; /* the game draws nothing for it */
				ok = left >= 0 && top >= 0 && left + picture->width <= SCREEN_WIDTH &&
					 top + picture->height <= SCREEN_HEIGHT;
				import->jobs[import->job_count++] = (Job) { s, p, f };
			}
		}
	}
	return ok;
}

/* ---- Manifests ----------------------------------------------------------- */

static bool WriteScreenManifest(const char* dir, int index) {
	const char* film = kScreens[index].film;
	char path[PATH_CAP];
	TextBuffer text = { 0 };
	TextAppend(&text,
			   "# Written by the OpenTIE Remastered importer. Do not edit.\n"
			   "complete: true\nopaque_background: false\n"
			   "source_space: { width: %d, height: %d, pixel_aspect: vga_4_3 }\n"
			   "actors:\n"
			   "  %s: { hide: true }\n  %s: { hide: true }\n"
			   "  %s:\n    sprite: %s\n    filter: linear\n"
			   "    dst: { x: region_x, y: region_y, w: region_w, h: region_h }\n",
			   SCREEN_WIDTH, SCREEN_HEIGHT, kScreens[index].background, kScreens[index].body, kScreens[index].text, film);
	for (int i = 0; i < MAX_PARTS && kScreens[index].parts[i].name; ++i)
		TextAppend(&text, "  %s: { frames: %s_%s, filter: linear }\n", kScreens[index].parts[i].name, film,
				   kScreens[index].parts[i].name);
	const bool ok = !text.failed && PathFormat(path, sizeof path, "%s/TALK/films/%s", dir, film) && MakeDirs(path) &&
					PathFormat(path, sizeof path, "%s/TALK/films/%s/manifest.yaml", dir, film) &&
					WriteWholeFile(path, text.text, strlen(text.text));
	free(text.text);
	return ok;
}

/* ---- The import ----------------------------------------------------------- */

int Screens_Import(const char* game, const char* weights, const char* dir, int jobs, const ScreensProgress* progress,
				   char* error, size_t cap) {
	LfdArchive empire = { 0 }, talk = { 0 };
	ScreenUpscaler* upscaler = NULL;
	Import import = { .dir = dir, .progress = progress, .screens = calloc(SCREENS, sizeof(Screen)) };
	int made = 0;
	error[0] = '\0';
	if (!import.screens) {
		snprintf(error, cap, "out of memory");
		goto done;
	}
	if (!LfdArt_Open(&empire, game, "RESOURCE/EMPIRE.LFD", error, cap) ||
		!LfdArt_Open(&talk, game, "RESOURCE/TALK.LFD", error, cap))
		goto done;
	for (int i = 0; i < SCREENS; ++i) {
		if (!LoadScreen(&import.screens[i], i, &empire, &talk)) {
			snprintf(error, cap, "the art of %s in TALK.LFD can't be read", kScreens[i].film);
			goto done;
		}
	}
	upscaler = ScreenUpscaler_Load(weights);
	if (!upscaler) {
		snprintf(error, cap, "%s can't be read", weights);
		goto done;
	}
	import.upscaler = upscaler;
	if (!ListJobs(&import)) {
		snprintf(error, cap, "%s can't be written, or the art isn't the expected one", dir);
		goto done;
	}
	progress->start(progress->context, import.job_count);
	parallel_for_threads(import.job_count, jobs, RunJob, &import);
	for (int i = 0; i < import.job_count; ++i) {
		if (import.failed[i]) {
			snprintf(error, cap, "%s could not be restored", kScreens[import.jobs[i].screen].film);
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
	for (int s = 0; import.screens && s < SCREENS; ++s)
		for (int p = 0; p < MAX_PARTS; ++p)
			for (int f = 0; f < MAX_FRAMES; ++f)
				free(import.screens[s].parts[p][f].colors);
	free(import.screens);
	free(import.jobs);
	free(import.failed);
	ScreenUpscaler_Free(upscaler);
	LfdArt_Close(&empire);
	LfdArt_Close(&talk);
	return made;
}
