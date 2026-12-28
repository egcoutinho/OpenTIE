#include "tie_app/remastered_import/picture_restore.h"

#include "bc7_codec.h"
#include "jpg_write.h"
#include "ktx2_writer.h"
#include "srgb8.h"

#include "tie_app/remastered_import/gpu_upscale.h"
#include "tie_app/remastered_import/screen_upscale.h"

#include <aeron/log.h>
#include <aeron/sync.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
	/* Mirrored pixels around a frame. */
	FRAME_MARGIN = 10,
	JPEG_QUALITY = 95,
	/* The pixels of the mask, on each side, that the edge of an enlarged pixel depends on. */
	EDGE_REACH = 5,
	EDGE_TAPS = 2 * EDGE_REACH + 1,
	STAR_REACH = 4,
	STAR_TAPS = 2 * STAR_REACH + 1,
};

struct PictureRestorer {
	GpuUpscaler* gpu;
	ScreenUpscaler* cpu;
	AeronMutex* lock; /* guards the opening of `cpu` */
	char weights[1100];
	bool cpu_failed;
	float edge[SCREEN_UPSCALE][EDGE_TAPS]; /* for each enlarged pixel of an original one */
	float star[STAR_TAPS][STAR_TAPS];
};

static double Cubic(double x) {
	x = fabs(x);
	if (x < 1.0)
		return (1.25 * x - 2.25) * x * x + 1.0;
	return x < 2.0 ? ((-0.75 * x + 3.75) * x - 6.0) * x + 3.0 : 0.0;
}

static double Gaussian(double x, double sigma) { return exp(-x * x / (2.0 * sigma * sigma)); }

/* The weights of a cubic enlargement followed by a blur, which turns the steps of a mask into smooth lines. */
static void FillEdgeWeights(PictureRestorer* restorer) {
	const double sigma = 2.2;
	for (int phase = 0; phase < SCREEN_UPSCALE; ++phase) {
		double weights[EDGE_TAPS] = { 0 }, sum = 0.0;
		for (int blur = -9; blur <= 9; ++blur) {
			const double at = (phase + blur + 0.5) / SCREEN_UPSCALE - 0.5;
			for (int tap = 0; tap < EDGE_TAPS; ++tap)
				weights[tap] += Gaussian(blur, sigma) * Cubic(at - (tap - EDGE_REACH));
		}
		for (int tap = 0; tap < EDGE_TAPS; ++tap)
			sum += weights[tap];
		for (int tap = 0; tap < EDGE_TAPS; ++tap)
			restorer->edge[phase][tap] = (float)(weights[tap] / sum);
	}
}

/* A star becomes a small round dot, as bright in its center as the original pixel. */
static void FillStarWeights(PictureRestorer* restorer) {
	const double sigma = 1.15;
	for (int y = 0; y < STAR_TAPS; ++y)
		for (int x = 0; x < STAR_TAPS; ++x)
			restorer->star[y][x] = (float)(Gaussian(x - STAR_REACH, sigma) * Gaussian(y - STAR_REACH, sigma));
}

/* The network on the CPU, which is only loaded when the GPU can't be used. */
static const ScreenUpscaler* OpenCpu(PictureRestorer* restorer) {
	Aeron_MutexLock(restorer->lock);
	if (!restorer->cpu && !restorer->cpu_failed) {
		restorer->cpu = ScreenUpscaler_Load(restorer->weights);
		restorer->cpu_failed = !restorer->cpu;
	}
	const ScreenUpscaler* cpu = restorer->cpu;
	Aeron_MutexUnlock(restorer->lock);
	return cpu;
}

PictureRestorer* PictureRestorer_Open(const char* weights, char* error, size_t cap) {
	char problem[256] = "";
	PictureRestorer* restorer = calloc(1, sizeof *restorer);
	if (!restorer || !(restorer->lock = Aeron_MutexCreate()) ||
		snprintf(restorer->weights, sizeof restorer->weights, "%s", weights) >= (int)sizeof restorer->weights) {
		snprintf(error, cap, "out of memory");
		PictureRestorer_Close(restorer);
		return NULL;
	}
	FillEdgeWeights(restorer);
	FillStarWeights(restorer);
	restorer->gpu = GpuUpscaler_Open(weights, problem, sizeof problem);
	if (!restorer->gpu) {
		Aeron_LogWarn("tie.remastered", "The cutscenes are restored on the CPU, which is slow: %s", problem);
		if (!OpenCpu(restorer)) {
			snprintf(error, cap, "%s can't be read", weights);
			PictureRestorer_Close(restorer);
			return NULL;
		}
	}
	bc7_codec_init();
	return restorer;
}

