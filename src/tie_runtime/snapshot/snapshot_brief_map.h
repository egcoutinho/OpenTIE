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

/* Gives the HD pictures of the maps' screens the fades of the original ones, where the game's own state doesn't. */
void TieBriefMapSnapshot_CaptureFade(TieFadeState* out);

/* Copies the palette for the restored screens. While one of the maps' screens fades in, it is the one that the fade ends
 * with: the game draws the screen once before the fade, and the HD picture darkens it by itself. */
void TieBriefMapSnapshot_CapturePalette(const TieFadeState* fade, const uint32_t palette[256], uint32_t out[256]);

#ifdef __cplusplus
}
#endif

#endif
