#ifndef TIE_REMASTER_FLIGHT_COCKPIT_SCREEN_SOURCES_H
#define TIE_REMASTER_FLIGHT_COCKPIT_SCREEN_SOURCES_H

/*
 * The sources that a 3D cockpit screen can show (the glb's screen rectangles
 * name them). They are OpenXWA's own table (src/xwa_runtime/models/names.c),
 * so the glb that the importer writes and the game that reads it use the same
 * names. The index of a name is its bit in AeronSceneScreenFrame.valid and the
 * row of AeronSceneScreenFrame.source. Sources 27, 28 and 29 have no name.
 */

#include <string.h>

enum {
	TIE_SCREEN_SOURCE_COUNT = 57,
	TIE_SCREEN_SOURCE_LEFT_SENSOR = 0,
	TIE_SCREEN_SOURCE_RIGHT_SENSOR = 1,
};

static const char* const kTieScreenSourceNames[TIE_SCREEN_SOURCE_COUNT] = {
	"left_sensor",
	"right_sensor",
	"laser_recharge",
	"shield_recharge",
	"engine_power",
	"beam_recharge",
	"shields",
	"beam_level",
	"targeting_computer",
	"quad_lasers_left",
	"quad_lasers_right",
	"left_text_box",
	"right_text_box",
	"speed_throttle",
	"missiles",
	"name_time",
	"ship_count",
	"quad_lasers",
	"dual_lasers_left",
	"dual_lasers_right",
	"dual_lasers",
	"b_wing_lasers",
	"six_lasers",
	"six_lasers_left",
	"six_lasers_right",
	"shields_front",
	"shields_back",
	NULL,
	NULL,
	NULL,
	"text_radio",
	"text_system",
	"text_command",
	"target_name",
	"target_shields",
	"target_hull",
	"target_cargo",
	"target_systems",
	"target_distance",
	"target_subcomponent",
	"eight_lasers",
	"throttle_bar",
	"autosize_missiles_left",
	"autosize_missiles_right",
	"autosize_speed",
	"autosize_chaff",
	"autosize_name",
	"autosize_time",
	"autosize_missiles_both",
	"autosize_missiles_trimmed",
	"dual_laser_energy_left",
	"dual_laser_energy_right",
	"quad_laser_energy_left_up",
	"quad_laser_energy_left_down",
	"quad_laser_energy_right_up",
	"quad_laser_energy_right_down",
	"all_laser_energy",
};

/* Returns the source index of `name`, or -1. */
static inline int TieCockpitScreen_Find(const char* name) {
	for (int i = 0; name && i < TIE_SCREEN_SOURCE_COUNT; ++i)
		if (kTieScreenSourceNames[i] && strcmp(kTieScreenSourceNames[i], name) == 0)
			return i;
	return -1;
}

#endif /* TIE_REMASTER_FLIGHT_COCKPIT_SCREEN_SOURCES_H */