void PictureRestorer_Close(PictureRestorer* restorer) {
	if (!restorer)
		return;
	GpuUpscaler_Close(restorer->gpu);
	ScreenUpscaler_Free(restorer->cpu);
	if (restorer->lock)
		Aeron_MutexDestroy(restorer->lock);
	free(restorer);
}

static bool Enlarge(PictureRestorer* restorer, int thread, const uint8_t* rgb, int width, int height, int margin,
					uint8_t* out) {
	if (restorer->gpu && GpuUpscaler_Run(restorer->gpu, thread, rgb, width, height, margin, out))
		return true;
	const ScreenUpscaler* cpu = OpenCpu(restorer);
	return cpu && ScreenUpscaler_Run(cpu, rgb, width, height, out);
}

/* ---- Pieces --------------------------------------------------------------- */

static int Clamp(int value, int limit) { return value < 0 ? 0 : value >= limit ? limit - 1 : value; }

/* Gives the pixels without a color the average of the ones beside them, from the edge outwards. */
static bool SpreadColors(uint8_t* rgb, uint8_t* known, int width, int height, int steps) {
	const size_t pixels = (size_t)width * (size_t)height;
	uint8_t* next = malloc(pixels);
	bool more = next != NULL;
	for (int step = 0; more && step < steps; ++step) {
		more = false;
		memcpy(next, known, pixels);
		for (int y = 0; y < height; ++y) {
			for (int x = 0; x < width; ++x) {
				const int at = y * width + x;
				int sum[3] = { 0 }, count = 0;
				if (known[at])
					continue;
				for (int by = y > 0 ? y - 1 : 0; by <= y + 1 && by < height; ++by) {
					for (int bx = x > 0 ? x - 1 : 0; bx <= x + 1 && bx < width; ++bx) {
						const int beside = by * width + bx;
						if (!known[beside])
							continue;
						for (int c = 0; c < 3; ++c)
							sum[c] += rgb[beside * 3 + c];
						++count;
					}
				}
				if (!count)
					continue;
				for (int c = 0; c < 3; ++c)
					rgb[at * 3 + c] = (uint8_t)((sum[c] + count / 2) / count);
				next[at] = 1;
				more = true;
			}
		}
		memcpy(known, next, pixels);
	}
	free(next);
	return next != NULL;
}

/* Where a pixel of the piece is in the pictures of a PictureSource. */
static size_t PixelAt(const PictureSource* source, int x, int y) {
	return (size_t)(y + PICTURE_MARGIN) * (size_t)(source->width + 2 * PICTURE_MARGIN) + (size_t)(x + PICTURE_MARGIN);
}

static PicturePart PartAt(const PictureSource* source, int x, int y) { return source->parts[PixelAt(source, x, y)]; }

/* The enlarged mask of the parts from `lowest` on, from 0 to 1. A piece that ends at the border of its picture ends there
 * exactly. */
static float* SmoothMask(const PictureRestorer* restorer, const PictureSource* source, PicturePart lowest) {
	const int width = source->width, height = source->height;
	const int large_width = width * SCREEN_UPSCALE, large_height = height * SCREEN_UPSCALE;
	float* rows = malloc((size_t)large_width * (size_t)height * sizeof *rows);
	float* smooth = malloc((size_t)large_width * (size_t)large_height * sizeof *smooth);
	for (int y = 0; rows && smooth && y < height; ++y) {
		for (int x = 0; x < large_width; ++x) {
			const float* weights = restorer->edge[x % SCREEN_UPSCALE];
			float sum = 0.0f;
			for (int tap = 0; tap < EDGE_TAPS; ++tap)
				sum += weights[tap] * (PartAt(source, Clamp(x / SCREEN_UPSCALE + tap - EDGE_REACH, width), y) >= lowest);
			rows[y * large_width + x] = sum;
		}
	}
	for (int y = 0; rows && smooth && y < large_height; ++y) {
		const float* weights = restorer->edge[y % SCREEN_UPSCALE];
		for (int x = 0; x < large_width; ++x) {
			float sum = 0.0f;
			for (int tap = 0; tap < EDGE_TAPS; ++tap)
				sum += weights[tap] * rows[Clamp(y / SCREEN_UPSCALE + tap - EDGE_REACH, height) * large_width + x];
			sum = (sum - 0.5f) * 2.6f + 0.5f;
			smooth[y * large_width + x] = sum < 0.0f ? 0.0f : sum > 1.0f ? 1.0f : sum;
		}
	}
	free(rows);
	if (!rows) {
		free(smooth);
		return NULL;
	}
	return smooth;
}

