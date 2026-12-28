#ifndef TIE_APP_REMASTERED_IMPORT_LFD_ART_H
#define TIE_APP_REMASTERED_IMPORT_LFD_ART_H

/* Reads the 2D art of the original game from its LucasArts resource files (RESOURCE, *.LFD). */

#include "imgbake/palette.h"
#include "tie_formats/lfd.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The largest side of a picture. */
#define LFD_ART_MAX_SIDE 2048

/* A resource file, in memory. */
typedef struct LfdArchive {
	uint8_t* data;
	TieLfdIndex index;
} LfdArchive;

/* One of its resources; `data` is NULL when the file doesn't have it. */
typedef struct LfdResource {
	const uint8_t* data;
	size_t size;
} LfdResource;

/* A picture: palette colors, or -1 where it has no pixel. An empty one has no `colors`, which the caller frees. */
typedef struct LfdPicture {
	int left, top, width, height;
	int16_t* colors;
} LfdPicture;

/* Reads the file `rel` of the installation in `game`, such as RESOURCE/TALK.LFD. Returns false with the reason in
 * `error`. Close it in both cases. */
bool LfdArt_Open(LfdArchive* archive, const char* game, const char* rel, char* error, size_t cap);
void LfdArt_Close(LfdArchive* archive);

/* Finds the resource `name`, in any case, of the type `type`, a TIE_FOURCC. */
LfdResource LfdArt_Find(const LfdArchive* archive, uint32_t type, const char* name);

/* Sets the colors of the palette `name` (PLTT) over the ones that `palette` has. */
bool LfdArt_OverlayPalette(Palette* palette, const LfdArchive* archive, const char* name);

/* Decodes a picture (DELT). When this fails, `colors` can still be set. */
bool LfdArt_DecodePicture(LfdPicture* picture, LfdResource from);

/* Decodes the pictures of a moving part (ANIM) into `pictures`, which has room for `cap`. When this fails, the ones
 * before `*count` + 1 can still have `colors`. */
bool LfdArt_DecodePart(LfdPicture* pictures, int cap, int* count, LfdResource from);

#endif
