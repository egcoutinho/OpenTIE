#ifndef TIE_APP_REMASTERED_IMPORT_MAP_ICONS_H
#define TIE_APP_REMASTERED_IMPORT_MAP_ICONS_H

/*
 * Imports the icons of the ships on TFTC-C's briefing map, which the maps of
 * the game draw in Remastered mode:
 *
 *     icons.rgba   all of them in one picture, premultiplied, 4 bytes a pixel
 *     icons.tsv    "<width> <height>" of the picture, then a line for each
 *                  icon: "<side> <species> <x> <y> <width> <height>"
 *
 * TFTC-C has a sheet for each side, with every icon in the side's color on an
 * opaque black background, and SHIPLIST.TXT says where each species is.
 */

#include <stddef.h>

/* The sheets, in the order of the sides in icons.tsv. */
typedef enum MapIconSide {
	MAP_ICON_GREEN,
	MAP_ICON_RED,
	MAP_ICON_BLUE,
	MAP_ICON_PURPLE,
	MAP_ICON_YELLOW,
	MAP_ICON_SIDES,
} MapIconSide;

/* Makes the two files in `dir`, which exists, from the TFTC-C folder `source`.
 * Returns the number of icons, or 0 with the reason in `error`; the maps then
 * keep the original icons. */
int MapIcons_Import(const char* source, const char* dir, char* error, size_t cap);

#endif
