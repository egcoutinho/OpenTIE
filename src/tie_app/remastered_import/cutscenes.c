#include "tie_app/remastered_import/cutscenes.h"

#include "bc7_codec.h"
#include "srgb8.h"
#include "tool_threads.h"
#include "util.h"
#include "xwau_config.h"

#include "tie/drawstrm.h"
#include "tie_app/remastered_import/film_script.h"
#include "tie_app/remastered_import/lfd_art.h"
#include "tie_app/remastered_import/picture_restore.h"

#include <aeron/byte_order.h>
#include <aeron/log.h>

#include <SDL3/SDL_stdinc.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
	SCREEN_WIDTH = 320,
	SCREEN_HEIGHT = 200,
	SCREEN_PIXELS = SCREEN_WIDTH * SCREEN_HEIGHT,
	PATH_CAP = 1100,
	MAX_STATES = 256,
	/* What tie/play1.c does with an actor, by its first variable. */
	EFFECT_GLOW = 15,
	EFFECT_VIDEO = 123,
	EFFECT_MEDAL = 1, /* in the scene of the tattoo, the game chooses the picture */
};

/* The films of tie/play1.c, in the order of its tables. The game finds a film by `folder`, the name that it gives to the
 * film's file. A film can take pieces from a second file. `glow` is how far the glows of the film move the colors
 * below them. The video scenes have their frames in ASTREAM. The scenes with `lights` make some colors blink. In the ones
 * with `choices`, the game leaves out the tattoos that the player doesn't have yet. The LucasArts logo, "logo_f", isn't
 * here on purpose: it stays original. `title` is the scene with the opening's text, which has no film: the game moves its
 * pieces itself (tie/title.c). */
static const struct CutsceneFilm {
	const char* file;
	const char* name;
	const char* second;
	const char* video;
	const char* folder; /* NULL when it is `file` */
	int glow;
	bool lights;
	bool choices;
	bool opening; /* it plays before the registration screen */
	bool title;
} kFilms[] = {
	{ .file = "TITLE", .name = "title", .opening = true, .title = true },
	{ .file = "STARDEST", .name = "stard_f", .video = "OS1-V3", .opening = true },
	{ .file = "CITY", .name = "city1_f", .lights = true, .opening = true },
	{ .file = "EMPEROR", .name = "emp1_f", .opening = true },
	{ .file = "SWARM", .name = "swarma_f", .video = "SWARM", .opening = true },
	{ .file = "BRIDGE", .name = "brdg1b_f", .video = "SCENE9E", .opening = true },
	{ .file = "PLATFORM", .name = "plat_f", .opening = true },
	{ .file = "PLATFORM", .name = "chasea1f", .video = "SCENE13A", .opening = true },
	{ .file = "PLATFORM", .name = "platb2_f", .video = "SCENE12A", .opening = true },
	{ .file = "PLATFORM", .name = "chaseb_f", .opening = true },
	{ .file = "PLATFORM", .name = "chasec_f", .video = "SCENE15", .opening = true },
	{ .file = "EMPEROR", .name = "emp1b_f", .video = "EMP1B", .opening = true },
	{ .file = "EMPEROR", .name = "emp1c_f", .video = "EMP1C", .opening = true },
	{ .file = "TOTRAIN", .name = "totrn_f" },
	{ .file = "TOCOMBAT", .name = "tocmbt_f", .glow = 112 },
	{ .file = "CAPTURE", .name = "cap_f" },
	{ .file = "MEDICAL", .name = "medic_f" },
	{ .file = "FUNERAL", .name = "fun_f" },
	{ .file = "SECRET1", .name = "sec1_f" },
	{ .file = "SECRET2", .name = "sec2_f" },
	{ .file = "SECRET3", .name = "sec3_f" },
	{ .file = "SECRET3", .name = "sec4_f" },
	{ .file = "SECRET4", .name = "sec5_f" },
	{ .file = "SECRET4", .name = "sec6_f" },
	{ .file = "SECRET4", .name = "sec7_f" },
	{ .file = "SECRET5", .name = "sec8_f" },
	{ .file = "SECRET5", .name = "sec9_f" },
	{ .file = "SECRET5", .name = "sec10_f" },
	{ .file = "SECARM", .name = "secarm_f", .choices = true },
	{ .file = "SECARM2", .name = "secarm2f", .second = "SECARM", .folder = "SECARM", .choices = true },
	{ .file = "AWARDS", .name = "awards" },
	{ .file = "AWARDS", .name = "award1" },
	{ .file = "AWARDS", .name = "award2" },
	{ .file = "AWARDS", .name = "award3" },
	{ .file = "AWARDS", .name = "award4" },
	{ .file = "AWARDS", .name = "award5" },
	{ .file = "AWARDS", .name = "award6" },
	{ .file = "AWARDS", .name = "award7" },
	{ .file = "AWARDS1", .name = "award8", .second = "AWARDS" },
	{ .file = "AWARDS1", .name = "award9", .second = "AWARDS" },
	{ .file = "AWARDS1", .name = "award10", .second = "AWARDS" },
	{ .file = "AWARDS2", .name = "award11", .second = "AWARDS" },
	{ .file = "AWARDS2", .name = "award12", .second = "AWARDS" },
	{ .file = "AWARDS2", .name = "award13", .second = "AWARDS" },
	{ .file = "SHIP1", .name = "lnchftr", .second = "LAUNCH", .folder = "LAUNCH", .glow = 160 },
	{ .file = "SHIP2", .name = "lnchint", .second = "LAUNCH", .folder = "LAUNCH", .glow = 160 },
	{ .file = "SHIP3", .name = "lnchbmb", .second = "LAUNCH", .folder = "LAUNCH", .glow = 160 },
	{ .file = "SHIP4", .name = "lnchadv", .second = "LAUNCH", .folder = "LAUNCH", .glow = 160 },
	{ .file = "SHIP5", .name = "lnchstr", .second = "LAUNCH", .folder = "LAUNCH", .glow = 160 },
	{ .file = "SHIP6", .name = "lnchdlx", .second = "LAUNCH", .folder = "LAUNCH", .glow = 160 },
	{ .file = "SHIP7", .name = "lnchmsl", .second = "LAUNCH", .folder = "LAUNCH", .glow = 160 },
	{ .file = "SCENE2", .name = "newtour" },
	{ .file = "SCENE2", .name = "landsd" },
	{ .file = "SECRET", .name = "hall1_f" },
	{ .file = "SECRET", .name = "hall2_f" },
	{ .file = "SECRET", .name = "hall3_f" },
	{ .file = "SCENE1", .name = "scene1_f" },
	{ .file = "SCENE2", .name = "scene2_f" },
	{ .file = "SCENE3", .name = "scene3_f", .second = "BRIDGE" },
	{ .file = "SCENE4", .name = "scene4a" },
	{ .file = "SCENE4", .name = "scene4b" },
	{ .file = "SCENE5", .name = "scene5_f" },
	{ .file = "SCENE6", .name = "scene6_f" },
	{ .file = "EMPEROR", .name = "scene7_f" },
	{ .file = "SCENE8", .name = "battle8a" },
	{ .file = "SCENE8", .name = "battle8b" },
	{ .file = "SCENE8", .name = "battle8c" },
	{ .file = "SCENE8", .name = "battle8d" },
	{ .file = "SCENE9", .name = "scene9_f", .second = "SCENE2" },
	{ .file = "SCENE9", .name = "scene9b", .second = "BRIDGE" },
	{ .file = "SCENE10", .name = "scene10a", .second = "EMPEROR" },
	{ .file = "SCENE10", .name = "scene10b", .second = "EMPEROR" },
	{ .file = "SCENE11", .name = "shot1" },
	{ .file = "SCENE11", .name = "shot2", .video = "SHOT2" },
	{ .file = "SCENE11", .name = "shot3", .video = "SHOT3" },
	{ .file = "SCENE11", .name = "shot4" },
	{ .file = "SCENE12", .name = "scene12" },
	{ .file = "SCENE13", .name = "s1_v3", .video = "S1_V3" },
	{ .file = "SCENE13", .name = "s2-v2", .video = "S2-V2" },
	{ .file = "SCENE13", .name = "s3-v10", .video = "S3-V10" },
	{ .file = "SCENE13", .name = "scene13d", .second = "SCENE10" },
	{ .file = "CITY", .name = "sec_f", .lights = true },
	{ .file = "EMPEROR", .name = "seca_f" },
	{ .file = "EMPEROR", .name = "secb_f" },
	{ .file = "EMPEROR", .name = "secc_f" },
	{ .file = "SCENE10", .name = "secd_f", .second = "EMPEROR" },
	{ .file = "SCENE10", .name = "sece_f", .second = "EMPEROR" },
};
enum { FILMS = sizeof kFilms / sizeof kFilms[0], MAX_ARCHIVES = 64 };

