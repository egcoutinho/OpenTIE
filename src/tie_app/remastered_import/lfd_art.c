#include "tie_app/remastered_import/lfd_art.h"

#include "util.h"
#include "xwau_config.h"

#include <aeron/byte_order.h>

#include <SDL3/SDL_stdinc.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { LFD_ART_PATH_CAP = 1100 };

bool LfdArt_Open(LfdArchive* archive, const char* game, const char* rel, char* error, size_t cap) {
	char path[LFD_ART_PATH_CAP];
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

void LfdArt_Close(LfdArchive* archive) {
	TieLfdIndex_Free(&archive->index);
	free(archive->data);
}

LfdResource LfdArt_Find(const LfdArchive* archive, uint32_t type, const char* name) {
	for (uint32_t i = 0; i < archive->index.count; ++i) {
		const TieLfdEntry* entry = &archive->index.entries[i];
		if (entry->type == type && SDL_strcasecmp(entry->name, name) == 0)
			return (LfdResource) { archive->data + entry->payload_offset, entry->size };
	}
	return (LfdResource) { NULL, 0 };
}

bool LfdArt_OverlayPalette(Palette* palette, const LfdArchive* archive, const char* name) {
	const LfdResource colors = LfdArt_Find(archive, TIE_FOURCC('P', 'L', 'T', 'T'), name);
	return colors.data && palette_overlay(palette, colors.data, (uint32_t)colors.size);
}

/* Its rectangle comes first, then runs of pixels, each with its length, its place and its colors. The lowest bit
 * of the length says that the colors are packed: a repeated color, or some colors as they are. */
bool LfdArt_DecodePicture(LfdPicture* picture, LfdResource from) {
	const uint8_t* at = from.data;
	const uint8_t* end = at + from.size;
	*picture = (LfdPicture) { 0 };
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
	if (width < 1 || height < 1 || width > LFD_ART_MAX_SIDE || height > LFD_ART_MAX_SIDE)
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

/* Their count comes first, then each one with its size. */
bool LfdArt_DecodePart(LfdPicture* pictures, int cap, int* count, LfdResource from) {
	*count = 0;
	if (from.size < 2 || Aeron_ReadU16Le(from.data) < 1 || Aeron_ReadU16Le(from.data) > cap)
		return false;
	size_t at = 2;
	for (int i = 0, total = Aeron_ReadU16Le(from.data); i < total; ++i) {
		if (from.size - at < 4)
			return false;
		const size_t size = Aeron_ReadU32Le(from.data + at);
		at += 4;
		if (size > from.size - at || (size && !LfdArt_DecodePicture(&pictures[i], (LfdResource) { from.data + at, size })))
			return false;
		at += size;
		*count = i + 1;
	}
	return true;
}
