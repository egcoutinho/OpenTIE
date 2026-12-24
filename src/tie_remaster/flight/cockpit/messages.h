#ifndef TIE_REMASTER_FLIGHT_COCKPIT_MESSAGES_H
#define TIE_REMASTER_FLIGHT_COCKPIT_MESSAGES_H

/* The game's messages as OpenXWA shows them: a line of text that floats near the top of the view. In Remastered mode
 * with the 3D cockpit it replaces the message bar at the bottom of the screen. The game still decides which message
 * shows, for how long and in what colours. */

#include <stdbool.h>
#include <stdint.h>

#include "aeron/scene/draw_list2d.h"

struct AeronCommandBuffer;
struct TieSnapshot;

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TieCockpitMessages TieCockpitMessages;

TieCockpitMessages* TieCockpitMessages_Create(void);
void TieCockpitMessages_Destroy(TieCockpitMessages* messages);

/* Makes the font for a flight target of `rt_w` x `rt_h` pixels. Call it once per frame, outside any render pass. It
 * does nothing in Classic mode or without the 3D cockpit option. */
void TieCockpitMessages_Prepare(TieCockpitMessages* messages, struct AeronCommandBuffer* cmd, int rt_w, int rt_h);

/* True when this frame's messages float instead of showing in the bar: in the 3D cockpit, in the view without a
 * cockpit and in the replay. The views and the craft that still have the 2D art keep the bar. */
bool TieCockpitMessages_Floating(const TieCockpitMessages* messages, const struct TieSnapshot* snap);

/* A value that changes when the text of a floating message does, or 0 when the messages don't float. */
uint64_t TieCockpitMessages_Hash(const TieCockpitMessages* messages, const struct TieSnapshot* snap);

/* Records this frame's message into `list`, a list for the flight target that has already begun. */
void TieCockpitMessages_Record(const TieCockpitMessages* messages, AeronDrawList2D* list,
							   const struct TieSnapshot* snap, int rt_w, int rt_h);

#ifdef __cplusplus
}
#endif

#endif
