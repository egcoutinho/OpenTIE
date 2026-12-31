#include "tie_runtime/hooks/hyperspace_jump.h"

#include "tie/fsfx.h"
#include "tie/tie.h"
#include "tie_runtime/audio/tftc_sounds.h"
#include "tie_runtime/input/rumble.h"

#include <string.h>

/* The flight sounds of the jump (fsfx.c's numbers). */
#define JUMP_SOUND_START 0x30
#define JUMP_SOUND_ZOOM 0x31
#define JUMP_SOUND_END 0x32

/* hyperticks when a ship that is already level accelerates, and when every object of the mission is removed: the stretch
 * of the scene must be complete by then. */
#define JUMP_ACCELERATE_AT 708
#define JUMP_OBJECTS_GONE_AT 1180
/* hyperticks when the outside view starts: the tunnel must be there by then. */
#define JUMP_OUTSIDE_AT 1652
/* A jump that is blocked runs backward this many times faster. */
#define JUMP_UNDO_SPEED 6

static struct {
	bool enabled;
	bool decided; /* whether this jump shows; it doesn't change on the way */
	bool running;
	bool undoing;
	bool plays_sounds;
	bool zoom_played;
	bool leaving; /* the exit has started */
	bool accelerating; /* at the start */
	int32_t began;     /* hyperticks then */
	int32_t start;     /* hyperticks at the first moment of the entry; it can be before `began` */
	int32_t ticks;     /* of the entry and the tunnel */
} s_jump;

/* The jump at the start of a mission. */
static struct {
	bool known;
	bool turned; /* the ship lies as in the mission, and the mission comes next */
	uint8_t backdrop;
	int16_t roll, pitch, heading;
} s_start;

static void TieHyperspaceJump_Stop(void) {
	const bool enabled = s_jump.enabled;
	memset(&s_jump, 0, sizeof s_jump);
	s_jump.enabled = enabled;
}

void TieHyperspaceJump_SetEnabled(bool on) { s_jump.enabled = on; }

void TieHyperspaceJump_Reset(void) {
	TieHyperspaceJump_Stop();
	memset(&s_start, 0, sizeof s_start);
}

bool TieHyperspaceJump_Running(void) { return s_jump.running && !s_jump.undoing; }

bool TieHyperspaceJump_PlaysSounds(void) { return TieHyperspaceJump_Running() && s_jump.plays_sounds; }

/* `accelerating`: the ship still flies in the mission. Otherwise the original's sequence is already past the start of
 * the jump, as in the arrival at the start of a mission, and has played its sound and rumble. */
static void TieHyperspaceJump_Begin(bool accelerating) {
	TieHyperspaceJump_Stop();
	s_jump.decided = true;
	if (!s_jump.enabled)
		return;
	s_jump.running = true;
	s_jump.accelerating = accelerating;
	s_jump.began = hyperticks;
	/* Without the acceleration there is no time for the whole entry before the outside view: its slow beginning is left
	 * out. */
	const int32_t latest = JUMP_OUTSIDE_AT - TIE_HYPERSPACE_ENTRY_TICKS;
	s_jump.start = accelerating ? JUMP_ACCELERATE_AT : hyperticks < latest ? hyperticks : latest;
	/* TFTC-C's sounds are made for this entry. The original's are not, and stay where they were. */
	s_jump.plays_sounds = TieTftcSounds_Active() && hyperspaceflag <= 3;
	if (!accelerating)
		return;
	if (s_jump.plays_sounds)
		fsfx_triggersfx(JUMP_SOUND_START, 0xFFFF);
	TieRumble_Play(TIE_RUMBLE_HYPER_OUT);
}

/* The jump was blocked, or the pilot ejected: the stars go back to their places. */
static void TieHyperspaceJump_Undo(void) {
	if (!s_jump.undoing) {
		s_jump.undoing = true;
		if (s_jump.ticks > TIE_HYPERSPACE_ENTRY_TICKS)
			s_jump.ticks = TIE_HYPERSPACE_ENTRY_TICKS;
		if (s_jump.plays_sounds)
			TieTftcSounds_FadeOut(JUMP_SOUND_START);
		TieRumble_Cancel(TIE_RUMBLE_HYPER_OUT);
	}
	s_jump.ticks -= JUMP_UNDO_SPEED * (int32_t)frameticks;
	if (s_jump.ticks <= 0)
		TieHyperspaceJump_Stop();
}

/* The moment of the picture. A ship that takes longer to level accelerates late, and the scene then stretches faster, to
 * be complete when the objects are removed. */
