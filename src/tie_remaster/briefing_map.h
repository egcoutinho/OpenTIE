#ifndef TIE_REMASTER_BRIEFING_MAP_H
#define TIE_REMASTER_BRIEFING_MAP_H

/* The inside of the briefing's map in Remastered mode: the grid, the ships, their highlights and the texts of the
 * snapshot's brief_map, with TFTC's icons. The rest of the screen is a restored one. The game moves the map 12.5 times
 * per second; this draws it between its last two steps, so that it moves in every frame. */

#include "aeron/scene/draw_list2d.h"
#include "tie_remaster/flight/map_art.h"

struct TieSnapshot;

#ifdef __cplusplus
extern "C" {
#endif

/* Adds the map to `list`, whose target has `width` x `height` pixels. `art` must be loaded. */
void TieBriefingMap_Draw(const TieMapArt* art, AeronDrawList2D* list, int width, int height,
						 const struct TieSnapshot* snap);

#ifdef __cplusplus
}
#endif

#endif