/* A face whose eyes and mouth are two pieces, the mouth right below the eyes. Not all of its pictures go on from one piece
 * to the other: the original has a straight cut there, which its large pixels hide. Near the cut, the pictures of both
 * turn little by little into their first ones, which go on from each other. */
static const struct {
	const char* file;
	const char* pieces[2]; /* the eyes and the mouth */
	int apart;             /* how much farther to the right the film puts the eyes */
	int rows[2];           /* how many rows of each piece change */
} kFaces[] = {
	{ "EMPEROR", { "empeyes", "emptalk4" }, 8, { 6, 10 } },
	{ "SCENE12", { "empeyes", "emptalk4" }, 9, { 6, 10 } },
};

/* A piece of the art: one picture (DELT), or the ones of something that moves (ANIM). */
typedef struct Piece {
	int archive;
	uint32_t type;
	char name[9];
	int states;
	LfdPicture* pictures; /* `states` of them */
	uint32_t uses[256];   /* how many pixels have each color */
} Piece;

/* A piece with the colors that it shows with. */
typedef struct Look {
	int piece;
	FilmPalette colors;
	int* pictures; /* for each state, its place in Import's pictures, or -1 when no film shows it */
	char name[64]; /* its file or folder, from the folder of the screens and without the extension */
} Look;

/* A pixel in or around a piece: what shows there, instead of the piece, while the piece does. */
typedef struct AroundPixel {
	uint8_t rgb[3];
	uint8_t kind;      /* an AroundKind */
	uint16_t neighbor; /* tells which piece draws it, and where that one is from this one; odd when it is over this one.
						* In the piece's own pixels, it tells what is behind the piece. */
} AroundPixel;

typedef enum AroundKind {
	AROUND_UNSEEN,  /* never on the screen */
	AROUND_VARIES,  /* different things, or the piece itself */
	AROUND_MOVES,   /* the same color, but not always of the same neighbor */
	AROUND_CHANGES, /* the neighbor stays at its place, and its picture or its colors change */
	AROUND_STAYS,
} AroundKind;

/* A file to make: a state of a look, or a picture of its own, which has its `rgb` and either is a whole frame of a video
 * or has the shape of a piece. */
typedef struct Picture {
	int look; /* -1 for a picture of its own */
	int piece, state; /* the shape; a video's frame has no piece (-1) */
	uint8_t* colors; /* the palette colors of a picture of its own, and its palette */
	FilmPalette palette;
	AroundPixel* around;  /* of a state of a look, with PICTURE_MARGIN pixels on each side */
	AroundPixel* scenery; /* the same without what flies over the piece; NULL when nothing does */
	char name[80]; /* the file, from the folder of the screens */
	bool failed;
} Picture;

/* What an actor shows from a cel on. */
typedef struct Change {
	int cel;
	int look, next; /* `next` is the look that it goes to, or -1 */
	float mix;      /* how much of `next` shows over `look` */
	int glow;       /* the picture that it shows instead of a look, or -1 */
	bool hidden;
} Change;

typedef struct ActorPlan {
	Change* changes;
	int count;
} ActorPlan;

typedef struct FilmPlan {
	bool ready;    /* the original art has all that the film shows */
	int* pictures; /* the ones that it needs */
	int picture_count;
	TextBuffer manifest;
} FilmPlan;

typedef struct Import {
	const char* game;
	const char* dir;
	const ScreensProgress* progress;
	PictureRestorer* restorer;
	struct {
		char name[16];
		LfdArchive file;
		bool ok;
	} archives[MAX_ARCHIVES];
	int archive_count;
	Piece* pieces;
	int piece_count;
	Look* looks;
	int look_count;
	Picture* pictures;
	int picture_count;
	FilmPlan films[FILMS];
	bool out_of_memory;
} Import;

/* ---- The original art ----------------------------------------------------- */

static int OpenArchive(Import* import, const char* name) {
	for (int i = 0; i < import->archive_count; ++i)
		if (strcmp(import->archives[i].name, name) == 0)
			return i;
	if (import->archive_count == MAX_ARCHIVES)
		return -1;
	const int index = import->archive_count++;
	char path[64], problem[PATH_CAP + 64];
	snprintf(import->archives[index].name, sizeof import->archives[index].name, "%s", name);
	snprintf(path, sizeof path, "RESOURCE/%s.LFD", name);
	import->archives[index].ok = LfdArt_Open(&import->archives[index].file, import->game, path, problem, sizeof problem);
	return index;
}

/* Finds a piece in the files of a film, and reads it the first time. Returns -1 when no file has it. */
static int FindPiece(Import* import, const int* archives, int archive_count, uint32_t type, const char* name) {
	LfdResource from = { 0 };
	int archive = -1;
	for (int i = 0; i < archive_count && !from.data; ++i) {
		archive = archives[i];
		from = LfdArt_Find(&import->archives[archive].file, type, name);
	}
	if (!from.data)
		return -1;
	for (int i = 0; i < import->piece_count; ++i) {
		const Piece* piece = &import->pieces[i];
		if (piece->archive == archive && piece->type == type && strcmp(piece->name, name) == 0)
			return i;
	}
	Piece* piece = ARRAY_PUSH(import->pieces, import->piece_count);
	if (!piece) {
		import->out_of_memory = true;
		return -1;
	}
	piece->archive = archive;
	piece->type = type;
	snprintf(piece->name, sizeof piece->name, "%s", name);
	const bool moves = type == TIE_FOURCC('A', 'N', 'I', 'M');
	piece->pictures = calloc(moves ? MAX_STATES : 1, sizeof *piece->pictures);
	bool ok = piece->pictures != NULL;
	piece->states = ok && !moves;
	if (ok)
		ok = moves ? LfdArt_DecodePart(piece->pictures, MAX_STATES, &piece->states, from)
				   : LfdArt_DecodePicture(piece->pictures, from);
	for (int s = 0; ok && s < piece->states; ++s) {
		const LfdPicture* picture = &piece->pictures[s];
		for (int i = 0; picture->colors && i < picture->width * picture->height; ++i)
			if (picture->colors[i] >= 0)
				++piece->uses[picture->colors[i]];
	}
	if (!ok)
		piece->states = 0; /* damaged: a film that shows it stays the original one */
	return import->piece_count - 1;
}

/* ---- Colors --------------------------------------------------------------- */

static uint8_t To8Bits(int component) { return (uint8_t)(component << 2 | component >> 4); }

static bool IsBlack(const FilmPalette* palette) {
	static const FilmPalette black;
	return memcmp(palette, &black, sizeof black) == 0;
}

static bool SameColors(const Piece* piece, const FilmPalette* a, const FilmPalette* b) {
	for (int i = 0; i < 256; ++i)
		if (piece->uses[i] && memcmp(a->rgb[i], b->rgb[i], 3) != 0)
			return false;
	return true;
}

