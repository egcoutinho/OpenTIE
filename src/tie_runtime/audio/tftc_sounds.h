#ifndef TIE_RUNTIME_AUDIO_TFTC_SOUNDS_H
#define TIE_RUNTIME_AUDIO_TFTC_SOUNDS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* TFTC-C's sound effects, which Remastered mode plays in flight instead of
 * the original ones. The game still decides when a sound plays, how loud it
 * is and on which side. This module picks TFTC-C's sound for it, by the ship
 * that makes it, and plays it through Aeron's mixer instead of iMUSE's, which
 * is 8-bit and plays four sounds at once. The files and their table,
 * sounds/sounds.tsv, are in the TFRemastered folder. */

/* Set by Remastered mode. Stops what plays and forgets the files, so they are
 * read again from the folder. */
void TieTftcSounds_SetEnabled(bool on);

/* The player's choice: TFTC-C's sounds or, also in Remastered mode, the original
 * ones. Stops what plays, and keeps the files. */
void TieTftcSounds_SetChosen(bool on);

/* Reads the files, so the first shot doesn't wait for them: when a mission
 * loads its sounds, and when the mode or the player's choice is switched on.
 * Does nothing when either is off or they are already read. */
void TieTftcSounds_Load(void);

/* The ships that blow up, which TFTC-C tells apart and the original doesn't.
 * TieTftcSounds_Play takes them as flight sounds. The game uses other numbers. */
enum {
	TIE_TFTC_EXPLOSION_UTILITY = 120,
	TIE_TFTC_EXPLOSION_FIGHTER = 121,
	TIE_TFTC_EXPLOSION_FREIGHTER = 122,
	TIE_TFTC_EXPLOSION_STARSHIP = 123,
};

/* Plays TFTC-C's version of flight sound `sound_id` (fsfx.c's numbers).
 * `species` is the ship that makes it, and `source` a number that tells the
 * makers apart. `level` is the original's volume at this distance, divided by
 * its full volume. `pan` is 0 (left) to 127 (right), and `priority` 0 to 127.
 * Returns false when the original sound has to play: the mode or the player's
 * choice is off, or TFTC-C has no such sound. */
bool TieTftcSounds_Play(uint16_t sound_id, uint8_t species, uint16_t source, float level, int pan, int priority);

/* Whether TFTC-C's sounds play and have one for a ship like this flying by.
 * It has them for more ships than TIE, such as shuttles and transports. */
bool TieTftcSounds_HasFlyBy(uint8_t species);

/* Plays the engine of the player's ship in a loop, or changes how it sounds
 * when it already plays. Call it once per game frame. `throttle` is 0 to 100,
 * and `level` the original's volume divided by its full volume. Returns false
 * when the original engine has to play, as TieTftcSounds_Play does. */
bool TieTftcSounds_PlayEngine(uint8_t species, int throttle, float level);
void TieTftcSounds_StopEngine(void);

/* Once per frame: follows the sound volume, and holds the sounds while the
 * game is paused. */
void TieTftcSounds_Update(void);
void TieTftcSounds_StopAll(void);

#ifdef __cplusplus
}
#endif

#endif