/* How opaque the enlarged piece is, from 0 to 1. Its edge is soft, but not on its own side where a neighbor touches it:
 * the neighbor's edge is soft too, and what is behind both would show between them. */
static float* Opacity(const PictureRestorer* restorer, const PictureSource* source) {
	float* edge = SmoothMask(restorer, source, PICTURE_OVERLAP);
	float* joined = SmoothMask(restorer, source, PICTURE_TOUCHED);
	const int large_width = source->width * SCREEN_UPSCALE, large_height = source->height * SCREEN_UPSCALE;
	for (int y = 0; edge && joined && y < large_height; ++y)
		for (int x = 0; x < large_width; ++x)
			if (PartAt(source, x / SCREEN_UPSCALE, y / SCREEN_UPSCALE) == PICTURE_OWN)
				edge[y * large_width + x] = joined[y * large_width + x];
	if (!joined) {
		free(edge);
		edge = NULL;
	}
	free(joined);
	return edge;
}

static int Brightness(const PictureSource* source, int x, int y) {
	const uint8_t* rgb = source->rgb + PixelAt(source, x, y) * 3;
	const int brightest = rgb[0] > rgb[1] ? rgb[0] : rgb[1];
	return PartAt(source, x, y) != PICTURE_UNKNOWN ? (rgb[2] > brightest ? rgb[2] : brightest) : 0;
}

/* Whether a pixel is a point of light on its own: a star, or a small lamp in the dark. */
static bool IsStar(const PictureSource* source, int x, int y) {
	const int own = Brightness(source, x, y);
	int around = 0;
	if (own <= 25 || PartAt(source, x, y) < PICTURE_OVERLAP)
		return false;
	for (int dy = -1; dy <= 1; ++dy)
		for (int dx = -1; dx <= 1; ++dx)
			around += dx || dy ? Brightness(source, x + dx, y + dy) : 0;
	return around * 5 < own * 8 && around < 25 * 8;
}

/* The network takes the light of a lone pixel for noise and dims it. This draws such points of light again over the
 * restored picture, which is linear with its colors multiplied by alpha. */
static void DrawStars(const PictureRestorer* restorer, const PictureSource* source, float* large) {
	const int large_width = source->width * SCREEN_UPSCALE, large_height = source->height * SCREEN_UPSCALE;
	for (int y = 0; y < source->height; ++y) {
		for (int x = 0; x < source->width; ++x) {
			if (!IsStar(source, x, y))
				continue;
			const uint8_t* rgb = source->rgb + PixelAt(source, x, y) * 3;
			const float color[3] = { srgb8_to_linear(rgb[0]), srgb8_to_linear(rgb[1]), srgb8_to_linear(rgb[2]) };
			for (int ty = 0; ty < STAR_TAPS; ++ty) {
				const int at_y = y * SCREEN_UPSCALE + 1 + ty - STAR_REACH;
				for (int tx = 0; tx < STAR_TAPS; ++tx) {
					const int at_x = x * SCREEN_UPSCALE + 1 + tx - STAR_REACH;
					if (at_x < 0 || at_y < 0 || at_x >= large_width || at_y >= large_height)
						continue;
					float* pixel = large + ((size_t)at_y * (size_t)large_width + (size_t)at_x) * 4;
					for (int c = 0; c < 3; ++c) {
						const float light = color[c] * restorer->star[ty][tx];
						if (light > pixel[c])
							pixel[c] = light;
						if (light > pixel[3])
							pixel[3] = light;
					}
				}
			}
		}
	}
}

static bool WritePicture(const char* path, const uint8_t* rgba, int width, int height) {
	const size_t size = bc7_codec_image_size(width, height);
	uint8_t* blocks = malloc(size);
	bool ok = blocks && bc7_codec_encode_image(blocks, size, rgba, width, height, BC7_QUALITY_MED) == size;
	bc7_codec_clear_cache();
	const Ktx2WriteLevel level = { width, height, blocks, size };
	ok = ok && write_ktx2_bc7_mips(path, &level, 1, KTX2_TF_SRGB, true, KTX2_ALPHA_PREMULTIPLIED);
	free(blocks);
	return ok;
}

/* The piece with its margin, or a copy of its only color when it has just one: the network has nothing to add there.
 * Pixels without a color get the ones beside them, spread outwards, so that the network sees no edge there. */