static int FindLook(Import* import, int piece_index, const FilmPalette* colors) {
	const Piece* piece = &import->pieces[piece_index];
	for (int i = 0; i < import->look_count; ++i)
		if (import->looks[i].piece == piece_index && SameColors(piece, &import->looks[i].colors, colors))
			return i;
	Look* look = ARRAY_PUSH(import->looks, import->look_count);
	int* pictures = look ? malloc((size_t)(piece->states + 1) * sizeof *pictures) : NULL;
	if (!pictures) {
		import->out_of_memory = true;
		return -1;
	}
	for (int i = 0; i < piece->states; ++i)
		pictures[i] = -1;
	look->piece = piece_index;
	look->colors = *colors;
	look->pictures = pictures;
	char name[9];
	snprintf(name, sizeof name, "%s", piece->name);
	for (char* c = name; *c; ++c)
		if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '_'))
			*c = '_';
	snprintf(look->name, sizeof look->name, "%s/cutscenes/%s_%d", import->archives[piece->archive].name, name,
			 import->look_count);
	return import->look_count - 1;
}

/* How much of the colors `to` to draw over the colors `from` for a fade that is at `part` of its way. The game mixes the
 * numbers of the colors, and tie_remaster/scene2d their light, so this is the amount that comes closest for the colors
 * of the piece. */
static float MixAmount(const Piece* piece, const FilmPalette* from, const FilmPalette* to, float part) {
	double top = 0.0, bottom = 0.0;
	for (int i = 0; i < 256; ++i) {
		for (int c = 0; piece->uses[i] && c < 3; ++c) {
			const int a = To8Bits(from->rgb[i][c]), b = To8Bits(to->rgb[i][c]);
			const double start = srgb8_to_linear((uint8_t)a), way = srgb8_to_linear((uint8_t)b) - start;
			const double wanted = srgb8_to_linear((uint8_t)((float)a + (float)(b - a) * part + 0.5f)) - start;
			top += piece->uses[i] * wanted * way;
			bottom += piece->uses[i] * way * way;
		}
	}
	return bottom > 0.0 ? (float)(top / bottom) : 0.0f;
}

/* ---- Films ---------------------------------------------------------------- */

static int AddPicture(Import* import) {
	Picture* picture = ARRAY_PUSH(import->pictures, import->picture_count);
	if (!picture) {
		import->out_of_memory = true;
		return -1;
	}
	picture->look = picture->piece = -1;
	return import->picture_count - 1;
}

static void NeedPicture(Import* import, FilmPlan* plan, int picture) {
	for (int i = plan->picture_count - 1; i >= 0; --i)
		if (plan->pictures[i] == picture)
			return;
	int* needed = ARRAY_PUSH(plan->pictures, plan->picture_count);
	if (needed)
		*needed = picture;
	else
		import->out_of_memory = true;
}

/* Asks for a state of a look. The game doesn't draw a state without a rectangle. */
static void NeedState(Import* import, FilmPlan* plan, int look_index, int state) {
	if (look_index < 0)
		return;
	Look* look = &import->looks[look_index];
	const Piece* piece = &import->pieces[look->piece];
	if (piece->pictures[state].width < 1 || piece->pictures[state].height < 1)
		return;
	if (look->pictures[state] < 0) {
		const int index = AddPicture(import);
		if (index < 0)
			return;
		Picture* picture = &import->pictures[index];
		picture->look = look_index;
		picture->piece = look->piece;
		picture->state = state;
		if (piece->type == TIE_FOURCC('A', 'N', 'I', 'M'))
			snprintf(picture->name, sizeof picture->name, "%s/frame_%02d.ktx2", look->name, state);
		else
			snprintf(picture->name, sizeof picture->name, "%s.ktx2", look->name);
		look->pictures[state] = index;
	}
	NeedPicture(import, plan, look->pictures[state]);
}

/* Where a picture of an actor goes on the screen. */
static void PlacePicture(const Piece* piece, const FilmActor* actor, int* left, int* top) {
	const LfdPicture* picture = &piece->pictures[actor->state];
	*left = actor->x + picture->left;
	*top = actor->y + picture->top;
	if (!actor->flip_x && !actor->flip_y)
		return;
	int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
	bool any = false;
	for (int i = 0; i < piece->states; ++i) {
		const LfdPicture* other = &piece->pictures[i];
		if (other->width < 1 || other->height < 1)
			continue;
		x0 = !any || other->left < x0 ? other->left : x0;
		y0 = !any || other->top < y0 ? other->top : y0;
		x1 = !any || other->left + other->width > x1 ? other->left + other->width : x1;
		y1 = !any || other->top + other->height > y1 ? other->top + other->height : y1;
		any = true;
	}
	if (actor->flip_x)
		*left = actor->x + x0 + x1 - picture->left - picture->width;
	if (actor->flip_y)
		*top = actor->y + y0 + y1 - picture->top - picture->height;
}

/* The screen of a cel, before it is restored. */
typedef struct Screen {
	uint8_t colors[SCREEN_PIXELS]; /* numbers of the palette's colors */
	int16_t places[SCREEN_PIXELS]; /* which actor draws the pixel, by its place in the order, or one of the below */
	int16_t behind[SCREEN_PIXELS]; /* and which one is right behind that actor */
} Screen;

enum { PLACE_NOBODY = -1, PLACE_GLOW = -2 };

/* Draws the first `count` actors of `order`, except the ones that `skip` has from `skip_from` on. The glows, in a film
 * that has them, only leave their place. */
static void DrawActors(const Import* import, const FilmActor* actors, const int* order, const int* pieces, int count,
					   bool glows, const bool* skip, int skip_from, Screen* screen) {
	memset(screen->colors, 0, sizeof screen->colors);
	for (int i = 0; i < SCREEN_PIXELS; ++i)
		screen->places[i] = screen->behind[i] = PLACE_NOBODY;
	for (int i = 0; i < count; ++i) {
		const FilmActor* actor = &actors[order[i]];
		const bool glow = glows && actor->effect == EFFECT_GLOW;
		if (!actor->visible || pieces[order[i]] < 0 || (skip && i >= skip_from && skip[order[i]]))
			continue;
		const Piece* piece = &import->pieces[pieces[order[i]]];
		const LfdPicture* picture = &piece->pictures[actor->state];
		int left, top;
		PlacePicture(piece, actor, &left, &top);
		const int* clip = actor->clip;
		const int from_x = SDL_max(SDL_max(left, clip[0]), 0), from_y = SDL_max(SDL_max(top, clip[1]), 0);
		const int to_x = SDL_min(SDL_min(left + picture->width, clip[2]), SCREEN_WIDTH);
		const int to_y = SDL_min(SDL_min(top + picture->height, clip[3]), SCREEN_HEIGHT);
		for (int y = from_y; picture->colors && y < to_y; ++y) {
			const int row = actor->flip_y ? picture->height - 1 - (y - top) : y - top;
			const int16_t* colors = picture->colors + row * picture->width;
			for (int x = from_x; x < to_x; ++x) {
				const int color = colors[actor->flip_x ? picture->width - 1 - (x - left) : x - left];
				if (color < 0)
					continue;
				if (!glow)
					screen->colors[y * SCREEN_WIDTH + x] = (uint8_t)color;
				screen->behind[y * SCREEN_WIDTH + x] = screen->places[y * SCREEN_WIDTH + x];
				screen->places[y * SCREEN_WIDTH + x] = (int16_t)(glow ? PLACE_GLOW : i);
			}
		}
	}
}

/* The glow of a craft's engines is a shape that moves the numbers of the colors below it (tie/deltadd.c), to a part of
 * the palette that has the same things lit up. Its picture is what is below it, with those colors. */
