#ifndef TIE_APP_REMASTERED_IMPORT_SCREEN_UPSCALE_H
#define TIE_APP_REMASTERED_IMPORT_SCREEN_UPSCALE_H

/*
 * Restores the original 2D art at four times its size, with the small network
 * of Real-ESRGAN (realesr-general-x4v3): 33 layers of 64 channels, each one a
 * 3x3 convolution and a PReLU, then a convolution that gives 4x4 pixels for
 * each pixel of the image. Its result is added to the image itself, enlarged.
 *
 * It runs on the CPU. The weights are in a TZA file (tza.h), which
 * tools/realesr_export_tza.py makes from the published ones.
 */

#include <stdbool.h>
#include <stdint.h>

#define SCREEN_UPSCALE 4

typedef struct ScreenUpscaler ScreenUpscaler;

/* Loads the weights. Returns NULL when the file is missing or damaged, or
 * without memory. */
ScreenUpscaler* ScreenUpscaler_Load(const char* weights);
void ScreenUpscaler_Free(ScreenUpscaler* upscaler);

/* Restores an sRGB image of `width` x `height` pixels, 3 bytes each, into
 * `out`, which has room for SCREEN_UPSCALE times as many in each direction.
 * Several threads can use the same upscaler. Returns false without memory. */
bool ScreenUpscaler_Run(const ScreenUpscaler* upscaler, const uint8_t* rgb, int width, int height, uint8_t* out);

#endif
