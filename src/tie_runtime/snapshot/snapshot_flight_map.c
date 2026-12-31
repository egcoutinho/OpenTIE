#include "tie_runtime/snapshot/snapshot_flight_map.h"

#include "tie/create.h"
#include "tie/festring.h"
#include "tie/fview.h"
#include "tie/maproom.h"
#include "tie/msg.h"
#include "tie/pai.h"
#include "tie/panel.h"
#include "tie/shipext.h"
#include "tie/tie.h"
#include "tie/transfm2.h"
#include "tie/trig2.h"
#include "tie_runtime/snapshot/snapshot_hud.h"

#include <string.h>

/* The distance's working variables that trig2.h leaves out. */
extern int32_t trig2_divisorhilo;
extern int16_t trig2_signswap;

/* The colors of maproom.c, before the remap, and its line lengths. */
enum {
	COLOR_LABEL = 0x43,
	COLOR_FOCUS = 0x43,
	COLOR_TARGET = 0x4E,
	COLOR_HELP = 0x56,
	DESTINATION_FONT_COLOR = 10,
	COURSE_LENGTH = 10240,
	COURSE_FAST = 0x400,
	GENERIC_SPECIES = 22, /* has icon 19, which the map draws for what has none of its own: the warheads */
	LAST_ICON_SPECIES = 0x69,
	WAYPOINTS = 15,
	SHIP_CLASS_MINE = 8,
};

static const struct {
	uint8_t line, text;
} kSideColors[] = {
	[TIE_FLIGHT_MAP_HOSTILE] = { 0x51, 0x52 },
	[TIE_FLIGHT_MAP_IMPERIAL] = { 0x49, 0x4A },
	[TIE_FLIGHT_MAP_NEUTRAL] = { 0x45, 0x46 },
	[TIE_FLIGHT_MAP_OTHER] = { 0x55, 0x56 },
};

static TieFlightMapState s_map;

/* What the game's functions called here leave behind in its variables. The recorder puts it back, so that the game goes
 * on as if nobody had asked. */
typedef struct Scratch {
	int32_t world[3], offset[3], distance, divisor;
	int16_t angle[3], sign[3], swap;
	char text[sizeof tempstring];
} Scratch;

static Scratch SaveScratch(void) {
	Scratch scratch = {
		.world = { worldlocx, worldlocy, worldlocz },
		.offset = { trig2_xoffset, trig2_yoffset, trig2_zoffset },
		.distance = trig2_polardistance,
		.divisor = trig2_divisorhilo,
		.angle = { trig2_xyangle, trig2_zangle, trig2_angleplane },
		.sign = { trig2_signx, trig2_signy, trig2_signz },
		.swap = trig2_signswap,
	};
	memcpy(scratch.text, tempstring, sizeof scratch.text);
	return scratch;
}

static void RestoreScratch(const Scratch* scratch) {
	worldlocx = scratch->world[0];
	worldlocy = scratch->world[1];
	worldlocz = scratch->world[2];
	trig2_xoffset = scratch->offset[0];
	trig2_yoffset = scratch->offset[1];
	trig2_zoffset = scratch->offset[2];
	trig2_polardistance = scratch->distance;
	trig2_divisorhilo = scratch->divisor;
	trig2_xyangle = scratch->angle[0];
	trig2_zangle = scratch->angle[1];
	trig2_angleplane = scratch->angle[2];
	trig2_signx = scratch->sign[0];
	trig2_signy = scratch->sign[1];
	trig2_signz = scratch->sign[2];
	trig2_signswap = scratch->swap;
	memcpy(tempstring, scratch->text, sizeof scratch->text);
}

/* Copies a text of the game with its color in front. */
static void CopyText(char* out, size_t cap, uint8_t color, const char* text) {
	out[0] = (char)0xFE;
	out[1] = (char)color_remap_table[color];
	TieHudSnapshot_CopyFestringText(out + 2, cap - 2, (const uint8_t*)(text ? text : ""));
}