static int MakeGlow(Import* import, FilmPlan* plan, const struct CutsceneFilm* film, const FilmActor* actors,
					const int* order, const int* pieces, int glow, const FilmPalette* shown, int last) {
	static Screen screen; /* films are planned one at a time */
	int below = 0;
	const Piece* piece = &import->pieces[pieces[glow]];
	const LfdPicture* shape = &piece->pictures[actors[glow].state];
	int left, top;
	if (shape->width < 1 || shape->height < 1)
		return last;
	const size_t pixels = (size_t)shape->width * (size_t)shape->height;
	uint8_t* colors = malloc(pixels);
	if (!colors) {
		import->out_of_memory = true;
		return -1;
	}
	while (order[below] != glow)
		++below;
	DrawActors(import, actors, order, pieces, below, true, NULL, 0, &screen);
	PlacePicture(piece, &actors[glow], &left, &top);
	for (int y = 0; y < shape->height; ++y) {
		for (int x = 0; x < shape->width; ++x) {
			/* The picture is flipped when it is drawn. */
			int at_x = left + (actors[glow].flip_x ? shape->width - 1 - x : x);
			int at_y = top + (actors[glow].flip_y ? shape->height - 1 - y : y);
			at_x = at_x < 0 ? 0 : at_x >= SCREEN_WIDTH ? SCREEN_WIDTH - 1 : at_x;
			at_y = at_y < 0 ? 0 : at_y >= SCREEN_HEIGHT ? SCREEN_HEIGHT - 1 : at_y;
			colors[y * shape->width + x] = (uint8_t)(screen.colors[at_y * SCREEN_WIDTH + at_x] + film->glow);
		}
	}
	if (last >= 0) {
		const Picture* before = &import->pictures[last];
		if (before->piece == pieces[glow] && before->state == actors[glow].state &&
			memcmp(&before->palette, shown, sizeof *shown) == 0 && memcmp(before->colors, colors, pixels) == 0) {
			free(colors);
			return last;
		}
	}
	const int index = AddPicture(import);
	if (index < 0) {
		free(colors);
		return -1;
	}
	Picture* picture = &import->pictures[index];
	picture->piece = pieces[glow];
	picture->state = actors[glow].state;
	picture->colors = colors;
	picture->palette = *shown;
	snprintf(picture->name, sizeof picture->name, "%s/cutscenes/glow_%d.ktx2", film->folder ? film->folder : film->file,
			 index);
	NeedPicture(import, plan, index);
	return index;
}

static void AddChange(Import* import, ActorPlan* plan, Change change) {
	if (plan->count) {
		const Change* last = &plan->changes[plan->count - 1];
		const float difference = change.mix - last->mix;
		if (last->look == change.look && last->next == change.next && last->glow == change.glow &&
			last->hidden == change.hidden && difference < 0.002f && difference > -0.002f)
			return;
	}
	Change* added = ARRAY_PUSH(plan->changes, plan->count);
	if (added)
		*added = change;
	else
		import->out_of_memory = true;
}

/* The screen of the cel that is being planned. */
typedef struct Cel {
	const FilmActor* actors;
	const int* order;
	const int* pieces;
	const bool* flies; /* which actors fly across the screen */
	int count;
	bool video;   /* the pixels that no actor draws are of the video */
	bool choices; /* the game can leave out some of the actors */
	bool glows;
	Screen screen;
	Screen scenery;   /* the screen without what flies over the actors at `scenery_from` - 1 */
	int scenery_from; /* 0 until it is drawn */
} Cel;

/* A number for the actor at `place` as a neighbor of `actor`: the same one while neither moves from the other. */
static uint16_t NeighborNumber(const Cel* cel, int place, const FilmActor* actor, bool over) {
	const FilmActor* neighbor = place >= 0 ? &cel->actors[cel->order[place]] : NULL;
	const int parts[] = {
		neighbor ? cel->pieces[cel->order[place]] : -1,
		neighbor ? neighbor->x - actor->x : actor->x,
		neighbor ? neighbor->y - actor->y : actor->y,
		neighbor ? neighbor->flip_x | neighbor->flip_y << 1 : 0,
		actor->flip_x | actor->flip_y << 1,
	};
	uint32_t number = 2166136261u;
	for (size_t i = 0; i < sizeof parts / sizeof parts[0]; ++i)
		number = (number ^ (uint32_t)parts[i]) * 16777619u;
	return (uint16_t)((number ^ number >> 16) << 1 | over);
}

/* Adds to `pixel` that it shows `rgb`, of `neighbor`, in this cel. */
static void NoteAroundPixel(AroundPixel* pixel, const uint8_t* rgb, uint16_t neighbor) {
	if (pixel->kind == AROUND_UNSEEN) {
		memcpy(pixel->rgb, rgb, sizeof pixel->rgb);
		pixel->neighbor = neighbor;
		pixel->kind = AROUND_STAYS;
		return;
	}
	const bool same_color = memcmp(pixel->rgb, rgb, sizeof pixel->rgb) == 0;
	if (pixel->neighbor != neighbor)
		pixel->kind = same_color && pixel->kind != AROUND_CHANGES ? AROUND_MOVES : AROUND_VARIES;
	else if (!same_color)
		pixel->kind = pixel->kind == AROUND_MOVES ? AROUND_VARIES : AROUND_CHANGES;
}

/* Notes in `around` what `screen` has around a picture of the actor at `place`, with the colors of its look. While the
 * film goes from some colors to others, `other` has the ones at the other end: a neighbor whose color isn't the same in
 * both changes, not exactly as the ones of this piece. Otherwise it is NULL. */
static void NoteScreen(const Import* import, const Picture* picture, const Cel* cel, const Screen* screen, int place,
					   const FilmPalette* colors, const FilmPalette* other, AroundPixel* around) {
	const FilmActor* actor = &cel->actors[cel->order[place]];
	const Piece* piece = &import->pieces[picture->piece];
	const LfdPicture* shape = &piece->pictures[picture->state];
	const int width = shape->width + 2 * PICTURE_MARGIN, height = shape->height + 2 * PICTURE_MARGIN;
	int left, top, last = PLACE_NOBODY;
	uint16_t neighbor = NeighborNumber(cel, last, actor, false);
	uint8_t rgb[256][3];
	for (int i = 0; i < 256 * 3; ++i)
		rgb[i / 3][i % 3] = To8Bits(colors->rgb[i / 3][i % 3]);
	PlacePicture(piece, actor, &left, &top);
	left -= PICTURE_MARGIN;
	top -= PICTURE_MARGIN;
	const int from_x = left < 0 ? 0 : left, to_x = left + width > SCREEN_WIDTH ? SCREEN_WIDTH : left + width;
	const int from_y = top < 0 ? 0 : top, to_y = top + height > SCREEN_HEIGHT ? SCREEN_HEIGHT : top + height;
	for (int at_y = from_y; at_y < to_y; ++at_y) {
		AroundPixel* row = around + (actor->flip_y ? height - 1 - (at_y - top) : at_y - top) * width;
		for (int at_x = from_x; at_x < to_x; ++at_x) {
			AroundPixel* pixel = &row[actor->flip_x ? width - 1 - (at_x - left) : at_x - left];
			const int at = at_y * SCREEN_WIDTH + at_x, beside = screen->places[at];
			if (beside == place && (pixel->kind != AROUND_VARIES || pixel->neighbor & 1))
				pixel->neighbor = NeighborNumber(cel, screen->behind[at], actor, false); /* even: now it is known */
			else if (beside == PLACE_GLOW && pixel->kind != AROUND_VARIES)
				pixel->neighbor = 1;
			if (beside == place || beside == PLACE_GLOW || (beside == PLACE_NOBODY && cel->video))
				pixel->kind = AROUND_VARIES;
			if (pixel->kind == AROUND_VARIES)
				continue;
			if (beside != last) {
				last = beside;
				neighbor = NeighborNumber(cel, beside, actor, beside > place);
			}
			const uint8_t color = screen->colors[at];
			NoteAroundPixel(pixel, rgb[color], neighbor);
			if (pixel->kind == AROUND_STAYS && other && memcmp(colors->rgb[color], other->rgb[color], 3) != 0)
				pixel->kind = AROUND_CHANGES;
		}
	}
}

