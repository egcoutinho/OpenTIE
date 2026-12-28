#ifndef TIE_APP_REMASTERED_IMPORT_PICTURE_RESTORE_H
#define TIE_APP_REMASTERED_IMPORT_PICTURE_RESTORE_H

/*
 * Restores the pictures of the cutscenes at SCREEN_UPSCALE times their size:
 * the pieces that the films move, which can have transparent parts, and the
 * whole frames of the video scenes. It runs the network on the GPU, or on the
 * CPU for what the GPU can't do.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The threads that can restore pictures at the same time. */
#define PICTURE_RESTORE_THREADS 8

typedef struct PictureRestorer PictureRestorer;

/* Returns NULL with the reason in `error` when neither the GPU nor the CPU can
 * use the network in `weights`. */
PictureRestorer* PictureRestorer_Open(const char* weights, char* error, size_t cap);
void PictureRestorer_Close(PictureRestorer* restorer);

/* The pixels on each side of a piece that the network gets to see. */
#define PICTURE_MARGIN 16

/* What each pixel in and around a piece is. */
typedef enum PicturePart {
	PICTURE_UNKNOWN, /* without a color */
	PICTURE_BESIDE,  /* not of the piece, but the network should see its color */
	PICTURE_TOUCHED, /* the same, of a neighbor that is always there and ends where the piece starts */
	PICTURE_OVERLAP, /* of a neighbor, and the piece goes on over it */
	PICTURE_OWN,
} PicturePart;

typedef struct PictureSource {
	int width, height;    /* without the margin */
	const uint8_t* rgb;   /* 3 bytes for each pixel, with PICTURE_MARGIN pixels on each side */
	const uint8_t* parts; /* a PicturePart for each of them */
} PictureSource;

/* Restores a piece into a KTX2 file, with smooth edges. `thread` is below
 * PICTURE_RESTORE_THREADS, and different for each thread. */
bool PictureRestorer_Piece(PictureRestorer* restorer, int thread, const PictureSource* source, const char* path);

/* Restores a whole frame into a JPEG file. */
bool PictureRestorer_Frame(PictureRestorer* restorer, int thread, const uint8_t* rgb, int width, int height,
						   const char* path);

#endif
