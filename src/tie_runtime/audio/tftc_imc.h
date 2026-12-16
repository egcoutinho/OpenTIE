#ifndef TIE_RUNTIME_AUDIO_TFTC_IMC_H
#define TIE_RUNTIME_AUDIO_TFTC_IMC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One of TFTC-C's digital iMUSE music files (the .IMC files in Music/): an MCMP container
 * of VIMA blocks holding an iMUS sound with a map. The map's loop is
 * followed: the piece plays its intro once, then repeats the part between
 * its loop marker and its loop jump; once looping is turned off it plays on
 * past the jump into its ending. Pieces without a loop jump repeat whole. */
typedef struct TieTftcImc TieTftcImc;

/* Opens `path` under the TFRemastered folder (TIE_FILE_ROOT_REMASTERED), where
 * the importer copied TFTC-C's music; NULL when
 * it is missing or not a 16-bit IMC sound. */
TieTftcImc* TieTftcImc_Open(const char* path);
int TieTftcImc_Rate(const TieTftcImc* imc);
/* Up to `max_frames` interleaved stereo 16-bit frames at TieTftcImc_Rate;
 * 0 once the piece has ended. */
size_t TieTftcImc_Read(TieTftcImc* imc, int16_t* pcm, size_t max_frames);
/* On by default. Off lets the piece finish through its ending. */
void TieTftcImc_SetLooping(TieTftcImc* imc, bool looping);
void TieTftcImc_Close(TieTftcImc* imc);

#ifdef __cplusplus
}
#endif

#endif
