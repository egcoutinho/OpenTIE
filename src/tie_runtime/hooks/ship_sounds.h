#ifndef TIE_RUNTIME_HOOKS_SHIP_SOUNDS_H
#define TIE_RUNTIME_HOOKS_SHIP_SOUNDS_H

#include <stdbool.h>
#include <stdint.h>

/* Sounds of the other ships that the original doesn't have and TFTC-C does.
 * They change nothing in the game. */

/* The hum of the big ships near the player and the wash of their engines. XWA's
 * wash also damages the craft in it, and this one doesn't. Call it once per
 * game frame. */
void TieShipSounds_Update(void);

/* A ship that ends its arrival from hyperspace, or that leaves. */
void TieShipSounds_Jump(uint16_t obj_idx, bool arriving);

#endif
