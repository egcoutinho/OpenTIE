#include "tie_app/remastered_import/screens.h"

#include "imgbake/ktx2_writer.h"
#include "imgbake/palette.h"
#include "imgbake/png_write.h"
#include "imgbake/upscale.h"
#include "tool_threads.h"
#include "util.h"
#include "xwau_config.h"

#include "tie_app/remastered_import/screen_upscale.h"
#include "tie_formats/lfd.h"

#include <aeron/byte_order.h>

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

/* A LucasArts resource file, in memory. */
typedef struct Archive {
	uint8_t* data;
	TieLfdIndex index;
} Archive;

/* One of its resources; `data` is NULL when the file doesn't have it. */
typedef struct Resource {
	const uint8_t* data;
	size_t size;
} Resource;

/* A picture: palette colors, or -1 where it has no pixel. An empty one has no `colors`. */
typedef struct Picture {
	int left, top, width, height;
	int16_t* colors;
} Picture;

typedef struct Screen {
	uint8_t rgb[SCREEN_WIDTH * SCREEN_HEIGHT * 3]; /* the whole screen, with the face at rest */
	Palette palette;
	Picture parts[MAX_PARTS][MAX_FRAMES];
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

static bool OpenArchive(Archive* archive, const char* game, const char* rel, char* error, size_t cap) {
	char path[PATH_CAP];
	size_t size = 0;
	TieFormatError problem;
	if (!Xwau_FindFile(game, rel, path, sizeof path)) {
		snprintf(error, cap, "%s has no %s", game, rel);
		return false;
	}
	archive->data = (uint8_t*)ReadWholeFile(path, &size);
	if (archive->data && TieLfdIndex_Parse(archive->data, size, size, &archive->index, &problem))
		return true;
	snprintf(error, cap, "%s can't be read", path);
	return false;
}

static void CloseArchive(Archive* archive) {
	TieLfdIndex_Free(&archive->index);
	free(archive->data);
}

static Resource Find(const Archive* archive, uint32_t type, const char* name) {
	for (uint32_t i = 0; i < archive->index.count; ++i) {
		const TieLfdEntry* entry = &archive->index.entries[i];
		if (entry->type == type && strcmp(entry->name, name) == 0)
			return (Resource) { archive->data + entry->payload_offset, entry->size };
	}
	return (Resource) { NULL, 0 };
}

static bool OverlayPalette(Palette* palette, const Archive* archive, const char* name) {
	const Resource colors = Find(archive, TIE_FOURCC('P', 'L', 'T', 'T'), name);
	return colors.data && palette_overlay(palette, colors.data, (uint32_t)colors.size);
}

/* Decodes a picture (DELT): its rectangle, then runs of pixels, each with its length, its place and its colors. The
 * lowest bit of the length says that the colors are packed: a repeated color, or some colors as they are. */
static bool DecodePicture(Picture* picture, Resource from) {
	const uint8_t* at = from.data;
	const uint8_t* end = at + from.size;
	*picture = (Picture) { 0 };
	if (from.size < 10)
		return false;
	picture->left = Aeron_ReadI16Le(at);
	picture->top = Aeron_ReadI16Le(at + 2);
	picture->width = Aeron_ReadI16Le(at + 4) - picture->left + 1;
	picture->height = Aeron_ReadI16Le(at + 6) - picture->top + 1;
	at += 8;
	if (Aeron_ReadU16Le(at) == 0)
		return true; /* empty; its rectangle can be inverted */
	const int width = picture->width, height = picture->height;
	if (width < 1 || height < 1 || width > SCREEN_WIDTH || height > SCREEN_HEIGHT)
		return false;
	picture->colors = malloc((size_t)(width * height) * sizeof *picture->colors);
	if (!picture->colors)
		return false;
	for (int i = 0; i < width * height; ++i)
		picture->colors[i] = -1;
	while (end - at >= 6 && Aeron_ReadU16Le(at)) {
		const int control = Aeron_ReadU16Le(at), count = control >> 1;
		const int x = Aeron_ReadI16Le(at + 2) - picture->left, y = Aeron_ReadI16Le(at + 4) - picture->top;
		at += 6;
		if (x < 0 || y < 0 || y >= height || count > width - x)
			return false;
		int16_t* row = picture->colors + y * width + x;
		for (int done = 0; done < count;) {
			int run = count, repeated = 0;
			if (control & 1) {
				if (at == end)
					return false;
				run = *at >> 1;
				repeated = *at++ & 1;
			}
			if (run < 1 || run > count - done || end - at < (repeated ? 1 : run))
				return false;
			for (int i = 0; i < run; ++i)
				row[done + i] = at[repeated ? 0 : i];
			at += repeated ? 1 : run;
			done += run;
		}
	}
	return true;
}

/* Decodes the pictures of a moving part (ANIM): their count, then each one with its size. */
static bool DecodePart(Picture* pictures, int* count, Resource from) {
	if (from.size < 2 || Aeron_ReadU16Le(from.data) < 1 || Aeron_ReadU16Le(from.data) > MAX_FRAMES)
		return false;
	size_t at = 2;
	for (int i = 0, total = Aeron_ReadU16Le(from.data); i < total; ++i) {
		if (from.size - at < 4)
			return false;
		const size_t size = Aeron_ReadU32Le(from.data + at);
		at += 4;
		if (size > from.size - at || (size && !DecodePicture(&pictures[i], (Resource) { from.data + at, size })))
			return false;
		at += size;
		*count = i + 1;
	}
	return true;
}

static void Draw(uint8_t* rgb, const Picture* picture, const Palette* palette, int offset_x, int offset_y) {
	for (int y = 0; picture->colors && y < picture->height; ++y) {
		for (int x = 0; x < picture->width; ++x) {
			const int color = picture->colors[y * picture->width + x];
			const int at_x = picture->left + offset_x + x, at_y = picture->top + offset_y + y;
			if (color >= 0 && at_x >= 0 && at_x < SCREEN_WIDTH && at_y >= 0 && at_y < SCREEN_HEIGHT)
				memcpy(rgb + (at_y * SCREEN_WIDTH + at_x) * 3, palette->rgba[color], 3);
		}
	}
}

static bool DrawNamed(uint8_t* rgb, const Archive* archive, const char* name, const Palette* palette, int x, int y) {
	const Resource from = Find(archive, TIE_FOURCC('D', 'E', 'L', 'T'), name);
	Picture picture = { 0 };
	const bool ok = from.data && DecodePicture(&picture, from);
	if (ok)
		Draw(rgb, &picture, palette, x, y);
	free(picture.colors);
	return ok;
}

/* Reads the pieces of a screen and draws it as the game does. */
static bool LoadScreen(Screen* screen, int index, const Archive* empire, const Archive* talk) {
	Palette* palette = &screen->palette;
	const int x = kScreens[index].x, y = kScreens[index].y;
	palette_black(palette);
	if (!OverlayPalette(palette, empire, "standard") || !OverlayPalette(palette, talk, kScreens[index].body) ||
		!OverlayPalette(palette, talk, kScreens[index].background) ||
		!DrawNamed(screen->rgb, talk, kScreens[index].background, palette, 0, 0) ||
		!DrawNamed(screen->rgb, talk, kScreens[index].text, palette, 0, 0) ||
		!DrawNamed(screen->rgb, talk, kScreens[index].body, palette, x, y))
		return false;
	for (int i = 0; i < MAX_PARTS && kScreens[index].parts[i].name; ++i) {
		const Resource from = Find(talk, TIE_FOURCC('A', 'N', 'I', 'M'), kScreens[index].parts[i].name);
		if (!from.data || !DecodePart(screen->parts[i], &screen->frames[i], from))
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

	const Picture* picture = &screen->parts[job->part][job->frame];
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
				const Picture* picture = &import->screens[s].parts[p][f];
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

/* ---- Letters and manifests ------------------------------------------------ */

/* Writes a font of the game, one bit for each pixel, as the atlas that scene2d reads (tools/font/font_extract.c writes
 * the same one with smoothed edges). Each pixel becomes 9 x 10.8, the size it has on a 4:3 screen of 2880x2160. */
static bool WriteFont(const Archive* empire, const char* name, const char* dir) {
	enum { COLUMNS = 16, HEADER = 24, RECORD = 10 };
	const Resource font = Find(empire, TIE_FOURCC('F', 'O', 'N', 'T'), name);
	const uint8_t* data = font.data;
	if (font.size < 12)
		return false;
	const uint32_t first = Aeron_ReadU16Le(data), count = Aeron_ReadU16Le(data + 2), width = Aeron_ReadU16Le(data + 4);
	const uint32_t height = Aeron_ReadU16Le(data + 6), baseline = Aeron_ReadU16Le(data + 8);
	const uint32_t colored = Aeron_ReadU16Le(data + 10);
	const uint32_t row_bytes = width / 8;
	if (colored || !count || count > 256 || !width || width % 8 || width > 64 || !height || height > 64 ||
		font.size < 12 + count + count * row_bytes * height)
		return false;
	const uint8_t* advances = data + 12;
	const uint8_t* bits = advances + count;

	/* A free row below each line of letters keeps them apart when the atlas is drawn smaller. */
	const uint32_t lines = (count + COLUMNS - 1) / COLUMNS, stride = height + 1;
	const uint32_t atlas_width = COLUMNS * width * SCALE_X_4K, atlas_height = (uint32_t)scale_y_4k((int)(lines * stride));
	uint8_t* rgba = calloc((size_t)atlas_width * atlas_height, 4);
	const size_t metrics_size = HEADER + (size_t)count * RECORD;
	uint8_t* metrics = calloc(metrics_size, 1);
	bool ok = rgba && metrics;
	if (ok) {
		memcpy(metrics, "TFNT", 4);
		const uint32_t header[] = { 2,           first,
									count,       atlas_width,
									atlas_height, width * SCALE_X_4K,
									(uint32_t)scale_y_4k((int)height), (uint32_t)scale_y_4k((int)baseline + 1) };
		for (size_t i = 0; i < sizeof header / sizeof header[0]; ++i)
			Aeron_WriteU16Le(metrics + 4 + 2 * i, header[i]);
	}
	for (uint32_t c = 0; ok && c < count; ++c) {
		const uint32_t left = c % COLUMNS * width, top = c / COLUMNS * stride;
		const uint32_t y0 = (uint32_t)scale_y_4k((int)top), y1 = (uint32_t)scale_y_4k((int)(top + height));
		uint8_t* record = metrics + HEADER + (size_t)c * RECORD;
		Aeron_WriteU16Le(record, left * SCALE_X_4K);
		Aeron_WriteU16Le(record + 2, y0);
		Aeron_WriteU16Le(record + 4, width * SCALE_X_4K);
		Aeron_WriteU16Le(record + 6, y1 - y0);
		Aeron_WriteU16Le(record + 8, advances[c] * SCALE_X_4K);
		for (uint32_t row = 0; row < height; ++row) {
			const uint8_t* source = bits + ((size_t)c * height + row) * row_bytes;
			const uint32_t from = (uint32_t)scale_y_4k((int)(top + row)), to = (uint32_t)scale_y_4k((int)(top + row + 1));
			for (uint32_t x = 0; x < width; ++x)
				if (source[x / 8] >> (7 - x % 8) & 1)
					for (uint32_t y = from; y < to; ++y)
						memset(rgba + ((size_t)y * atlas_width + (left + x) * SCALE_X_4K) * 4, 255, SCALE_X_4K * 4);
		}
	}
	char path[PATH_CAP];
	ok = ok && PathFormat(path, sizeof path, "%s/fonts", dir) && MakeDirs(path) &&
		 PathFormat(path, sizeof path, "%s/fonts/%s.png", dir, name) &&
		 write_png_rgba(path, (int)atlas_width, (int)atlas_height, rgba) &&
		 PathFormat(path, sizeof path, "%s/fonts/%s.fnt", dir, name) && WriteWholeFile(path, metrics, metrics_size);
	free(rgba);
	free(metrics);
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
	Archive empire = { 0 }, talk = { 0 };
	ScreenUpscaler* upscaler = NULL;
	Import import = { .dir = dir, .progress = progress, .screens = calloc(SCREENS, sizeof(Screen)) };
	int made = 0;
	error[0] = '\0';
	if (!import.screens) {
		snprintf(error, cap, "out of memory");
		goto done;
	}
	if (!OpenArchive(&empire, game, "RESOURCE/EMPIRE.LFD", error, cap) ||
		!OpenArchive(&talk, game, "RESOURCE/TALK.LFD", error, cap))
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
	if (!ListJobs(&import) || !WriteFont(&empire, "font8", dir)) {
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
	CloseArchive(&empire);
	CloseArchive(&talk);
	return made;
}