/* Notes what shows around a picture of the actor at `place` in this cel. What flies over a piece that stays in its place
 * hides its neighbors for a while, so `scenery` gets the same without it, from the first cel that has something to leave
 * out. */
static void NoteAround(Import* import, int picture_index, Cel* cel, int place, const FilmPalette* colors,
					   const FilmPalette* other) {
	Picture* picture = &import->pictures[picture_index];
	const LfdPicture* shape = &import->pieces[picture->piece].pictures[picture->state];
	const size_t pixels = (size_t)(shape->width + 2 * PICTURE_MARGIN) * (size_t)(shape->height + 2 * PICTURE_MARGIN);
	bool covered = false;
	for (int i = place + 1; i < cel->count && !cel->flies[cel->order[place]]; ++i)
		covered |= cel->flies[cel->order[i]] && cel->actors[cel->order[i]].visible;
	if (!picture->around)
		picture->around = calloc(pixels, sizeof *picture->around);
	if (picture->around && covered && !picture->scenery) {
		picture->scenery = malloc(pixels * sizeof *picture->scenery);
		if (picture->scenery)
			memcpy(picture->scenery, picture->around, pixels * sizeof *picture->scenery);
	}
	if (!picture->around || (covered && !picture->scenery)) {
		import->out_of_memory = true;
		return;
	}
	NoteScreen(import, picture, cel, &cel->screen, place, colors, other, picture->around);
	if (covered && cel->scenery_from != place + 1) {
		cel->scenery_from = place + 1;
		DrawActors(import, cel->actors, cel->order, cel->pieces, cel->count, cel->glows, cel->flies, place + 1, &cel->scenery);
	}
	if (picture->scenery)
		NoteScreen(import, picture, cel, covered ? &cel->scenery : &cel->screen, place, colors, other, picture->scenery);
}

/* Notes what the actor at `place` shows in this cel. */
static void PlanActor(Import* import, FilmPlan* plan, ActorPlan* actor_plan, const FilmScript* script,
					  Cel* cel, int place) {
	const FilmActor* actor = &cel->actors[cel->order[place]];
	const int piece_index = cel->pieces[cel->order[place]];
	const Piece* piece = &import->pieces[piece_index];
	const FilmPalette* from;
	float part;
	const FilmPalette* colors = FilmScript_Colors(script, &from, &part);
	Change change = { .cel = FilmScript_Cel(script), .look = -1, .next = -1, .glow = -1 };
	if (from && !SameColors(piece, from, colors)) {
		change.look = FindLook(import, piece_index, from);
		change.next = FindLook(import, piece_index, colors);
		change.mix = MixAmount(piece, from, colors, part);
	} else if (IsBlack(colors)) {
		change.hidden = true;
	} else {
		change.look = FindLook(import, piece_index, colors);
	}
	AddChange(import, actor_plan, change);
	for (int s = 0; s < piece->states; ++s) {
		if (s != actor->state && actor->effect != EFFECT_MEDAL)
			continue;
		NeedState(import, plan, change.look, s);
		NeedState(import, plan, change.next, s);
	}
	const LfdPicture* shape = &piece->pictures[actor->state];
	if (cel->choices || import->out_of_memory || shape->width < 1 || shape->height < 1)
		return;
	if (change.look >= 0)
		NoteAround(import, import->looks[change.look].pictures[actor->state], cel, place, change.next >= 0 ? from : colors,
				   change.next >= 0 ? colors : from);
	if (change.next >= 0)
		NoteAround(import, import->looks[change.next].pictures[actor->state], cel, place, colors, from);
}

/* ---- Videos --------------------------------------------------------------- */

/* The frames of a video (tie/play1.c, play1_Update_Stream_Actor). */
typedef struct Video {
	uint8_t* data;
	size_t size, at;
	int frames, shown;
	uint8_t* packed; /* one frame, with room after it: the decoder doesn't check its end */
	uint8_t* screens; /* the frame before this one and this one, each inside a larger area for the same reason */
	int last; /* the picture of the last frame, or -1 */
} Video;

enum { PACKED_CAP = 128000, PACKED_ROOM = 1 << 18, SCREEN_ROOM = 1 << 16, SCREEN_AREA = SCREEN_PIXELS + 2 * SCREEN_ROOM };

static bool OpenVideo(Video* video, const char* game, const char* name) {
	char rel[64], path[PATH_CAP];
	*video = (Video) { .last = -1, .at = 16 };
	snprintf(rel, sizeof rel, "ASTREAM/%s.WRK", name);
	if (!Xwau_FindFile(game, rel, path, sizeof path))
		return false;
	video->data = (uint8_t*)ReadWholeFile(path, &video->size);
	video->packed = malloc(PACKED_ROOM);
	video->screens = calloc(2, SCREEN_AREA);
	if (!video->data || video->size < 16 || !video->packed || !video->screens)
		return false;
	video->frames = Aeron_ReadI16Le(video->data + 2);
	return true;
}

static void CloseVideo(Video* video) {
	free(video->data);
	free(video->packed);
	free(video->screens);
}

/* Decodes the next frame. The pixels are good until the next call. */
static const uint8_t* NextFrame(Video* video) {
	if (video->shown == video->frames || video->size - video->at < 4)
		return NULL;
	const size_t size = Aeron_ReadU32Le(video->data + video->at);
	if (!size || size > PACKED_CAP || size > video->size - video->at - 4)
		return NULL;
	memcpy(video->packed, video->data + video->at + 4, size);
	memset(video->packed + size, 0, PACKED_ROOM - size);
	video->at += 4 + size;
	++video->shown;
	uint8_t* screen = video->screens + SCREEN_AREA + SCREEN_ROOM;
	drawstrm_Convert_Frame_To_Palette(video->screens + SCREEN_ROOM, video->packed, screen);
	return screen;
}

/* Adds the pictures of the frames that the film has shown up to this cel. */
static bool PlanVideo(Import* import, FilmPlan* plan, const struct CutsceneFilm* film, Video* video, int frames,
					  const FilmPalette* colors) {
	while (video->shown < frames && video->shown < video->frames) {
		const uint8_t* screen = NextFrame(video);
		if (!screen)
			return false;
		if (video->last >= 0 && memcmp(import->pictures[video->last].colors, screen, SCREEN_PIXELS) == 0 &&
			memcmp(&import->pictures[video->last].palette, colors, sizeof *colors) == 0)
			continue;
		const int index = AddPicture(import);
		uint8_t* copy = index >= 0 ? malloc(SCREEN_PIXELS) : NULL;
		if (!copy) {
			import->out_of_memory = true;
			return false;
		}
		memcpy(copy, screen, SCREEN_PIXELS);
		Picture* picture = &import->pictures[index];
		picture->colors = copy;
		picture->palette = *colors;
		snprintf(picture->name, sizeof picture->name, "%s/cutscenes/%s/frame_%04d.jpg", film->file, film->video,
				 video->shown - 1);
		NeedPicture(import, plan, index);
		video->last = index;
	}
	return true;
}

/* ---- Manifests ------------------------------------------------------------ */

