#ifndef TIE_REMASTER_FLIGHT_COCKPIT_RETICLE_H
#define TIE_REMASTER_FLIGHT_COCKPIT_RETICLE_H

/* The reticle of the Remastered 3D cockpit, drawn the way OpenXWA draws it in a TFTC craft (hud.c
 * Hud_DrawReticle3D, hud_fixed.c fixed_emit_reticle_group): the ring, the in-range ring, and for each laser a
 * pip that sits towards its hardpoint and shows whether the laser is ready, and four plates that light up when
 * somebody aims at the player. Missiles are not drawn yet. */

#include "aeron/scene/draw_list2d.h"

struct TieSnapshot;
struct TieCockpitScreens;

#ifdef __cplusplus
extern "C" {
#endif

/* Records the reticle into `list` (a list for the flight target, already begun, `rt_w` x `rt_h` pixels). It draws
 * nothing when the pictures aren't loaded, or when the player isn't flying with the reticle visible. */
void TieCockpitReticle_Record(const struct TieCockpitScreens* screens, AeronDrawList2D* list,
							  const struct TieSnapshot* snap, int rt_w, int rt_h);

#ifdef __cplusplus
}
#endif

#endif
