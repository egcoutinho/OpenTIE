#include "tie_app/remastered_import/screen_upscale.h"

#include "tza.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
	LAYERS = 34,   /* the convolutions, with the last one, which gives the pixels */
	CHANNELS = 64, /* of the image between two layers */
	BLOCK = 32,    /* output channels computed together: what fits in the CPU's vector registers */
	TAPS = 9,      /* 3x3 */
	OUTPUTS = 3 * SCREEN_UPSCALE * SCREEN_UPSCALE,
	MARGIN = 10, /* mirrored pixels around the image, so that the network sees no hard edge there */
};

typedef struct Layer {
	int inputs;
	/* weights[block][tap * inputs + input][output in the block] */
	float* weights;
	float bias[CHANNELS];
	float slope[CHANNELS]; /* the PReLU's, for negative values */
} Layer;

struct ScreenUpscaler {
	Layer layers[LAYERS];
};

static bool HasShape(const TzaTensor* tensor, uint32_t rank, uint32_t outputs, uint32_t inputs) {
	return tensor->rank == rank && tensor->dims[0] == outputs &&
		   (rank == 1 || (tensor->dims[1] == inputs && tensor->dims[2] == 3 && tensor->dims[3] == 3));
}

/* The weights are stored as [output][input][row][column]. */
static bool LoadLayer(Layer* layer, int index, const uint8_t* file, size_t size) {
	char name[32];
	TzaTensor weight, bias, slope;
	const int outputs = index == LAYERS - 1 ? OUTPUTS : CHANNELS;
	layer->inputs = index == 0 ? 3 : CHANNELS;
	snprintf(name, sizeof name, "body.%d.weight", 2 * index);
	if (!tza_find(file, size, name, &weight) || !HasShape(&weight, 4, (uint32_t)outputs, (uint32_t)layer->inputs))
		return false;
	snprintf(name, sizeof name, "body.%d.bias", 2 * index);
	if (!tza_find(file, size, name, &bias) || !HasShape(&bias, 1, (uint32_t)outputs, 0))
		return false;
	for (int i = 0; i < outputs; ++i)
		layer->bias[i] = tza_value(&bias, (uint64_t)i);
	for (int i = 0; i < CHANNELS; ++i)
		layer->slope[i] = 1.0f; /* the last layer has no PReLU */
	if (index < LAYERS - 1) {
		snprintf(name, sizeof name, "body.%d.weight", 2 * index + 1);
		if (!tza_find(file, size, name, &slope) || !HasShape(&slope, 1, CHANNELS, 0))
			return false;
		for (int i = 0; i < CHANNELS; ++i)
			layer->slope[i] = tza_value(&slope, (uint64_t)i);
	}
	layer->weights = calloc((size_t)CHANNELS * TAPS * (size_t)layer->inputs, sizeof *layer->weights);
	if (!layer->weights)
		return false;
	uint64_t at = 0;
	for (int o = 0; o < outputs; ++o)
		for (int i = 0; i < layer->inputs; ++i)
			for (int tap = 0; tap < TAPS; ++tap, ++at)
				layer->weights[((size_t)(o / BLOCK) * TAPS * (size_t)layer->inputs +
								(size_t)(tap * layer->inputs + i)) * BLOCK + (size_t)(o % BLOCK)] = tza_value(&weight, at);
	return true;
}

ScreenUpscaler* ScreenUpscaler_Load(const char* weights) {
	size_t size = 0;
	char* file = ReadWholeFile(weights, &size);
	ScreenUpscaler* upscaler = file ? calloc(1, sizeof *upscaler) : NULL;
	bool ok = upscaler != NULL;
	for (int i = 0; ok && i < LAYERS; ++i)
		ok = LoadLayer(&upscaler->layers[i], i, (const uint8_t*)file, size);
	free(file);
	if (ok)
		return upscaler;
	ScreenUpscaler_Free(upscaler);
	return NULL;
}

void ScreenUpscaler_Free(ScreenUpscaler* upscaler) {
	if (!upscaler)
		return;
	for (int i = 0; i < LAYERS; ++i)
		free(upscaler->layers[i].weights);
	free(upscaler);
}