static void WriteActor(const Import* import, TextBuffer* text, const FilmActor* actor, const ActorPlan* plan) {
	bool glow = false;
	for (int i = 0; i < plan->count; ++i)
		glow |= plan->changes[i].glow >= 0;
	const bool moves = actor->type == TIE_FOURCC('A', 'N', 'I', 'M') && !glow;
	TextAppend(text, "  \"%s#%d\":\n    filter: linear\n    %s:\n", actor->name, actor->index,
			   moves ? "frames" : "sprite");
	for (int i = 0; i < plan->count; ++i) {
		const Change* change = &plan->changes[i];
		const char* extension = moves ? "" : ".ktx2";
		TextAppend(text, "      - { from_cel: %d, ", change->cel);
		if (change->hidden)
			TextAppend(text, "hide: true }\n");
		else if (change->glow >= 0)
			TextAppend(text, "name: \"%s\" }\n", import->pictures[change->glow].name);
		else if (change->next < 0)
			TextAppend(text, "name: \"%s%s\" }\n", import->looks[change->look].name, extension);
		else
			TextAppend(text, "name: \"%s%s\", next: \"%s%s\", mix_percent: %d }\n", import->looks[change->look].name,
					   extension, import->looks[change->next].name, extension, (int)(change->mix * 100.0f + 0.5f));
	}
}

static void StartManifest(TextBuffer* text, const struct CutsceneFilm* film) {
	TextAppend(text,
			   "# Written by the OpenTIE Remastered importer. Do not edit.\n"
			   "complete: true\n"
			   "source_space: { width: %d, height: %d, pixel_aspect: vga_4_3 }\n",
			   SCREEN_WIDTH, SCREEN_HEIGHT);
	if (film->opening)
		TextAppend(text, "opening: true\n");
}

static void WriteManifest(const Import* import, TextBuffer* text, const struct CutsceneFilm* film,
						  const FilmActor* actors, const ActorPlan* plans, int count) {
	StartManifest(text, film);
	if (film->video)
		TextAppend(text, "video: \"%s/cutscenes/%s\"\n", film->file, film->video);
	bool any = false;
	for (int i = 0; i < count; ++i) {
		if (!plans[i].count)
			continue;
		if (!any)
			TextAppend(text, "actors:\n");
		any = true;
		WriteActor(import, text, &actors[i], &plans[i]);
	}
}

/* ---- Planning ------------------------------------------------------------- */

/* Finds the piece of each actor, or -1. */
static void FindPieces(Import* import, const int* archives, int archive_count, FilmActor* actors, int count, int* pieces) {
	for (int i = 0; i < count; ++i) {
		pieces[i] = actors[i].type == TIE_FOURCC('C', 'U', 'S', 'T')
						? -1
						: FindPiece(import, archives, archive_count, actors[i].type, actors[i].name);
		if (pieces[i] >= 0 && import->pieces[pieces[i]].states)
			actors[i].states = import->pieces[pieces[i]].states;
		else
			pieces[i] = -1;
	}
}

/* Plays the film to find the actors that fly across the screen: nothing is in all the places that they take. */
static void FindFlying(Import* import, FilmScript* script, const int* archives, int archive_count, int* pieces,
					   bool* flies) {
	int count;
	FilmActor* actors = FilmScript_Actors(script, &count);
	int(*common)[4] = calloc((size_t)count + 1, sizeof *common); /* left, top, right and bottom */
	import->out_of_memory |= !common;
	FindPieces(import, archives, archive_count, actors, count, pieces);
	while (common && FilmScript_Step(script)) {
		for (int i = 0; i < count; ++i) {
			if (!actors[i].visible || pieces[i] < 0)
				continue;
			const Piece* piece = &import->pieces[pieces[i]];
			const LfdPicture* picture = &piece->pictures[actors[i].state];
			int left, top;
			if (picture->width < 1 || picture->height < 1)
				continue;
			PlacePicture(piece, &actors[i], &left, &top);
			const int right = left + picture->width, bottom = top + picture->height;
			const bool first = common[i][0] == common[i][2];
			common[i][0] = first ? left : SDL_max(common[i][0], left);
			common[i][1] = first ? top : SDL_max(common[i][1], top);
			common[i][2] = first ? right : SDL_min(common[i][2], right);
			common[i][3] = first ? bottom : SDL_min(common[i][3], bottom);
			if (common[i][0] >= common[i][2] || common[i][1] >= common[i][3]) {
				flies[i] = true;
				common[i][0] = common[i][2] = 0;
			}
		}
	}
	free(common);
}

/* Plays the film and lists what it shows. Returns false when the art isn't the expected one. */
static bool PlayFilm(Import* import, FilmPlan* plan, const struct CutsceneFilm* film, FilmScript* script,
					 const int* archives, int archive_count, ActorPlan* plans, int* pieces, int* glows, const bool* flies,
					 Video* video) {
	int count;
	FilmActor* actors = FilmScript_Actors(script, &count);
	if (film->lights)
		FilmScript_StartCycles(script);
	FindPieces(import, archives, archive_count, actors, count, pieces);
	for (int i = 0; i < count; ++i)
		glows[i] = -1;
	static Cel cel; /* films are planned one at a time */
	while (FilmScript_Step(script)) {
		cel.actors = actors;
		cel.order = FilmScript_Order(script);
		cel.pieces = pieces;
		cel.flies = flies;
		cel.count = count;
		cel.video = film->video != NULL;
		cel.choices = film->choices;
		cel.glows = film->glow != 0;
		cel.scenery_from = 0;
		DrawActors(import, actors, cel.order, pieces, count, cel.glows, NULL, 0, &cel.screen);
		for (int place = 0; place < count; ++place) {
			const int i = cel.order[place];
			const FilmActor* actor = &actors[i];
			if (actor->type == TIE_FOURCC('C', 'U', 'S', 'T')) {
				if (film->video && actor->effect == EFFECT_VIDEO &&
					!PlanVideo(import, plan, film, video, actor->frames, FilmScript_Shown(script)))
					return false;
				continue;
			}
			if (!actor->visible)
				continue;
			if (pieces[i] < 0)
				return false;
			if (actor->effect == EFFECT_GLOW && film->glow) {
				glows[i] = MakeGlow(import, plan, film, actors, FilmScript_Order(script), pieces, i,
									FilmScript_Shown(script), glows[i]);
				if (glows[i] >= 0)
					AddChange(import, &plans[i], (Change) { FilmScript_Cel(script), -1, -1, 0.0f, glows[i], false });
			} else {
				PlanActor(import, plan, &plans[i], script, &cel, place);
			}
			if (import->out_of_memory)
				return false;
		}
	}
	return !film->video || video->shown > 0;
}

/* Plans the scene with the opening's text: its stars and the logo, which fades to black in the cels before the text
 * comes. The game draws the letters in HD itself (tie_remaster/scene2d/text.c), and with them "A long time ago...", in
 * place of the picture `along`. Returns false when that picture isn't the English one, or the art isn't all there. */
static bool PlanTitle(Import* import, FilmPlan* plan, const struct CutsceneFilm* film, const LfdArchive* const* files,
					  const int* archives, int archive_count) {
	const uint32_t picture = TIE_FOURCC('D', 'E', 'L', 'T');
	const int stars = FindPiece(import, archives, archive_count, picture, "stars");
	const int logo = FindPiece(import, archives, archive_count, picture, "starwars");
	const int along = FindPiece(import, archives, archive_count, picture, "along");
	Palette palette;
	palette_black(&palette);
	bool title = false, standard = false;
	for (int i = 0; i < archive_count; ++i) {
		title |= LfdArt_OverlayPalette(&palette, files[i], "title");
		standard |= LfdArt_OverlayPalette(&palette, files[i], "standard");
	}
	if (!title || !standard || stars < 0 || logo < 0 || along < 0 || !import->pieces[stars].states ||
		!import->pieces[logo].states || !import->pieces[along].states)
		return false;
	const LfdPicture* phrase = &import->pieces[along].pictures[0];
	if (phrase->width != 180 || phrase->height != 52 || import->pieces[along].uses[66] != 546)
		return false;
	FilmPalette colors;
	for (int i = 0; i < 256 * 3; ++i)
		colors.rgb[i / 3][i % 3] = palette.rgba[i / 3][i % 3] >> 2;
	const int stars_look = FindLook(import, stars, &colors);
	const int logo_look = FindLook(import, logo, &colors);
	NeedState(import, plan, stars_look, 0);
	NeedState(import, plan, logo_look, 0);
	if (import->out_of_memory)
		return false;
	StartManifest(&plan->manifest, film);
	TextAppend(&plan->manifest,
			   "actors:\n"
			   "  stars:\n    filter: linear\n    sprite: \"%s.ktx2\"\n"
			   "  starwars:\n    filter: linear\n    sprite: \"%s.ktx2\"\n    fade: { from_cel: 85, to_cel: 101 }\n"
			   "  along:\n    hide: true\n",
			   import->looks[stars_look].name, import->looks[logo_look].name);
	return true;
}

