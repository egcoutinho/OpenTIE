#include "tie_runtime/audio/tftc_imc.h"

#include "aeron/log.h"
#include "tie_runtime/audio/vima.h"
#include "tie_runtime/storage/storage.h"

#include <stdlib.h>
#include <string.h>

/* The iMUS header (with its map) always fits in the first blocks' first
 * bytes; the TFTC-C files keep it within 1 KB. */
#define TFTC_IMC_HEADER_BYTES 8192u

struct TieTftcImc {
	uint8_t* file;
	size_t file_size;
	/* MCMP blocks: where each one's decoded bytes start in the sound (plus
	 * one entry for the end), where its packed bytes are in the file, how
	 * many, and whether they are VIMA rather than stored. */
	uint32_t blocks;
	uint32_t* start;
	uint32_t* packed_at;
	uint32_t* packed_size;
	uint8_t* vima;
	uint8_t* block; /* decoded bytes of block `cached` */
	int64_t cached;
	/* The sound, in decoded-stream byte offsets. */
	int rate;
	int channels;
	uint32_t data_begin; /* first PCM byte */
	uint32_t data_end;	 /* end of the PCM (the map's STOP) */
	uint32_t loop_from;	 /* the loop jump's position; 0 when none */
	uint32_t loop_to;	 /* where it jumps back to */
	uint32_t pos;
	bool looping;
};

static uint32_t TieTftcImc_Be16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }

