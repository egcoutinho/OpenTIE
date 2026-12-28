#include "tie_app/remastered_import/gpu_upscale.h"

#include "cnn.h"
#include "tza.h"
#include "util.h"

#include "tie_app/remastered_import/screen_upscale.h"

#include <aeron/sync.h>

#include <SDL3/SDL.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
	LAYERS = 34, /* the convolutions, with the last one, which gives the pixels */
	CHANNELS = 64,
	OUTPUTS = 3 * SCREEN_UPSCALE * SCREEN_UPSCALE,
};

/* The buffers of one thread, for images of up to `pixels` pixels with their margin. */
typedef struct Lane {
	SDL_GPUBuffer* tensors[2]; /* each layer reads one and writes the other */
	SDL_GPUBuffer* image;
	SDL_GPUTransferBuffer* upload;
	SDL_GPUTransferBuffer* download;
	size_t pixels;
} Lane;

struct GpuUpscaler {
	ComputeGpu gpu;
	Cnn cnn;
	CnnConv layers[LAYERS];
	AeronMutex* lock; /* one thread at a time records and submits */
	uint16_t halves[256]; /* each value of a byte, from 0 to 1, as a half float */
	Lane lanes[GPU_UPSCALE_LANES];
};

/* The nearest half float of a value from 0 to 1; those of i / 255 are never subnormal. */
static uint16_t ToHalf(float value) {
	int exponent;
	if (value <= 0.0f)
		return 0;
	const float mantissa = frexpf(value, &exponent); /* 0.5 to 1 */
	return (uint16_t)(((exponent + 14) << 10) + (int)((mantissa * 2.0f - 1.0f) * 1024.0f + 0.5f));
}

static float FromHalf(uint32_t half) {
	const uint32_t magnitude = half & 0x7fffu;
	union {
		uint32_t bits;
		float value;
	} result = { .bits = (magnitude << 13) + (112u << 23) };
	if (magnitude < 0x400u) /* zero or subnormal */
		result.value = (float)magnitude / 16777216.0f;
	return half & 0x8000u ? -result.value : result.value;
}

GpuUpscaler* GpuUpscaler_Open(const char* weights, char* error, size_t cap) {
	size_t size = 0;
	char* file = ReadWholeFile(weights, &size);
	GpuUpscaler* upscaler = file ? calloc(1, sizeof *upscaler) : NULL;
	bool ok = upscaler != NULL;
	if (!ok) {
		snprintf(error, cap, "%s can't be read", weights);
	} else {
		for (int i = 0; i < 256; ++i)
			upscaler->halves[i] = ToHalf((float)i / 255.0f);
		upscaler->lock = Aeron_MutexCreate();
		ok = upscaler->lock && compute_gpu_open(&upscaler->gpu, cnn_shader_formats()) &&
			 cnn_open(&upscaler->cnn, &upscaler->gpu, 1u << CNN_CONV, CNN_HALF_VALUES);
		for (int i = 0; ok && i < LAYERS; ++i) {
			char name[32], slopes[32];
			const bool last = i == LAYERS - 1;
			snprintf(name, sizeof name, "body.%d", 2 * i);
			snprintf(slopes, sizeof slopes, "body.%d.weight", 2 * i + 1);
			ok = last ? cnn_load_conv(&upscaler->gpu, file, size, name, CHANNELS, 0, OUTPUTS, &upscaler->layers[i])
					  : cnn_load_conv_prelu(&upscaler->gpu, file, size, name, slopes, i ? CHANNELS : 3, 0, CHANNELS,
											&upscaler->layers[i]);
		}
		if (!ok)
			snprintf(error, cap, "the GPU can't restore pictures: %s", SDL_GetError());
	}
	free(file);
	if (ok)
		return upscaler;
	GpuUpscaler_Close(upscaler);
	return NULL;
}

static void FreeLane(GpuUpscaler* upscaler, Lane* lane) {
	compute_gpu_release(&upscaler->gpu, lane->tensors[0]);
	compute_gpu_release(&upscaler->gpu, lane->tensors[1]);
	compute_gpu_release(&upscaler->gpu, lane->image);
	compute_gpu_release_transfer(&upscaler->gpu, lane->upload);
	compute_gpu_release_transfer(&upscaler->gpu, lane->download);
	memset(lane, 0, sizeof *lane);
}

void GpuUpscaler_Close(GpuUpscaler* upscaler) {
	if (!upscaler)
		return;
	if (upscaler->gpu.device) {
		for (int i = 0; i < GPU_UPSCALE_LANES; ++i)
			FreeLane(upscaler, &upscaler->lanes[i]);
		for (int i = 0; i < LAYERS; ++i)
			cnn_free_conv(&upscaler->gpu, &upscaler->layers[i]);
		cnn_close(&upscaler->cnn);
	}
	compute_gpu_close(&upscaler->gpu);
	if (upscaler->lock)
		Aeron_MutexDestroy(upscaler->lock);
	free(upscaler);
}

/* Two channels go in each uint, and each pair of channels has a plane of w x h of them (cnn.h). */
static size_t TensorBytes(int channels, size_t pixels) { return (size_t)((channels + 1) / 2) * pixels * 4; }

