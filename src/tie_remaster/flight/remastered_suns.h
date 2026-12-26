#ifndef TIE_REMASTER_FLIGHT_REMASTERED_SUNS_H
#define TIE_REMASTER_FLIGHT_REMASTERED_SUNS_H

/* The suns of the Remastered skies, drawn as OpenXWA does: an animated star, and the lens flare of the brightest one.
 *
 *   skyboxes/suns.tsv   one line per sun, whitespace separated:
 *                       <key> <x> <y> <z> <size> <red> <green> <blue>
 *                       where <key> is as in missions.tsv, x y z is the direction to the sun in the world, size is
 *                       1 for a picture 21.5 degrees wide, and the colour is that of the rays (sRGB, 0 to 1).
 *                       The sun that lights a mission is its first.
 *
 * An import without the file, or a mission without a line, shows no sun and keeps the original light. */

#include "aeron/scene/scene3d.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Loads the suns that belong to the sky `key` (TieRemasteredSkyChoice.key). */
void TieRemasteredSuns_Load(const char* key);

/* Forgets them, when the sky is released. */
void TieRemasteredSuns_Clear(void);

/* The direction to the sun that lights the ships, or NULL when no sun is loaded. */
const float* TieRemasteredSuns_LightDirection(void);

/* Adds the suns and the flare to this frame of `scene`. Call it only when the sky is drawn. `camera_pos` is the scene
 * camera's position, and `seconds` moves the rays. */
void TieRemasteredSuns_Submit(AeronScene3D* scene, const float camera_pos[3], double seconds);

#ifdef __cplusplus
}
#endif

#endif
