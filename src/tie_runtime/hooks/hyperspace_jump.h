#ifndef TIE_RUNTIME_HOOKS_HYPERSPACE_JUMP_H
#define TIE_RUNTIME_HOOKS_HYPERSPACE_JUMP_H

#include <stdbool.h>
#include <stdint.h>

/* The clock of Remastered mode's hyperspace jump, whose picture is in
 * tie_remaster/flight/hyperspace.c. It follows the original's sequence
 * (anim_dohyperspace): it says what to show, and plays TFTC-C's sounds and the
 * controller's rumble when the picture needs them.
 *
 * The jump starts when the ship accelerates, 2 seconds before the original's
 * streaks. The stars stretch for 2.5 seconds, and the tunnel lasts until the
 * last second in the cockpit, when the ship comes out of it.
 *
 * At the start of a mission the ship comes out into the mission itself, so the
 * original's arrival seen from outside is left out there. */

typedef enum TieHyperspaceJumpPhase {
	TIE_HYPERSPACE_JUMP_NONE,
	TIE_HYPERSPACE_JUMP_ENTRY,
	TIE_HYPERSPACE_JUMP_TUNNEL,
	TIE_HYPERSPACE_JUMP_EXIT,
} TieHyperspaceJumpPhase;

/* The lengths of the entry and the exit, in game ticks (236 per second), as in XWA. */
enum { TIE_HYPERSPACE_ENTRY_TICKS = 590, TIE_HYPERSPACE_EXIT_TICKS = 236 };
/* hyperticks when the exit starts. It ends with the last view from the cockpit, at 2360. */
enum { TIE_HYPERSPACE_EXIT_AT = 2124 };

/* Whether the next jump shows: Remastered mode is on, and its picture can be drawn and is on the screen. Off, the
 * original's sequence plays with its own sounds and rumble. A jump that is under way goes on as it began. */
void TieHyperspaceJump_SetEnabled(bool on);

/* Forgets a jump that is under way: a mission is loading. */
void TieHyperspaceJump_Reset(void);

/* Call it once per game frame, after the original's sequence. */
void TieHyperspaceJump_Update(void);

/* Whether the jump shows now. It has then started the controller's rumble. */
bool TieHyperspaceJump_Running(void);
/* Whether it also plays the sounds, instead of the original's sequence. */
bool TieHyperspaceJump_PlaysSounds(void);

/* What to show now. `ticks` counts from the start of the phase, and `tunnel_ticks` from the start of the tunnel, whose
 * clock goes on in the exit. */
TieHyperspaceJumpPhase TieHyperspaceJump_Moment(uint16_t* ticks, uint16_t* tunnel_ticks);

/* Whether the exit shows now, and not the original's picture (the Tab key changes it at any time). */
bool TieHyperspaceJump_ShowsExit(void);
/* What drawbackdropflag has to be during the exit: the mission's own value, or 0 for the original's picture. */
uint8_t TieHyperspaceJump_Backdrop(void);

/* For the jump at the start of a mission. The original turns the ship to fly along the y axis, and the mission starts
 * with the ship's own direction. The exit has to show the sky of that direction, or the sky would change when the
 * mission starts. */

/* Keeps the direction of the player's ship and drawbackdropflag, before the original changes them. */
void TieHyperspaceJump_KeepStart(void);
/* Turns the ship as in the mission, or back for the original's picture. Call it in each frame of the last view from the
 * cockpit. When that view starts, the tunnel hides the turn. */
void TieHyperspaceJump_FaceMission(void);
/* Whether the mission starts at the end of the exit, without the arrival seen from outside. */
bool TieHyperspaceJump_SkipsArrival(void);

#endif