static bool GrowLane(GpuUpscaler* upscaler, Lane* lane, size_t pixels) {
	ComputeGpu* gpu = &upscaler->gpu;
	if (pixels <= lane->pixels)
		return true;
	FreeLane(upscaler, lane);
	lane->pixels = pixels;
	if ((lane->tensors[0] = compute_gpu_buffer(gpu, TensorBytes(CHANNELS, pixels), true)) &&
		(lane->tensors[1] = compute_gpu_buffer(gpu, TensorBytes(CHANNELS, pixels), true)) &&
		(lane->image = compute_gpu_buffer(gpu, TensorBytes(3, pixels), false)) &&
		(lane->upload = compute_gpu_transfer(gpu, TensorBytes(3, pixels), true)) &&
		(lane->download = compute_gpu_transfer(gpu, TensorBytes(OUTPUTS, pixels), false)))
		return true;
	FreeLane(upscaler, lane);
	return false;
}

/* The place in 0..size-1 of `at`, which can be outside it: the image repeats mirrored. */
static int Mirrored(int at, int size) {
	const int period = 2 * (size - 1);
	if (size == 1)
		return 0;
	at = abs(at) % period;
	return at < size ? at : period - at;
}

static SDL_GPUFence* Submit(GpuUpscaler* upscaler, const Lane* lane, uint32_t w, uint32_t h) {
	const size_t pixels = (size_t)w * h;
	SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(upscaler->gpu.device);
	if (!commands)
		return NULL;
	SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(commands);
	SDL_UploadToGPUBuffer(copy, &(SDL_GPUTransferBufferLocation) { lane->upload, 0 },
						  &(SDL_GPUBufferRegion) { lane->image, 0, (uint32_t)TensorBytes(3, pixels) }, false);
	SDL_EndGPUCopyPass(copy);
	CnnTensor from = cnn_tensor(lane->image, 3, h);
	for (int i = 0; i < LAYERS; ++i) {
		const CnnTensor to = cnn_tensor(lane->tensors[i & 1], i == LAYERS - 1 ? OUTPUTS : CHANNELS, h);
		cnn_conv(&upscaler->cnn, commands, CNN_CONV, &upscaler->layers[i], from, (CnnTensor) { 0 }, (CnnTensor) { 0 }, to,
				 h, w, 0, h);
		from = to;
	}
	copy = SDL_BeginGPUCopyPass(commands);
	SDL_DownloadFromGPUBuffer(copy, &(SDL_GPUBufferRegion) { from.buffer, 0, (uint32_t)TensorBytes(OUTPUTS, pixels) },
							  &(SDL_GPUTransferBufferLocation) { lane->download, 0 });
	SDL_EndGPUCopyPass(copy);
	return compute_gpu_submit(commands);
}

bool GpuUpscaler_Run(GpuUpscaler* upscaler, int lane_index, const uint8_t* rgb, int width, int height, int margin,
					 uint8_t* out) {
	SDL_GPUDevice* device = upscaler->gpu.device;
	Lane* lane = &upscaler->lanes[lane_index];
	const int w = width + 2 * margin, h = height + 2 * margin;
	const size_t pixels = (size_t)w * (size_t)h;
	uint32_t* image = GrowLane(upscaler, lane, pixels) ? SDL_MapGPUTransferBuffer(device, lane->upload, false) : NULL;
	if (!image)
		return false;
	for (int y = 0; y < h; ++y) {
		const uint8_t* row = rgb + Mirrored(y - margin, height) * width * 3;
		for (int x = 0; x < w; ++x) {
			const uint8_t* pixel = row + Mirrored(x - margin, width) * 3;
			const size_t at = (size_t)y * (size_t)w + (size_t)x;
			image[at] = upscaler->halves[pixel[0]] | (uint32_t)upscaler->halves[pixel[1]] << 16;
			image[pixels + at] = upscaler->halves[pixel[2]];
		}
	}
	SDL_UnmapGPUTransferBuffer(device, lane->upload);

	Aeron_MutexLock(upscaler->lock);
	SDL_GPUFence* fence = Submit(upscaler, lane, (uint32_t)w, (uint32_t)h);
	Aeron_MutexUnlock(upscaler->lock);
	const uint32_t* result =
		compute_gpu_wait(&upscaler->gpu, fence) ? SDL_MapGPUTransferBuffer(device, lane->download, false) : NULL;
	if (!result)
		return false;
	/* Each pixel's 16 values of a color are its 4x4 pixels of the large image, row by row. */
	for (int y = 0; y < height * SCREEN_UPSCALE; ++y) {
		const int sy = y / SCREEN_UPSCALE;
		for (int x = 0; x < width * SCREEN_UPSCALE; ++x) {
			const int sx = x / SCREEN_UPSCALE;
			const size_t at = (size_t)(sy + margin) * (size_t)w + (size_t)(sx + margin);
			const int inside = y % SCREEN_UPSCALE * SCREEN_UPSCALE + x % SCREEN_UPSCALE;
			for (int c = 0; c < 3; ++c) {
				const int channel = c * SCREEN_UPSCALE * SCREEN_UPSCALE + inside;
				const uint32_t pair = result[(size_t)(channel / 2) * pixels + at];
				const float value = FromHalf(channel & 1 ? pair >> 16 : pair & 0xffffu) * 255.0f +
									(float)rgb[(sy * width + sx) * 3 + c];
				out[(y * width * SCREEN_UPSCALE + x) * 3 + c] =
					value <= 0.0f ? 0 : value >= 255.0f ? 255 : (uint8_t)(value + 0.5f);
			}
		}
	}
	SDL_UnmapGPUTransferBuffer(device, lane->download);
	return true;
}