/* The color that `text`, which CopyText made, ends in. */
static uint8_t LastColor(const char* text) {
	uint8_t color = 0;
	for (; *text; ++text) {
		if ((uint8_t)*text == 0xFEu && text[1])
			color = (uint8_t)*++text;
	}
	return color;
}

void TieFlightMapSnapshot_Begin(uint16_t focus_ref, uint16_t view_mode) {
	const Scratch scratch = SaveScratch();
	const uint32_t revision = s_map.revision + 1;
	const int32_t axes[9] = { worldeyeA1, worldeyeB1, worldeyeC1, worldeyeA2, worldeyeB2,
							  worldeyeC2, worldeyeA3, worldeyeB3, worldeyeC3 };
	const char* const names[3] = { hostilestr, imperialstr, neutralstr };
	const uint8_t states[3] = { hostileflag, imperialflag, neutralflag };
	memset(&s_map, 0, sizeof s_map);
	s_map.active = 1;
	s_map.revision = revision;
	s_map.camera[0] = camera.x;
	s_map.camera[1] = camera.y;
	s_map.camera[2] = camera.z;
	for (int i = 0; i < 9; ++i)
		s_map.axes[i] = (float)axes[i] / 32768.0f;
	create_getworldposition(focus_ref, 0);
	s_map.focus[0] = worldlocx;
	s_map.focus[1] = worldlocy;
	RestoreScratch(&scratch);
	s_map.destination_color = fontcolors[DESTINATION_FONT_COLOR];
	for (int i = 0; i < 3; ++i) {
		CopyText(s_map.side_name[i], sizeof s_map.side_name[i], kSideColors[i].text, names[i]);
		CopyText(s_map.side_state[i], sizeof s_map.side_state[i], kSideColors[i].text, NHIstatusstrings[states[i]]);
	}
	CopyText(s_map.help[0], sizeof s_map.help[0], COLOR_HELP, maproomhelpstrings[view_mode]);
	CopyText(s_map.help[1], sizeof s_map.help[1], COLOR_HELP, maproomhelpstrings[2]);
}

/* Whether `ref` names something in the world. The game keeps 0xFF or 0xFFFF where a craft is after nothing. */
static bool RefIsValid(uint16_t ref) {
	if (ref < OBJ_REF_STATIC_BASE)
		return ref < NUM_OBJECTS && objects[ref].ship_idx != 0;
	if (ref < OBJ_REF_WAYPOINT_BASE)
		return ref - OBJ_REF_STATIC_BASE < NUM_STATIC_OBJECTS && staticobjects[ref - OBJ_REF_STATIC_BASE].species != 0;
	return ref - OBJ_REF_WAYPOINT_BASE < WAYPOINTS;
}

/* The craft or the place that the target goes to. */
static void NoteDestination(TieFlightMapItem* item, const FlightObject* object, uint16_t slot) {
	const uint16_t after =
		slot < NUM_CRAFTS ? (uint16_t)object->craft_ptr->ai_target_ref : object->craft_ptr->missile_target;
	if (!RefIsValid(after))
		return;
	create_getworldposition(after, 0);
	item->has_destination = 1;
	item->destination[0] = worldlocx;
	item->destination[1] = worldlocy;
	item->destination[2] = worldlocz;
}

static void NoteFlightObject(TieFlightMapItem* item, FlightObject* object) {
	item->species = object->ship_idx;
	item->pitch = (uint16_t)object->pitch;
	item->heading = (uint16_t)object->heading;
	item->roll = (uint16_t)object->roll;
	item->position[0] = object->world_x;
	item->position[1] = object->world_y;
	item->position[2] = object->world_z;
	if (object->orient_dirty) { /* as the map room does before it uses moveX */
		fview_calcrotatemove(object->pitch, object->heading, object);
		fview_calcrotateorient(object->roll, 0, object);
	}
	const int32_t speed = (uint16_t)object->current_speed;
	const int32_t length = COURSE_LENGTH + (speed >= COURSE_FAST ? 0x8000 : speed * 32);
	item->moves = 1;
	item->course[0] = object->world_x + (int32_t)(((int64_t)length * object->moveX) >> 15);
	item->course[1] = object->world_y + (int32_t)(((int64_t)length * object->moveY) >> 15);
}

