#ifndef TIE_REMASTER_FLIGHT_INFLIGHT_MAP_H
#define TIE_REMASTER_FLIGHT_INFLIGHT_MAP_H

/* The in-flight map in Remastered mode: what the game's map room shows (snapshot flight_map), on the whole screen and
 * with TFTC's icons, which the import leaves in map/. The game still runs the map: it moves the camera, reads the keys
 * and decides what shows. */

#include <stdbool.h>

#include "aeron/render.h"
#include "tie_remaster/flight/map_art.h"

struct TieSnapshot;

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TieInflightMap TieInflightMap;

/* `art` must outlive the map. */
TieInflightMap* TieInflightMap_Create(TieMapArt* art);
void TieInflightMap_Destroy(TieInflightMap* map);

/* False in Classic mode, without the imported icons, or after Render failed: the original map shows then. */
bool TieInflightMap_Available(TieInflightMap* map);

/* Draws the map over all of `target`, of `width` x `height` pixels. `cmd` must have no active pass. */
bool TieInflightMap_Render(TieInflightMap* map, AeronCommandBuffer* cmd, AeronRenderTarget* target, int width,
						   int height, const struct TieSnapshot* snap);

#ifdef __cplusplus
}
#endif

#endif