static void PlanFilm(Import* import, int index) {
	const struct CutsceneFilm* film = &kFilms[index];
	FilmPlan* plan = &import->films[index];
	const char* const names[] = { film->file, film->second, "EMPIRE" };
	const LfdArchive* files[3];
	int archives[3], archive_count = 0, count = 0;
	for (int i = 0; i < 3; ++i) {
		const int archive = names[i] ? OpenArchive(import, names[i]) : -1;
		if (archive >= 0 && import->archives[archive].ok) {
			files[archive_count] = &import->archives[archive].file;
			archives[archive_count++] = archive;
		}
	}
	if (film->title) {
		plan->ready = PlanTitle(import, plan, film, files, archives, archive_count);
		if (!plan->ready && !import->out_of_memory)
			Aeron_LogWarn("tie.remastered", "The opening's text keeps the original art: the installation has another one");
		return;
	}
	FilmScript* script = FilmScript_Open(files, archive_count, film->name);
	Video video = { 0 };
	const bool has_video = script && (!film->video || OpenVideo(&video, import->game, film->video));
	const FilmActor* actors = script ? FilmScript_Actors(script, &count) : NULL;
	ActorPlan* plans = calloc((size_t)count + 1, sizeof *plans);
	int* pieces = calloc((size_t)count + 1, sizeof *pieces);
	int* glows = calloc((size_t)count + 1, sizeof *glows);
	bool* flies = calloc((size_t)count + 1, sizeof *flies);
	import->out_of_memory |= !plans || !pieces || !glows || !flies;
	FilmScript* scout = has_video && !import->out_of_memory ? FilmScript_Open(files, archive_count, film->name) : NULL;
	if (scout)
		FindFlying(import, scout, archives, archive_count, pieces, flies);
	FilmScript_Close(scout);
	if (has_video && !import->out_of_memory)
		plan->ready = PlayFilm(import, plan, film, script, archives, archive_count, plans, pieces, glows, flies, &video);
	if (plan->ready)
		WriteManifest(import, &plan->manifest, film, actors, plans, count);
	else if (!import->out_of_memory)
		Aeron_LogWarn("tie.remastered", "The cutscene %s keeps the original art: the installation doesn't have all of it",
					  film->name);
	for (int i = 0; plans && i < count; ++i)
		free(plans[i].changes);
	free(plans);
	free(pieces);
	free(glows);
	free(flies);
	CloseVideo(&video);
	FilmScript_Close(script);
}

/* ---- Restoring ------------------------------------------------------------ */

/* How many pixels a piece goes on over its neighbors, so that nothing shows between their smooth edges. */
enum { OVERLAP = 2 };

/* Whether the piece can go on over a pixel beside it: a neighbor that is always there either covers the pixel, or shows
 * there the only color that it ever has. */
static bool CanOverlap(const AroundPixel* pixel) {
	return pixel->kind == AROUND_STAYS || (pixel->kind == AROUND_CHANGES && pixel->neighbor & 1);
}

/* The color of a picture at a place of the screen when its film puts the piece at 0, 0, or -1. */
static int ColorAt(const LfdPicture* picture, int x, int y) {
	x -= picture->left;
	y -= picture->top;
	const bool inside = picture->colors && x >= 0 && x < picture->width && y >= 0 && y < picture->height;
	return inside ? picture->colors[y * picture->width + x] : -1;
}

/* Joins the eyes and the mouth of a face, in the `rgb` and the `parts` of the picture of one of them: its rows near the
 * cut change, and the network gets to see the other piece. */
static void JoinFace(const Import* import, const Picture* picture, const FilmPalette* palette, uint8_t* rgb,
					 uint8_t* parts) {
	const Piece* piece = &import->pieces[picture->piece];
	const LfdPicture* shape = &piece->pictures[picture->state];
	const int width = shape->width + 2 * PICTURE_MARGIN, height = shape->height + 2 * PICTURE_MARGIN;
	for (size_t i = 0; i < sizeof kFaces / sizeof kFaces[0]; ++i) {
		const bool mouth = strcmp(piece->name, kFaces[i].pieces[1]) == 0;
		const Piece* other = NULL;
		if (strcmp(import->archives[piece->archive].name, kFaces[i].file) != 0 ||
			(!mouth && strcmp(piece->name, kFaces[i].pieces[0]) != 0))
			continue;
		for (int p = 0; p < import->piece_count; ++p)
			if (import->pieces[p].archive == piece->archive && import->pieces[p].states &&
				strcmp(import->pieces[p].name, kFaces[i].pieces[!mouth]) == 0)
				other = &import->pieces[p];
		const int apart = mouth ? -kFaces[i].apart : kFaces[i].apart;
		for (int at = 0; at < width * height; ++at) {
			const int x = at % width - PICTURE_MARGIN, y = at / width - PICTURE_MARGIN;
			const int left = shape->left + x, top = shape->top + y;
			const int beside = other ? ColorAt(&other->pictures[0], left + apart, top) : -1;
			const int first = ColorAt(&piece->pictures[0], left, top);
			const float way = ((float)(mouth ? y : shape->height - 1 - y) + 0.5f) / (float)kFaces[i].rows[mouth];
			if (parts[at] != PICTURE_OWN && beside >= 0) {
				for (int c = 0; c < 3; ++c)
					rgb[at * 3 + c] = To8Bits(palette->rgb[beside][c]);
				if (parts[at] == PICTURE_UNKNOWN)
					parts[at] = PICTURE_BESIDE;
			} else if (parts[at] == PICTURE_OWN && first >= 0 && way < 1.0f) {
				const float own = way * way * (3.0f - 2.0f * way);
				for (int c = 0; c < 3; ++c) {
					const float start = To8Bits(palette->rgb[first][c]);
					rgb[at * 3 + c] = (uint8_t)(start + ((float)rgb[at * 3 + c] - start) * own + 0.5f);
				}
			}
		}
	}
}

