#include "tie_app/remastered_import/map_icons.h"

#include "aeron/log.h"
#include "util.h"
#include "xwau_config.h"
#include "xwau_dat.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
	PATH_CAP = 1100,
	SPECIES_LAST = 87, /* the last species of TIE Fighter that a map can show */
	LIST_SIDE = 725, /* the sheet's side in the units of SHIPLIST.TXT */
	SHRINK = 2, /* an icon is still larger than the maps draw it on a 4K screen */
	SPACING = 8, /* between the icons, so that they don't touch in the smaller mip levels */
	ATLAS_WIDTH = 2048,
	DARK = 14, /* the background's brightest pixel; the pictures were compressed */
	HOLE_MIN = 400, /* a smaller dark area inside an icon is part of its drawing */
};

static const struct {
	const char* file;
	float gain; /* the sheets are for a brighter map, so the icons look dull on the game's black one */
} kSheets[MAP_ICON_SIDES] = {
	[MAP_ICON_GREEN] = { "Frontres/MAPICONS/LGRN_4_HD.dat", 1.5f },
	[MAP_ICON_RED] = { "Frontres/MAPICONS/LRED_4_HD.dat", 1.35f },
	[MAP_ICON_BLUE] = { "Frontres/MAPICONS/LBLU_4_HD.dat", 1.5f },
	[MAP_ICON_PURPLE] = { "Frontres/MAPICONS/LPRP_4_HD.dat", 1.5f },
	[MAP_ICON_YELLOW] = { "Frontres/MAPICONS/LYEL_4_HD.dat", 1.5f },
};

/* The species that TFTC-C has no icon for, or uses for another ship, and the one whose icon they get. No mission of the
 * original game puts them on a map. */
static const struct {
	int species, like;
} kStandIns[] = {
	{ 73, 72 }, { 74, 72 }, /* satellites; TFTC-C has a shipyard and a frigate there */
	{ 79, 77 },             /* a mine */
	{ 82, 81 },             /* a probe */
};

typedef struct Rect {
	int x, y, width, height;
} Rect;

typedef struct Icon {
	Rect at;         /* in the atlas; empty when there is no such icon */
	uint8_t* pixels; /* premultiplied */
} Icon;

static float ToLinear(float c) { return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); }
static float ToSrgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f; }

/* Reads where each species is on a sheet: the last four numbers of its line, "!SPECIES_<n>!<name>,<class>,...,<left>,
 * <top>,<right>,<bottom>". Returns how many species have a place. */
static int ReadPlaces(const char* source, Rect places[SPECIES_LAST + 1]) {
	char path[PATH_CAP];
	size_t size = 0;
	char* text = Xwau_FindFile(source, "SHIPLIST.TXT", path, sizeof path) ? ReadWholeFile(path, &size) : NULL;
	int found = 0;
	for (char* line = text; line && *line;) {
		char* next = strchr(line, '\n');
		if (next)
			*next++ = '\0';
		int species = 0, edges[4], count = 0;
		if (sscanf(line, "!SPECIES_%d!", &species) == 1 && species >= 1 && species <= SPECIES_LAST) {
			char* end = line + strlen(line);
			while (count < 4 && end > line) {
				while (end > line && end[-1] != ',')
					--end;
				if (end == line || sscanf(end, "%d", &edges[3 - count]) != 1)
					break;
				*--end = '\0';
				++count;
			}
			const Rect at = count == 4 ? (Rect) { edges[0], edges[1], edges[2] - edges[0], edges[3] - edges[1] }
									   : (Rect) { 0 };
			if (at.x >= 0 && at.y >= 0 && at.width > 0 && at.height > 0 && at.x + at.width <= LIST_SIDE &&
				at.y + at.height <= LIST_SIDE) {
				places[species] = at;
				++found;
			}
		}
		line = next;
	}
	free(text);
	for (size_t i = 0; i < sizeof kStandIns / sizeof kStandIns[0]; ++i)
		places[kStandIns[i].species] = places[kStandIns[i].like];
	return found;
}

static bool IsDark(const uint8_t* pixel) { return pixel[0] < DARK && pixel[1] < DARK && pixel[2] < DARK; }

/* Makes the background of a part of the sheet transparent: the dark areas that touch its edges, and the large ones that
 * the icon surrounds. `stack` has room for a number for each pixel. */
