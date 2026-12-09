#include "tie_runtime/audio/vima.h"

#include <stdbool.h>
#include <stdint.h>

/* The VIMA ADPCM decoder of LucasArts' digital iMUSE, which TFTC's music
 * files use. Taken from OpenXWA's decompiled X-Wing Alliance iMUSE
 * (src/xwa/audio/imuse/imcodec.c: ImVimaDecodeBlock, ImVimaDecodeAdpcm and
 * their tables); only the decoder, rewritten without the XWA globals. */

static const int8_t s_step_adjust4[8] = { -1, 4, -1, 4, 0, 0, 0, 0 };
static const int8_t s_step_adjust5[8] = { -1, -1, 2, 6, -1, -1, 2, 6 };
static const int8_t s_step_adjust6[16] = { -1, -1, -1, -1, 1, 2, 4, 6, -1, -1, -1, -1, 1, 2, 4, 6 };
static const int8_t s_step_adjust7[32] = { -1, -1, -1, -1, -1, -1, -1, -1, 1, 1, 1, 2, 2, 4, 5, 6,
										   -1, -1, -1, -1, -1, -1, -1, -1, 1, 1, 1, 2, 2, 4, 5, 6 };
static const int8_t s_step_adjust8[64] = {
	-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 1,  1,  1,  1,  1,  2,
	2,  2,  2,  4,  4,  4,  5,  5,  6,  6,  -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
	-1, -1, -1, -1, 1,  1,  1,  1,  1,  2,  2,  2,  2,  4,  4,  4,  5,  5,  6,  6,
};
static const int8_t s_step_adjust9[128] = {
	-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
	-1, -1, -1, -1, -1, -1, 1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  2,  2,  2,  2,  2,  2,  2,  2,  4,  4,
	4,  4,  4,  4,  5,  5,  5,  5,  6,  6,  6,  6,  -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
	-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 1,  1,  1,  1,  1,  1,  1,  1,
	1,  1,  2,  2,  2,  2,  2,  2,  2,  2,  4,  4,  4,  4,  4,  4,  5,  5,  5,  5,  6,  6,  6,  6,
};

static const uint16_t s_step_table[92] = {
	7,     8,     9,     10,    11,    12,   13,    14,    16,    17,    19,    21,    23,    25,
	28,    31,    34,    37,    41,    45,   50,    55,    60,    66,    73,    80,    88,    97,
	107,   118,   130,   143,   157,   173,  190,   209,   230,   253,   279,   307,   337,   371,
	408,   449,   494,   544,   598,   658,  724,   796,   876,   963,   1060,  1166,  1282,  1411,
	1552,  1707,  1878,  2066,  2272,  2499, 2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,
	5894,  6484,  7132,  7845,  8630,  9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350,
	22385, 24623, 27086, 29794, 32767, 0,    0,     0,
};

static const uint8_t s_code_bits[96] = {
	4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
	4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 6, 6, 6, 6, 6,
	6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 0, 0, 0, 0, 0, 0, 0,
};

static const int8_t* const s_step_adjust[8] = {
	NULL, NULL, s_step_adjust4, s_step_adjust5, s_step_adjust6, s_step_adjust7, s_step_adjust8, s_step_adjust9,
};

/* s_step_table[step] times each 6-bit magnitude, built on first use. */
static uint16_t s_decode_table[89][64];
static bool s_decode_table_ready;

static void TieVima_BuildTable(void) {
	for (unsigned magnitude = 0; magnitude < 64; ++magnitude) {
		for (unsigned index = 0; index < 89; ++index) {
			unsigned step = s_step_table[index];
			unsigned value = 0;
			for (unsigned bit = 32; bit; bit >>= 1, step >>= 1)
				if (magnitude & bit)
					value += step;
			s_decode_table[index][magnitude] = (uint16_t)value;
		}
	}
	s_decode_table_ready = true;
}

static uint16_t TieVima_Be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }

bool TieVima_DecodeBlock(int16_t* dst, const uint8_t* src, size_t src_size, size_t dst_bytes) {
	if (!s_decode_table_ready)
		TieVima_BuildTable();
	const uint8_t* const end = src + src_size;
	if (src_size < 3)
		return false;

	/* Header: per channel a step index and a starting sample; a negative
	 * first step index (stored inverted) marks stereo. */
	int8_t step_index[2];
	int16_t predictor[2];
	unsigned channels = 1;
	step_index[0] = (int8_t)*src++;
	if (step_index[0] < 0) {
		step_index[0] = (int8_t)~step_index[0];
		channels = 2;
	}
	predictor[0] = (int16_t)TieVima_Be16(src);
	src += 2;
	if (channels == 2) {
		if (end - src < 3)
			return false;
		step_index[1] = (int8_t)*src++;
		predictor[1] = (int16_t)TieVima_Be16(src);
		src += 2;
	}
	/* XWA's WVSM variant; TFTC-C's music does not use it. */
	if (channels == 2 && predictor[0] == 0x1111 && step_index[1] == 100 && predictor[1] == 0x2222)
		return false;

	const size_t samples = dst_bytes / (2 * channels);
	/* Each channel's codes follow the previous channel's in one bit stream. */
	unsigned bits_used = 0;
	uint16_t buffer = 0;
	if (end - src < 2)
		return false;
	buffer = TieVima_Be16(src);
	src += 2;
#define TIE_VIMA_NEXT_BYTE() (buffer = (uint16_t)(buffer << 8 | (src < end ? *src++ : 0)))
	for (unsigned channel = 0; channel < channels; ++channel) {
		int index = step_index[channel];
		int sample = predictor[channel];
		int16_t* out = dst + channel;
		for (size_t n = 0; n < samples; ++n, out += channels) {
			const unsigned code_bits = s_code_bits[index];
			unsigned sign_bit = 1u << (code_bits - 1);
			const unsigned magnitude_mask = sign_bit - 1;
			bits_used += code_bits;
			unsigned code = ((unsigned)buffer >> (16 - bits_used)) & (sign_bit | magnitude_mask);
			if (bits_used > 7) {
				bits_used -= 8;
				TIE_VIMA_NEXT_BYTE();
			}
			if (code & sign_bit)
				code ^= sign_bit;
			else
				sign_bit = 0;
			if (code == magnitude_mask) {
				/* Escape: a literal 16-bit sample follows in the stream. */
				sample = (int16_t)(uint16_t)(buffer << bits_used);
				TIE_VIMA_NEXT_BYTE();
				sample = (sample & ~0xff) | ((buffer >> (8 - bits_used)) & 0xff);
				TIE_VIMA_NEXT_BYTE();
			} else {
				int value = s_decode_table[index][code << (7 - code_bits)];
				if (code)
					value += (int16_t)s_step_table[index] >> (code_bits - 1);
				if (sign_bit) {
					sample -= value;
					if (sample < -32768)
						sample = -32768;
				} else {
					sample += value;
					if (sample > 32767)
						sample = 32767;
				}
			}
			*out = (int16_t)sample;
			index += s_step_adjust[code_bits][code];
			if (index < 0)
				index = 0;
			else if (index > 88)
				index = 88;
		}
	}
#undef TIE_VIMA_NEXT_BYTE
	return true;
}
