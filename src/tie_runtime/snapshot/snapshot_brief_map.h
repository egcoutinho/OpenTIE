#ifndef TIE_RUNTIME_SNAPSHOT_BRIEF_MAP_H
#define TIE_RUNTIME_SNAPSHOT_BRIEF_MAP_H

/* Records what the map of the briefing screens draws (tie/player.c), so that the HD map can draw the same. The map calls
 * Begin and End around its own drawing. The snapshot copies the result out once per tick: the game draws the map again
 * only at each of its steps, and the ticks between two steps get how far the time is from one to the next. */

#include "tie_runtime/snapshot/snapshot_types.h"

#include <landru/rect.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The map draws its grid and its ships in `area` of the screen. */
void TieBriefMapSnapshot_Begin(const Rect* area);
void TieBriefMapSnapshot_End(void);

/* The map opens, with nothing drawn yet, or closes. */
void TieBriefMapSnapshot_Reset(void);

/* Copies the map into `out` while it is open and has drawn. */
void TieBriefMapSnapshot_Copy(TieBriefMapState* out);

#ifdef __cplusplus
}
#endif

#endif