static void ClearBackground(uint8_t* rgba, int width, int height, int* stack) {
	const int pixels = width * height;
	for (int i = 0; i < pixels; ++i)
		rgba[4 * i + 3] = IsDark(rgba + 4 * i) ? 1 : 255; /* 1: dark, not looked at yet */
	for (int start = 0; start < pixels; ++start) {
		if (rgba[4 * start + 3] != 1)
			continue;
		/* The whole area stays in `stack`: `done` of it had its neighbors added. */
		int count = 0;
		bool edge = false;
		stack[count++] = start;
		rgba[4 * start + 3] = 0;
		for (int done = 0; done < count; ++done) {
			const int at = stack[done], x = at % width, y = at / width;
			edge |= x == 0 || y == 0 || x == width - 1 || y == height - 1;
			const int next[4] = { x > 0 ? at - 1 : -1, x < width - 1 ? at + 1 : -1, y > 0 ? at - width : -1,
								  y < height - 1 ? at + width : -1 };
			for (int k = 0; k < 4; ++k) {
				if (next[k] >= 0 && rgba[4 * next[k] + 3] == 1) {
					rgba[4 * next[k] + 3] = 0;
					stack[count++] = next[k];
				}
			}
		}
		for (int i = 0; !edge && count < HOLE_MIN && i < count; ++i)
			rgba[4 * stack[i] + 3] = 255;
	}
}

/* Cuts an icon out of the sheet at 1 / SHRINK of its size, premultiplied. The averages are made in linear light, which
 * `light` has for each value of the sheet. */
