#ifndef TIE_RUNTIME_SNAPSHOT_FLIGHT_MAP_H
#define TIE_RUNTIME_SNAPSHOT_FLIGHT_MAP_H

/* Records what the in-flight map room draws (tie/maproom.c), so that the HD map
 * can draw the same. The room calls these next to its own drawing; the snapshot
 * copies the result out once per tick. */

#include "tie_runtime/snapshot/snapshot_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The room draws the map again: notes its camera and texts, and forgets the items of the previous drawing.
 * `focus_ref` is the object at the center of the map, and `view_mode` says which help text shows. */
void TieFlightMapSnapshot_Begin(uint16_t focus_ref, uint16_t view_mode);

/* The room draws an item, with the parameters of maproom_drawmapitem. */
void TieFlightMapSnapshot_NoteItem(uint16_t obj_idx, uint16_t focus_ref, char num_label);

/* The room opens, with nothing drawn yet, or closes. */
void TieFlightMapSnapshot_End(void);

/* Copies the map into `out` when the room is open and has drawn. */
void TieFlightMapSnapshot_Copy(TieFlightMapState* out);

#ifdef __cplusplus
}
#endif

#endif
