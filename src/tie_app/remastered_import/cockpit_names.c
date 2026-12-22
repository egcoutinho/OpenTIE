#include "tie_app/remastered_import/cockpit_names.h"

#include "tie_remaster/flight/cockpit/screen_sources.h"

#include <string.h>


static const char* const k_hudAreas[11] = {
	"left_sensor",       "right_sensor",      "shields",        "beam",
	"target_and_lasers", "left_text_box",     "right_text_box", "top_left",
	"top_right",         "text_radio_system", "text_command",
};

void TieRemasterCockpitNames_Fill(XwauNames* out) {
	memset(out, 0, sizeof *out);
	out->screen_sources = (XwauNameList) { kTieScreenSourceNames, 0, TIE_SCREEN_SOURCE_COUNT };
	out->hud_areas = (XwauNameList) { k_hudAreas, 0, 11 };
}
