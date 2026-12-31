#include "tie_runtime/snapshot/snapshot_brief_map.h"

#include "tie_runtime/snapshot/capture_views.h"
#include "tie_runtime/snapshot/snapshot_internal.h"
#include "tie_runtime/timing/sim_clock.h"

#include <landru/timer.h>

#include <stdbool.h>
#include <string.h>

static TieBriefMapState s_map;
static uint64_t s_drawn_us; /* when the game drew the step `now` */

void TieBriefMapSnapshot_Reset(void) { memset(&s_map, 0, sizeof s_map); }

void TieBriefMapSnapshot_Begin(const Rect* area) {
	s_map.left = area->left;
	s_map.top = area->top;
	s_map.right = area->right;
	s_map.bottom = area->bottom;
	s_map.first_z = TieSnapshotBuilder_NextEmitZ();
}

/* Whether the HD map has something to draw between the two steps. */
static bool Moves(const TieBriefMapStep* before, const TieBriefMapStep* now) {
	enum { HIGHLIGHT_STEPS = 12 }; /* player_Draw_Map_Zoom draws the same from this one on */
	if (before->time == now->time)
		return false;
	bool moves = before->center_x != now->center_x || before->center_y != now->center_y ||
				 before->scale_x != now->scale_x || before->scale_y != now->scale_y;
	for (int i = 0; i < TIE_BRIEF_MAP_SLOTS; ++i)
		moves = moves || (before->targets[i].state >= 0 && before->targets[i].state < HIGHLIGHT_STEPS);
	return moves;
}

void TieBriefMapSnapshot_End(void) {
	s_map.before = s_map.now;
	TieRecoveredMap_ReadBriefMap(&s_map);
	/* Each step adds 1 to the script's time. After a jump, or while the map is stopped, there is nothing between the two
	 * steps. The first step puts the map in its first place, wherever it was before. */
	if (!s_map.active || s_map.before.time < 1 || s_map.now.time != s_map.before.time + 1)
		s_map.before = s_map.now;
	s_map.moves = Moves(&s_map.before, &s_map.now);
	s_map.progress = 0.0f;
	s_map.end_z = TieSnapshotBuilder_NextEmitZ();
	s_map.active = s_map.drawn = 1;
	s_drawn_us = TieSimClock_NowUs();
}

void TieBriefMapSnapshot_Copy(TieBriefMapState* out) {
	if (!s_map.active)
		return;
	/* Counted from the drawing of the step. The game's own frame timer starts before it, by the wait for the screen, and
	 * would stop the map at each step. */
	const uint64_t passed = TieSimClock_NowUs() - s_drawn_us, period = xtimer_Frame_Period_Us();
	s_map.progress = passed < period ? (float)passed / (float)period : 1.0f;
	*out = s_map;
	s_map.drawn = 0;
}
