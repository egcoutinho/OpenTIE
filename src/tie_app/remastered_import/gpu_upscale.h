#ifndef TIE_APP_REMASTERED_IMPORT_GPU_UPSCALE_H
#define TIE_APP_REMASTERED_IMPORT_GPU_UPSCALE_H

/*
 * The network of screen_upscale.h on the GPU, with Aeron's convolutions
 * (tools/cnn). The cutscenes have thousands of pictures, which would take
 * the CPU too long.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The threads that can use an upscaler at the same time. */
#define GPU_UPSCALE_LANES 8

typedef struct GpuUpscaler GpuUpscaler;

/* Opens a GPU device for the upscaler and loads the weights. Returns NULL with
 * the reason in `error`. */
GpuUpscaler* GpuUpscaler_Open(const char* weights, char* error, size_t cap);
void GpuUpscaler_Close(GpuUpscaler* upscaler);

/* Does the same as ScreenUpscaler_Run, and waits for the result. `margin` is
 * how many mirrored pixels to put around the image, so that the network sees no
 * hard edge there; 0 for an image that already has a margin. Each thread uses a
 * `lane` of its own, below GPU_UPSCALE_LANES; while one waits for the GPU, the
 * others can prepare the next images. Returns false when the GPU fails. */
bool GpuUpscaler_Run(GpuUpscaler* upscaler, int lane, const uint8_t* rgb, int width, int height, int margin,
					 uint8_t* out);

#endif
