#ifndef TIE_RUNTIME_HOOKS_HYPERSPACE_JUMP_H
#define TIE_RUNTIME_HOOKS_HYPERSPACE_JUMP_H

#include <stdbool.h>
#include <stdint.h>

/* The clock of Remastered mode's hyperspace jump, whose picture is in
 * tie_remaster/flight/hyperspace.c. It follows the original's sequence
 * (anim_dohyperspace) and changes nothing in it: it says what to show, and
 * plays TFTC-C's sounds and the controller's rumble when the picture needs them.
 *
 * The jump starts when the ship accelerates, 2 seconds before the original's
 * streaks. The stars stretch for 2.5 seconds, and the tunnel lasts until the
 * ship arrives. */

typedef enum TieHyperspaceJumpPhase {
	TIE_HYPERSPACE_JUMP_NONE,
	TIE_HYPERSPACE_JUMP_ENTRY,
	TIE_HYPERSPACE_JUMP_TUNNEL,
} TieHyperspaceJumpPhase;

/* The length of the entry, in game ticks (236 per second), as in XWA. */
enum { TIE_HYPERSPACE_ENTRY_TICKS = 590 };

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

/* What to show now. `ticks` counts from the start of the phase. */
TieHyperspaceJumpPhase TieHyperspaceJump_Moment(uint16_t* ticks);

#endif