static uint32_t TieTftcImc_Be32(const uint8_t* p) {
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint8_t* TieTftcImc_ReadFile(const char* path, size_t* size) {
	TieFile* file = TieStorage_Open(TIE_FILE_ROOT_REMASTERED, path, "rb");
	if (!file)
		return NULL;
	const int32_t length = TieStorage_FileLength(file);
	uint8_t* data = length > 0 ? malloc((size_t)length) : NULL;
	if (data && TieStorage_Read(data, 1, (size_t)length, file) != (size_t)length) {
		free(data);
		data = NULL;
	}
	TieStorage_Close(file);
	*size = data ? (size_t)length : 0;
	return data;
}

/* The MCMP table: per block a codec index and the decoded and packed sizes,
 * then the codec names, then the packed blocks. */
static bool TieTftcImc_ReadTable(TieTftcImc* imc) {
	const uint8_t* file = imc->file;
	if (imc->file_size < 8 || memcmp(file, "MCMP", 4) != 0)
		return false;
	imc->blocks = TieTftcImc_Be16(file + 4);
	const size_t names_at = 6 + 9 * (size_t)imc->blocks;
	if (!imc->blocks || names_at + 2 > imc->file_size)
		return false;
	const size_t names_size = TieTftcImc_Be16(file + names_at);
	const char* names = (const char*)file + names_at + 2;
	if (names_at + 2 + names_size > imc->file_size)
		return false;
	imc->start = malloc((imc->blocks + 1) * sizeof *imc->start);
	imc->packed_at = malloc(imc->blocks * sizeof *imc->packed_at);
	imc->packed_size = malloc(imc->blocks * sizeof *imc->packed_size);
	imc->vima = malloc(imc->blocks);
	if (!imc->start || !imc->packed_at || !imc->packed_size || !imc->vima)
		return false;
	size_t at = names_at + 2 + names_size, decoded = 0, largest = 0;
	for (uint32_t i = 0; i < imc->blocks; i++) {
		const uint8_t* entry = file + 6 + 9 * (size_t)i;
		const uint32_t size = TieTftcImc_Be32(entry + 1), packed = TieTftcImc_Be32(entry + 5);
		if (at + packed > imc->file_size || decoded + size > UINT32_MAX)
			return false;
		const char* codec = names;
		/* memchr, not strnlen: strnlen is POSIX, hidden by glibc under -std=c11. */
		for (uint32_t n = entry[0]; n && codec < names + names_size; n--) {
			const char* end = memchr(codec, '\0', (size_t)(names + names_size - codec));
			codec = end ? end + 1 : names + names_size;
		}
		imc->vima[i] = codec + 4 <= names + names_size && memcmp(codec, "VIMA", 4) == 0;
		imc->start[i] = (uint32_t)decoded;
		imc->packed_at[i] = (uint32_t)at;
		imc->packed_size[i] = packed;
		decoded += size;
		largest = size > largest ? size : largest;
		at += packed;
	}
	imc->start[imc->blocks] = (uint32_t)decoded;
	imc->block = malloc(largest ? largest : 1);
	imc->cached = -1;
	return imc->block != NULL;
}

/* Makes the block holding decoded byte `offset` the cached one. */
static bool TieTftcImc_Load(TieTftcImc* imc, uint32_t offset) {
	if (offset >= imc->start[imc->blocks])
		return false;
	if (imc->cached >= 0 && offset >= imc->start[imc->cached] && offset < imc->start[imc->cached + 1])
		return true;
	uint32_t lo = 0, hi = imc->blocks;
	while (hi - lo > 1) {
		const uint32_t mid = (lo + hi) / 2;
		if (imc->start[mid] <= offset)
			lo = mid;
		else
			hi = mid;
	}
	const size_t size = imc->start[lo + 1] - imc->start[lo];
	const uint8_t* packed = imc->file + imc->packed_at[lo];
	if (imc->vima[lo]) {
		if (!TieVima_DecodeBlock((int16_t*)imc->block, packed, imc->packed_size[lo], size))
			return false;
	} else {
		if (imc->packed_size[lo] < size)
			memset(imc->block, 0, size);
		memcpy(imc->block, packed, imc->packed_size[lo] < size ? imc->packed_size[lo] : size);
	}
	imc->cached = lo;
	return true;
}

/* Reads the iMUS header from the start of the decoded sound: the format,
 * the map's loop jump and end, and where the PCM starts. */
static bool TieTftcImc_ReadHeader(TieTftcImc* imc) {
	uint8_t header[TFTC_IMC_HEADER_BYTES];
	const uint32_t total = imc->start[imc->blocks];
	const uint32_t n = total < sizeof header ? total : (uint32_t)sizeof header;
	for (uint32_t i = 0; i < n;) {
		if (!TieTftcImc_Load(imc, i))
			return false;
		const uint32_t block_end = imc->start[imc->cached + 1];
		const uint32_t count = (block_end < n ? block_end : n) - i;
		memcpy(header + i, imc->block + (i - imc->start[imc->cached]), count);
		i += count;
	}
	if (n < 16 || memcmp(header, "iMUS", 4) != 0 || memcmp(header + 8, "MAP ", 4) != 0)
		return false;
	const uint32_t map_size = TieTftcImc_Be32(header + 12);
	const uint32_t map_end = 16 + map_size;
	if (map_end + 8 > n || memcmp(header + map_end, "DATA", 4) != 0)
		return false;
	imc->data_begin = map_end + 8;
	imc->data_end = imc->data_begin + TieTftcImc_Be32(header + map_end + 4);
	int bits = 0;
	for (uint32_t at = 16; at + 8 <= map_end;) {
		const uint8_t* entry = header + at;
		const uint32_t size = TieTftcImc_Be32(entry + 4);
		const uint8_t* body = entry + 8;
		if (at + 8 + size > map_end)
			break;
		if (memcmp(entry, "FRMT", 4) == 0 && size >= 20) {
			bits = (int)TieTftcImc_Be32(body + 8);
			imc->rate = (int)TieTftcImc_Be32(body + 12);
			imc->channels = (int)TieTftcImc_Be32(body + 16);
		} else if (memcmp(entry, "JUMP", 4) == 0 && size >= 16) {
			/* Hook 0 is the piece's own loop; other hooks are alternative
			 * entry points the XWA music script uses, not needed here. */
			const uint32_t from = TieTftcImc_Be32(body), to = TieTftcImc_Be32(body + 4);
			if (TieTftcImc_Be32(body + 8) == 0 && to < from && from > imc->loop_from) {
				imc->loop_from = from;
				imc->loop_to = to;
			}
		} else if (memcmp(entry, "STOP", 4) == 0 && size >= 4) {
			const uint32_t stop = TieTftcImc_Be32(body);
			if (stop > imc->data_begin && stop < imc->data_end)
				imc->data_end = stop;
		}
		at += 8 + size;
	}
	if (imc->data_end > total)
		imc->data_end = total;
	if (bits != 16 || imc->channels < 1 || imc->channels > 2 || imc->rate <= 0 || imc->data_end <= imc->data_begin)
		return false;
	const uint32_t frame = 2u * (uint32_t)imc->channels;
	if (imc->loop_from && (imc->loop_to < imc->data_begin || imc->loop_from > imc->data_end ||
						   (imc->loop_from - imc->data_begin) % frame || (imc->loop_to - imc->data_begin) % frame))
		imc->loop_from = 0;
	imc->data_end -= (imc->data_end - imc->data_begin) % frame;
	imc->pos = imc->data_begin;
	return true;
}

TieTftcImc* TieTftcImc_Open(const char* path) {
	TieTftcImc* imc = calloc(1, sizeof *imc);
	if (!imc)
		return NULL;
	imc->looping = true;
	imc->file = TieTftcImc_ReadFile(path, &imc->file_size);
	if (!imc->file || !TieTftcImc_ReadTable(imc) || !TieTftcImc_ReadHeader(imc)) {
		Aeron_LogWarn("tie.music", "TFTC music: cannot play %s", path);
		TieTftcImc_Close(imc);
		return NULL;
	}
	return imc;
}

int TieTftcImc_Rate(const TieTftcImc* imc) { return imc->rate; }

void TieTftcImc_SetLooping(TieTftcImc* imc, bool looping) { imc->looping = looping; }

size_t TieTftcImc_Read(TieTftcImc* imc, int16_t* pcm, size_t max_frames) {
	const uint32_t frame = 2u * (uint32_t)imc->channels;
	size_t n = 0;
	while (n < max_frames) {
		if (imc->looping && imc->loop_from && imc->pos >= imc->loop_from)
			imc->pos = imc->loop_to;
		else if (imc->looping && !imc->loop_from && imc->pos >= imc->data_end)
			imc->pos = imc->data_begin;
		if (imc->pos >= imc->data_end || !TieTftcImc_Load(imc, imc->pos))
			break;
		/* Up to the end of the cached block, the loop jump or the end. */
		uint32_t stop = imc->start[imc->cached + 1];
		if (imc->looping && imc->loop_from && imc->loop_from < stop)
			stop = imc->loop_from;
		if (imc->data_end < stop)
			stop = imc->data_end;
		/* A frame split across two blocks is read a byte at a time below. */
		size_t frames = (stop - imc->pos) / frame;
		if (frames > max_frames - n)
			frames = max_frames - n;
		if (!frames) {
			uint8_t bytes[4];
			for (uint32_t i = 0; i < frame; i++) {
				if (!TieTftcImc_Load(imc, imc->pos + i))
					return n;
				bytes[i] = imc->block[imc->pos + i - imc->start[imc->cached]];
			}
			const int16_t left = (int16_t)(uint16_t)(bytes[0] | bytes[1] << 8);
			pcm[2 * n] = left;
			pcm[2 * n + 1] = imc->channels == 2 ? (int16_t)(uint16_t)(bytes[2] | bytes[3] << 8) : left;
			imc->pos += frame;
			++n;
			continue;
		}
		const uint8_t* src = imc->block + (imc->pos - imc->start[imc->cached]);
		for (size_t i = 0; i < frames; i++, src += frame) {
			const int16_t left = (int16_t)(uint16_t)(src[0] | src[1] << 8);
			pcm[2 * (n + i)] = left;
			pcm[2 * (n + i) + 1] = imc->channels == 2 ? (int16_t)(uint16_t)(src[2] | src[3] << 8) : left;
		}
		n += frames;
		imc->pos += (uint32_t)(frames * frame);
	}
	return n;
}

void TieTftcImc_Close(TieTftcImc* imc) {
	if (!imc)
		return;
	free(imc->file);
	free(imc->start);
	free(imc->packed_at);
	free(imc->packed_size);
	free(imc->vima);
	free(imc->block);
	free(imc);
}