static int32_t TieHyperspaceJump_Ticks(void) {
	const int32_t now = hyperticks;
	if (s_jump.accelerating && now < JUMP_OBJECTS_GONE_AT)
		return (now - s_jump.began) * (JUMP_OBJECTS_GONE_AT - JUMP_ACCELERATE_AT) /
			   (JUMP_OBJECTS_GONE_AT - s_jump.began);
	return now - s_jump.start;
}

void TieHyperspaceJump_Update(void) {
	/* A replay ends while the ship accelerates, so it stays as it was. */
	if (replayviewmode) {
		TieHyperspaceJump_Stop();
		return;
	}
	/* Phase 1 levels the ship first: hyperabortflag is 1 until it accelerates. */
	const bool accelerating = hyperspaceflag == 1 && !hyperabortflag;
	const bool gone = hyperspaceflag >= 3 && hyperspaceflag <= 5;
	if (accelerating || gone) {
		if (!s_jump.decided)
			TieHyperspaceJump_Begin(accelerating);
	} else if (hyperspaceflag == 6 || s_jump.leaving) {
		TieHyperspaceJump_Stop();
	} else if (hyperspaceflag != 2) {
		s_jump.decided = false;
		if (s_jump.running)
			TieHyperspaceJump_Undo();
		return;
	}
	if (!s_jump.running)
		return;

	/* hyperticks goes back a few ticks when a phase ends. */
	const int32_t ticks = TieHyperspaceJump_Ticks();
	if (ticks > s_jump.ticks)
		s_jump.ticks = ticks;
	if (!s_jump.leaving && hyperspaceflag == 5 && hyperticks >= TIE_HYPERSPACE_EXIT_AT) {
		s_jump.leaving = true;
		if (s_jump.plays_sounds)
			fsfx_triggersfx(JUMP_SOUND_END, 0xFFFF);
		TieRumble_Play(TIE_RUMBLE_HYPER_IN);
	}
	if (!s_jump.plays_sounds)
		return;
	if (!s_jump.zoom_played && s_jump.ticks >= TIE_HYPERSPACE_ENTRY_TICKS) {
		s_jump.zoom_played = true;
		fsfx_triggersfx(JUMP_SOUND_ZOOM, 0xFFFF);
	}
}

TieHyperspaceJumpPhase TieHyperspaceJump_Moment(uint16_t* ticks, uint16_t* tunnel_ticks) {
	*ticks = *tunnel_ticks = 0;
	if (!s_jump.running)
		return TIE_HYPERSPACE_JUMP_NONE;
	if (s_jump.undoing || s_jump.ticks < TIE_HYPERSPACE_ENTRY_TICKS) {
		*ticks = (uint16_t)s_jump.ticks;
		return TIE_HYPERSPACE_JUMP_ENTRY;
	}
	*tunnel_ticks = (uint16_t)(s_jump.ticks - TIE_HYPERSPACE_ENTRY_TICKS);
	if (!s_jump.leaving) {
		*ticks = *tunnel_ticks;
		return TIE_HYPERSPACE_JUMP_TUNNEL;
	}
	*ticks = (uint16_t)(hyperticks - TIE_HYPERSPACE_EXIT_AT);
	return TIE_HYPERSPACE_JUMP_EXIT;
}

/* The jump is under way, and its picture is on the screen. */
static bool TieHyperspaceJump_Visible(void) { return s_jump.enabled && TieHyperspaceJump_Running(); }

bool TieHyperspaceJump_ShowsExit(void) { return s_jump.leaving && TieHyperspaceJump_Visible(); }

uint8_t TieHyperspaceJump_Backdrop(void) {
	if (!TieHyperspaceJump_Visible())
		return 0;
	return s_start.known ? s_start.backdrop : (uint8_t)hypertemp1;
}

void TieHyperspaceJump_KeepStart(void) {
	s_start.known = true;
	s_start.turned = false;
	s_start.backdrop = drawbackdropflag;
	s_start.roll = pstate.player->roll;
	s_start.pitch = pstate.player->pitch;
	s_start.heading = pstate.player->heading;
}

void TieHyperspaceJump_FaceMission(void) {
	const bool turn = s_start.known && TieHyperspaceJump_Visible();
	if (turn == s_start.turned)
		return;
	s_start.turned = turn;
	/* The original flies straight along the y axis, where its streaks are. */
	pstate.player->roll = turn ? s_start.roll : 0;
	pstate.player->pitch = turn ? s_start.pitch : 0x4000;
	pstate.player->heading = turn ? s_start.heading : 0;
	pstate.player->orient_dirty = 1;
	pstate.player->move_dirty = 1;
	pstate.player_craft->orient_pitch = (uint16_t)pstate.player->pitch;
}

bool TieHyperspaceJump_SkipsArrival(void) { return s_start.turned; }