static void NoteStaticObject(TieFlightMapItem* item, const StaticObject* object) {
	item->species = object->species;
	item->pitch = (uint16_t)(object->pitch_byte << 8);
	item->heading = (uint16_t)(object->heading_byte << 8);
	item->roll = (uint16_t)(object->roll_byte << 8);
	item->position[0] = (int32_t)object->world_x * 256;
	item->position[1] = (int32_t)object->world_y * 256;
	item->position[2] = (int32_t)object->world_z * 256;
}

static void NoteItem(TieFlightMapItem* item, uint16_t obj_idx, uint16_t focus_ref, char num_label) {
	const bool is_static = obj_idx >= WARHEAD_SLOT_END;
	const StaticObject* fixed = is_static ? &staticobjects[obj_idx - WARHEAD_SLOT_END] : NULL;
	const uint8_t side = (uint8_t)(is_static ? fg_array[fixed->fg_idx].side : objects[obj_idx].side);
	item->object = (uint16_t)(is_static ? obj_idx - WARHEAD_SLOT_END + OBJ_REF_STATIC_BASE : obj_idx);
	if (is_static)
		NoteStaticObject(item, fixed);
	else
		NoteFlightObject(item, &objects[obj_idx]);
	item->size = species_table[item->species].bound_hwidth;

	uint8_t filter = neutralflag; /* it also hides the sides that have no filter of their own */
	item->side = side == 2 ? TIE_FLIGHT_MAP_NEUTRAL : TIE_FLIGHT_MAP_OTHER;
	if (side == 0) {
		item->side = TIE_FLIGHT_MAP_HOSTILE;
		filter = hostileflag;
	} else if (side == 1 || side == 4) {
		item->side = TIE_FLIGHT_MAP_IMPERIAL;
		filter = imperialflag;
	}
	const bool is_target = item->object == pstate.target_obj_idx;
	item->marked = item->object == focus_ref || is_target;
	item->labeled = filter != 1 || item->marked;
	item->line_color = color_remap_table[is_target      ? COLOR_TARGET
										 : item->marked ? COLOR_FOCUS
														: kSideColors[item->side].line];
	if (is_target && !is_static)
		NoteDestination(item, &objects[obj_idx], obj_idx);

	const uint8_t icon = species2icon640[item->species <= LAST_ICON_SPECIES ? item->species : GENERIC_SPECIES];
	item->icon_w = iconxsize640[icon];
	item->icon_h = iconysize640[icon];
	if (!item->labeled)
		return;

	item->text_color = color_remap_table[COLOR_LABEL];
	if (!is_static || fixed->ship_class != SHIP_CLASS_MINE) {
		panel_buildobjectname(item->object, 2);
		if (num_label) {
			festring_farstradd(' ');
			festring_farstradd('(');
			festring_farstradd((char)(num_label + '/'));
			festring_farstradd(')');
		}
		CopyText(item->name, sizeof item->name, COLOR_LABEL, tempstring);
		/* The game writes the distance in the color that the name leaves: it differs for what has no name. */
		item->text_color = LastColor(item->name);
	}
	pai_distancebetween(focus_ref, item->object);
	const uint32_t distance = (uint32_t)trig2_polardistance * 161u >> 16;
	item->distance = (uint16_t)(distance < 9999u ? distance : 9999u);
}

void TieFlightMapSnapshot_NoteItem(uint16_t obj_idx, uint16_t focus_ref, char num_label) {
	if (s_map.item_count >= TIE_FLIGHT_MAP_ITEMS)
		return;
	const Scratch scratch = SaveScratch();
	NoteItem(&s_map.items[s_map.item_count++], obj_idx, focus_ref, num_label);
	RestoreScratch(&scratch);
}

void TieFlightMapSnapshot_End(void) { s_map.active = 0; }

void TieFlightMapSnapshot_Copy(TieFlightMapState* out) {
	if (s_map.active)
		*out = s_map;
}
