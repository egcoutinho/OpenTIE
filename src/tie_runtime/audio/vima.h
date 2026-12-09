#ifndef TIE_RUNTIME_AUDIO_VIMA_H
#define TIE_RUNTIME_AUDIO_VIMA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Decodes one VIMA-compressed block of `src_size` bytes into `dst_bytes`
 * bytes of interleaved native-endian 16-bit PCM. False when the block is
 * malformed or uses a variant this decoder does not handle. */
bool TieVima_DecodeBlock(int16_t* dst, const uint8_t* src, size_t src_size, size_t dst_bytes);

#ifdef __cplusplus
}
#endif

#endif