static bool EnlargePiece(PictureRestorer* restorer, int thread, const PictureSource* source, uint8_t* seen,
						 uint8_t* known, uint8_t* out) {
	const int width = source->width + 2 * PICTURE_MARGIN, height = source->height + 2 * PICTURE_MARGIN;
	const size_t pixels = (size_t)width * (size_t)height;
	const uint8_t* first = NULL;
	bool plain = true;
	memcpy(seen, source->rgb, pixels * 3);
	for (size_t i = 0; i < pixels; ++i) {
		known[i] = source->parts[i] != PICTURE_UNKNOWN;
		if (!known[i])
			continue;
		if (!first)
			first = seen + i * 3;
		plain = plain && memcmp(first, seen + i * 3, 3) == 0;
	}
	if (plain) {
		for (size_t i = 0; first && i < pixels * SCREEN_UPSCALE * SCREEN_UPSCALE; ++i)
			memcpy(out + i * 3, first, 3);
		return first != NULL;
	}
	return SpreadColors(seen, known, width, height, PICTURE_MARGIN + 4) &&
		   Enlarge(restorer, thread, seen, width, height, 0, out);
}

bool PictureRestorer_Piece(PictureRestorer* restorer, int thread, const PictureSource* source, const char* path) {
	const int width = source->width + 2 * PICTURE_MARGIN, height = source->height + 2 * PICTURE_MARGIN;
	if (!memchr(source->parts, PICTURE_OWN, (size_t)width * (size_t)height)) {
		const uint8_t clear[4 * 4 * 4] = { 0 }; /* one block: an animation can have empty pictures */
		return WritePicture(path, clear, 4, 4);
	}
	const int out_width = source->width * SCREEN_UPSCALE, out_height = source->height * SCREEN_UPSCALE;
	const size_t pixels = (size_t)width * (size_t)height, out_pixels = (size_t)out_width * (size_t)out_height;
	uint8_t* seen = calloc(pixels, 3);
	uint8_t* known = calloc(pixels, 1);
	uint8_t* large = malloc(pixels * 3 * SCREEN_UPSCALE * SCREEN_UPSCALE);
	float* linear = malloc(out_pixels * 4 * sizeof *linear);
	uint8_t* rgba = malloc(out_pixels * 4);
	float* alpha = Opacity(restorer, source);
	bool ok = seen && known && large && linear && rgba && alpha &&
			  EnlargePiece(restorer, thread, source, seen, known, large);
	if (ok) {
		for (int y = 0; y < out_height; ++y) {
			const uint8_t* from = large + ((size_t)(y + PICTURE_MARGIN * SCREEN_UPSCALE) * (size_t)width * SCREEN_UPSCALE +
										   PICTURE_MARGIN * SCREEN_UPSCALE) * 3;
			for (int x = 0; x < out_width; ++x) {
				const size_t at = (size_t)y * (size_t)out_width + (size_t)x;
				for (int c = 0; c < 3; ++c)
					linear[at * 4 + (size_t)c] = srgb8_to_linear(from[x * 3 + c]) * alpha[at];
				linear[at * 4 + 3] = alpha[at];
			}
		}
		DrawStars(restorer, source, linear);
		for (size_t i = 0; i < out_pixels; ++i) {
			for (int c = 0; c < 3; ++c)
				rgba[i * 4 + (size_t)c] = linear_to_srgb8(linear[i * 4 + (size_t)c]);
			const float opacity = linear[i * 4 + 3];
			rgba[i * 4 + 3] = opacity >= 1.0f ? 255 : (uint8_t)(opacity * 255.0f + 0.5f);
		}
		ok = WritePicture(path, rgba, out_width, out_height);
	}
	free(seen);
	free(known);
	free(large);
	free(linear);
	free(rgba);
	free(alpha);
	return ok;
}

/* ---- Frames --------------------------------------------------------------- */

bool PictureRestorer_Frame(PictureRestorer* restorer, int thread, const uint8_t* rgb, int width, int height,
						   const char* path) {
	uint8_t* large = malloc((size_t)(width * height * 3) * SCREEN_UPSCALE * SCREEN_UPSCALE);
	const bool ok = large && Enlarge(restorer, thread, rgb, width, height, FRAME_MARGIN, large) &&
					write_jpg_rgb(path, width * SCREEN_UPSCALE, height * SCREEN_UPSCALE, large, JPEG_QUALITY);
	free(large);
	return ok;
}