/* Runs a layer from `in` to `out`, both with a border of one pixel, which is zero, and the channels of a pixel
 * together. The three inputs of a row are then next to each other: one run of 3 * inputs values. */
static void RunLayer(const Layer* layer, const float* in, float* out, int width, int height) {
	const int inputs = layer->inputs, run = 3 * inputs;
	const size_t in_row = (size_t)(width + 2) * (size_t)inputs, out_row = (size_t)(width + 2) * CHANNELS;
	for (int y = 0; y < height; ++y) {
		for (int x = 0; x < width; ++x) {
			const float* source = in + (size_t)y * in_row + (size_t)(x * inputs);
			float* target = out + (size_t)(y + 1) * out_row + (size_t)((x + 1) * CHANNELS);
			const float* weight = layer->weights;
			for (int first = 0; first < CHANNELS; first += BLOCK) {
				float sum[BLOCK];
				memcpy(sum, layer->bias + first, sizeof sum);
				for (int row = 0; row < 3; ++row) {
					const float* values = source + (size_t)row * in_row;
					for (int i = 0; i < run; ++i, weight += BLOCK) {
						const float value = values[i];
						for (int o = 0; o < BLOCK; ++o)
							sum[o] += weight[o] * value;
					}
				}
				for (int o = 0; o < BLOCK; ++o)
					target[first + o] = sum[o] > 0.0f ? sum[o] : sum[o] * layer->slope[first + o];
			}
		}
	}
}

/* The place in 0..size-1 of `at`, which can be outside it: the image repeats mirrored. */
static int Mirrored(int at, int size) {
	const int period = 2 * (size - 1);
	if (size == 1)
		return 0;
	at = abs(at) % period;
	return at < size ? at : period - at;
}

bool ScreenUpscaler_Run(const ScreenUpscaler* upscaler, const uint8_t* rgb, int width, int height, uint8_t* out) {
	const int w = width + 2 * MARGIN, h = height + 2 * MARGIN;
	const size_t values = (size_t)(w + 2) * (size_t)(h + 2) * CHANNELS;
	float* in = calloc(values, sizeof *in);
	float* result = calloc(values, sizeof *result);
	if (!in || !result) {
		free(in);
		free(result);
		return false;
	}
	for (int y = 0; y < h; ++y)
		for (int x = 0; x < w; ++x)
			for (int c = 0; c < 3; ++c)
				in[((size_t)(y + 1) * (size_t)(w + 2) + (size_t)(x + 1)) * 3 + (size_t)c] =
					(float)rgb[(Mirrored(y - MARGIN, height) * width + Mirrored(x - MARGIN, width)) * 3 + c] / 255.0f;
	RunLayer(&upscaler->layers[0], in, result, w, h);
	memset(in, 0, values * sizeof *in); /* the image's border was elsewhere */
	for (int i = 1; i < LAYERS; ++i) {
		float* swap = in;
		in = result;
		result = swap;
		RunLayer(&upscaler->layers[i], in, result, w, h);
	}

	for (int y = 0; y < height * SCREEN_UPSCALE; ++y) {
		for (int x = 0; x < width * SCREEN_UPSCALE; ++x) {
			const int sx = x / SCREEN_UPSCALE, sy = y / SCREEN_UPSCALE;
			const int inside = y % SCREEN_UPSCALE * SCREEN_UPSCALE + x % SCREEN_UPSCALE;
			const float* pixel =
				result + ((size_t)(sy + MARGIN + 1) * (size_t)(w + 2) + (size_t)(sx + MARGIN + 1)) * CHANNELS;
			for (int c = 0; c < 3; ++c) {
				const float value = pixel[c * SCREEN_UPSCALE * SCREEN_UPSCALE + inside] * 255.0f +
									(float)rgb[(sy * width + sx) * 3 + c];
				out[(y * width * SCREEN_UPSCALE + x) * 3 + c] =
					value <= 0.0f ? 0 : value >= 255.0f ? 255 : (uint8_t)(value + 0.5f);
			}
		}
	}
	free(in);
	free(result);
	return true;
}