static uint8_t* CutIcon(const XwauDatImage* sheet, Rect from, const float light[256], int width, int height) {
	uint8_t* part = malloc((size_t)from.width * from.height * 4);
	int* stack = malloc((size_t)from.width * from.height * sizeof *stack);
	uint8_t* icon = malloc((size_t)width * height * 4);
	if (part && stack && icon) {
		for (int y = 0; y < from.height; ++y)
			memcpy(part + 4 * (size_t)y * from.width,
				   sheet->rgba + 4 * ((size_t)(from.y + y) * sheet->width + from.x), 4 * (size_t)from.width);
		ClearBackground(part, from.width, from.height, stack);
		for (int y = 0; y < height; ++y) {
			for (int x = 0; x < width; ++x) {
				float sum[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
				for (int k = 0; k < SHRINK * SHRINK; ++k) {
					const int px = x * SHRINK + k % SHRINK, py = y * SHRINK + k / SHRINK;
					const uint8_t* pixel = part + 4 * ((size_t)py * from.width + px);
					const float alpha = (float)pixel[3] / 255.0f;
					for (int c = 0; c < 3; ++c)
						sum[c] += alpha * light[pixel[c]];
					sum[3] += alpha;
				}
				uint8_t* out = icon + 4 * ((size_t)y * width + x);
				for (int c = 0; c < 3; ++c)
					out[c] = (uint8_t)(ToSrgb(sum[c] / (SHRINK * SHRINK)) * 255.0f + 0.5f);
				out[3] = (uint8_t)(sum[3] / (SHRINK * SHRINK) * 255.0f + 0.5f);
			}
		}
	} else {
		free(icon);
		icon = NULL;
	}
	free(stack);
	free(part);
	return icon;
}

/* Cuts the icons of a side. Returns how many, or 0 with the reason in `error`. */
static int CutSheet(const char* source, MapIconSide side, const Rect places[SPECIES_LAST + 1],
					Icon icons[SPECIES_LAST + 1], char* error, size_t cap) {
	char path[PATH_CAP];
	XwauDatImage sheet;
	if (!Xwau_FindFile(source, kSheets[side].file, path, sizeof path)) {
		snprintf(error, cap, "TFTC-C has no %s", kSheets[side].file);
		return 0;
	}
	if (!XwauDat_LoadImage(path, 0, 0, &sheet, error, cap))
		return 0;
	int count = 0;
	const int scale = (int)sheet.width / LIST_SIDE;
	if (scale < SHRINK || sheet.width != sheet.height || sheet.width % LIST_SIDE != 0) {
		snprintf(error, cap, "%s is %u x %u pixels, not a multiple of %d", kSheets[side].file, sheet.width, sheet.height,
				 LIST_SIDE);
	} else {
		float light[256];
		for (int i = 0; i < 256; ++i)
			light[i] = ToLinear(fminf((float)i / 255.0f * kSheets[side].gain, 1.0f));
		for (int species = 1; species <= SPECIES_LAST; ++species) {
			const Rect place = places[species];
			const Rect from = { place.x * scale, place.y * scale, place.width * scale, place.height * scale };
			Icon* icon = &icons[species];
			if (from.width < SHRINK || from.height < SHRINK)
				continue;
			icon->at.width = from.width / SHRINK;
			icon->at.height = from.height / SHRINK;
			if (icon->at.width > ATLAS_WIDTH - 2 * SPACING) {
				Aeron_LogWarn("tie.remastered", "%s: the map icon of species %d is %d pixels wide, more than the %d that fit; "
							  "it is left out", kSheets[side].file, species, icon->at.width, ATLAS_WIDTH - 2 * SPACING);
				icon->at = (Rect) { 0 };
				continue;
			}
			icon->pixels = CutIcon(&sheet, from, light, icon->at.width, icon->at.height);
			if (icon->pixels)
				++count;
			else
				icon->at = (Rect) { 0 };
		}
	}
	XwauDat_FreeImage(&sheet);
	return count;
}

/* Gives each icon its place in the atlas, in rows from left to right, and returns the atlas's height. */
static int PlaceIcons(Icon icons[MAP_ICON_SIDES][SPECIES_LAST + 1]) {
	int x = SPACING, y = SPACING, row = 0;
	for (int side = 0; side < MAP_ICON_SIDES; ++side) {
		for (int species = 1; species <= SPECIES_LAST; ++species) {
			Rect* at = &icons[side][species].at;
			if (x + at->width + SPACING > ATLAS_WIDTH) {
				x = SPACING;
				y += row + SPACING;
				row = 0;
			}
			at->x = x;
			at->y = y;
			x += at->width + SPACING;
			row = at->height > row ? at->height : row;
		}
	}
	const int height = y + row + SPACING;
	return (height + SPACING - 1) / SPACING * SPACING;
}

static bool WriteIcons(const char* dir, Icon icons[MAP_ICON_SIDES][SPECIES_LAST + 1]) {
	const int height = PlaceIcons(icons);
	const size_t size = (size_t)ATLAS_WIDTH * height * 4;
	uint8_t* atlas = calloc(1, size);
	char path[PATH_CAP];
	TextBuffer list = { 0 };
	TextAppend(&list, "%d %d\n", ATLAS_WIDTH, height);
	for (int side = 0; atlas && side < MAP_ICON_SIDES; ++side) {
		for (int species = 1; species <= SPECIES_LAST; ++species) {
			const Icon* icon = &icons[side][species];
			const Rect at = icon->at;
			if (!icon->pixels)
				continue;
			for (int y = 0; y < at.height; ++y)
				memcpy(atlas + 4 * ((size_t)(at.y + y) * ATLAS_WIDTH + at.x), icon->pixels + 4 * (size_t)y * at.width,
					   4 * (size_t)at.width);
			TextAppend(&list, "%d %d %d %d %d %d\n", side, species, at.x, at.y, at.width, at.height);
		}
	}
	bool ok = atlas && list.text && snprintf(path, sizeof path, "%s/icons.rgba", dir) < (int)sizeof path &&
			  WriteWholeFile(path, atlas, size);
	/* The list goes last: without it the game doesn't look for the picture. */
	ok = ok && snprintf(path, sizeof path, "%s/icons.tsv", dir) < (int)sizeof path &&
		 WriteWholeFile(path, list.text, list.length);
	free(list.text);
	free(atlas);
	return ok;
}

int MapIcons_Import(const char* source, const char* dir, char* error, size_t cap) {
	Rect places[SPECIES_LAST + 1] = { 0 };
	Icon icons[MAP_ICON_SIDES][SPECIES_LAST + 1] = { 0 };
	int count = 0, made = 1;
	if (ReadPlaces(source, places) == 0) {
		snprintf(error, cap, "TFTC-C has no SHIPLIST.TXT with the places of the icons");
		return 0;
	}
	for (int side = 0; made && side < MAP_ICON_SIDES; ++side) {
		made = CutSheet(source, (MapIconSide)side, places, icons[side], error, cap);
		count += made;
	}
	if (made && !WriteIcons(dir, icons)) {
		snprintf(error, cap, "could not write into %s", dir);
		made = 0;
	}
	for (int side = 0; side < MAP_ICON_SIDES; ++side)
		for (int species = 0; species <= SPECIES_LAST; ++species)
			free(icons[side][species].pixels);
	return made ? count : 0;
}