static bool RestorePiece(const Import* import, const Picture* picture, int thread, const char* path) {
	const FilmPalette* palette = picture->look >= 0 ? &import->looks[picture->look].colors : &picture->palette;
	const LfdPicture* shape = &import->pieces[picture->piece].pictures[picture->state];
	const int width = shape->width + 2 * PICTURE_MARGIN, height = shape->height + 2 * PICTURE_MARGIN;
	const size_t pixels = (size_t)width * (size_t)height;
	AroundPixel* around = picture->around;
	for (size_t i = 0; around && picture->scenery && i < pixels; ++i)
		if (around[i].kind <= AROUND_MOVES && picture->scenery[i].kind >= around[i].kind)
			around[i] = picture->scenery[i];
	uint8_t* rgb = calloc(pixels, 3);
	uint8_t* parts = calloc(pixels, 1);
	bool ok = rgb && parts;
	for (int y = 0; ok && y < height; ++y) {
		for (int x = 0; x < width; ++x) {
			const int from_x = x - PICTURE_MARGIN, from_y = y - PICTURE_MARGIN, at = y * width + x;
			const bool inside = from_x >= 0 && from_x < shape->width && from_y >= 0 && from_y < shape->height;
			const int from = from_y * shape->width + from_x;
			const int own = inside && shape->colors ? shape->colors[from] : -1;
			const int color = inside && picture->colors ? picture->colors[from] : own;
			const AroundPixel* around = picture->around ? &picture->around[at] : NULL;
			if (own >= 0 && around && CanOverlap(around) && around->neighbor & 1) {
				parts[at] = PICTURE_OWN; /* never seen: the network gets what covers it */
				memcpy(rgb + at * 3, around->rgb, 3);
			} else if (color >= 0) {
				parts[at] = own >= 0 ? PICTURE_OWN : PICTURE_BESIDE;
				for (int c = 0; c < 3; ++c)
					rgb[at * 3 + c] = To8Bits(palette->rgb[color][c]);
			} else if (around && around->kind > AROUND_VARIES) {
				parts[at] = PICTURE_BESIDE;
				memcpy(rgb + at * 3, around->rgb, 3);
			}
		}
	}
	for (int y = PICTURE_MARGIN; ok && picture->around && y < height - PICTURE_MARGIN; ++y) {
		for (int x = PICTURE_MARGIN; x < width - PICTURE_MARGIN; ++x) {
			const int at = y * width + x;
			bool near = false;
			if (parts[at] != PICTURE_BESIDE)
				continue;
			if (!CanOverlap(&picture->around[at])) {
				bool ends = false;
				for (int by = y - 1; !ends && by <= y + 1; ++by)
					for (int bx = x - 1; !ends && bx <= x + 1; ++bx)
						ends = parts[by * width + bx] == PICTURE_OWN &&
							   picture->around[by * width + bx].neighbor != picture->around[at].neighbor;
				if (ends && picture->around[at].kind == AROUND_CHANGES)
					parts[at] = PICTURE_TOUCHED;
				continue;
			}
			for (int by = y - OVERLAP; !near && by <= y + OVERLAP; ++by)
				for (int bx = x - OVERLAP; !near && bx <= x + OVERLAP; ++bx)
					near = parts[by * width + bx] == PICTURE_OWN;
			if (near)
				parts[at] = PICTURE_OVERLAP;
		}
	}
	if (ok && picture->look >= 0)
		JoinFace(import, picture, palette, rgb, parts);
	const PictureSource source = { shape->width, shape->height, rgb, parts };
	ok = ok && PictureRestorer_Piece(import->restorer, thread, &source, path);
	free(rgb);
	free(parts);
	return ok;
}

static bool RestoreFrame(const Import* import, const Picture* picture, int thread, const char* path) {
	uint8_t* rgb = malloc(SCREEN_PIXELS * 3);
	for (int i = 0; rgb && i < SCREEN_PIXELS * 3; ++i)
		rgb[i] = To8Bits(picture->palette.rgb[picture->colors[i / 3]][i % 3]);
	const bool ok = rgb && PictureRestorer_Frame(import->restorer, thread, rgb, SCREEN_WIDTH, SCREEN_HEIGHT, path);
	free(rgb);
	return ok;
}

static void RunPicture(void* context, int item, int thread) {
	Import* import = context;
	Picture* picture = &import->pictures[item];
	char path[PATH_CAP];
	picture->failed = import->progress->cancelled(import->progress->context) ||
					  !PathFormat(path, sizeof path, "%s/%s", import->dir, picture->name) ||
					  !(picture->piece >= 0 ? RestorePiece : RestoreFrame)(import, picture, thread, path);
	import->progress->step(import->progress->context);
}

/* Makes the folder of the file `name`. */
static bool MakeFolder(const char* dir, const char* name) {
	char path[PATH_CAP];
	if (!PathFormat(path, sizeof path, "%s/%s", dir, name))
		return false;
	*strrchr(path, '/') = '\0';
	return MakeDirs(path);
}

/* Writes the manifests of the films that have all of their pictures. `failed` gets how many don't. */
static int WriteManifests(const Import* import, int* failed) {
	int made = 0;
	for (int i = 0; i < FILMS; ++i) {
		const FilmPlan* plan = &import->films[i];
		const char* folder = kFilms[i].folder ? kFilms[i].folder : kFilms[i].file;
		char name[64], path[PATH_CAP];
		if (!plan->ready)
			continue;
		bool ok = !plan->manifest.failed;
		for (int p = 0; p < plan->picture_count; ++p)
			ok = ok && !import->pictures[plan->pictures[p]].failed;
		snprintf(name, sizeof name, "%s/films/%s/manifest.yaml", folder, kFilms[i].name);
		if (ok && MakeFolder(import->dir, name) && PathFormat(path, sizeof path, "%s/%s", import->dir, name) &&
			WriteWholeFile(path, plan->manifest.text, plan->manifest.length)) {
			++made;
		} else {
			++*failed;
			Aeron_LogWarn("tie.remastered", "The cutscene %s keeps the original art: a picture could not be made",
						  kFilms[i].name);
		}
	}
	return made;
}

static void FreeImport(Import* import) {
	for (int i = 0; i < import->archive_count; ++i)
		LfdArt_Close(&import->archives[i].file);
	for (int i = 0; i < import->piece_count; ++i) {
		for (int s = 0; import->pieces[i].pictures && s < (import->pieces[i].type == TIE_FOURCC('A', 'N', 'I', 'M') ? MAX_STATES : 1); ++s)
			free(import->pieces[i].pictures[s].colors);
		free(import->pieces[i].pictures);
	}
	for (int i = 0; i < import->look_count; ++i)
		free(import->looks[i].pictures);
	for (int i = 0; i < import->picture_count; ++i) {
		free(import->pictures[i].colors);
		free(import->pictures[i].around);
		free(import->pictures[i].scenery);
	}
	for (int i = 0; i < FILMS; ++i) {
		free(import->films[i].pictures);
		free(import->films[i].manifest.text);
	}
	free(import->pieces);
	free(import->looks);
	free(import->pictures);
	PictureRestorer_Close(import->restorer);
	free(import);
}

int Cutscenes_Import(const char* game, const char* weights, const char* dir, int jobs,
					 const ScreensProgress* progress, int* failed, char* error, size_t cap) {
	Import* import = calloc(1, sizeof *import);
	int made = 0;
	*failed = 0;
	if (!import) {
		snprintf(error, cap, "out of memory");
		return 0;
	}
	import->game = game;
	import->dir = dir;
	import->progress = progress;
	for (int i = 0; i < FILMS && !import->out_of_memory && !progress->cancelled(progress->context); ++i)
		PlanFilm(import, i);
	bool ok = !import->out_of_memory;
	if (!ok)
		snprintf(error, cap, "out of memory");
	else if (!import->picture_count)
		snprintf(error, cap, "%s has no cutscenes", game);
	ok = ok && import->picture_count && !progress->cancelled(progress->context);
	for (int i = 0; ok && i < import->picture_count; ++i) {
		ok = MakeFolder(dir, import->pictures[i].name);
		if (!ok)
			snprintf(error, cap, "%s can't be written", dir);
	}
	if (ok && (import->restorer = PictureRestorer_Open(weights, error, cap)) != NULL) {
		progress->start(progress->context, import->picture_count);
		bc7_codec_set_max_threads(1); /* each thread encodes its own pictures */
		parallel_for_threads(import->picture_count, jobs < PICTURE_RESTORE_THREADS ? jobs : PICTURE_RESTORE_THREADS,
							 RunPicture, import);
		bc7_codec_set_max_threads(0);
		if (!progress->cancelled(progress->context)) {
			made = WriteManifests(import, failed);
			if (!made)
				snprintf(error, cap, "%s can't be written", dir);
		}
	}
	FreeImport(import);
	return made;
}
