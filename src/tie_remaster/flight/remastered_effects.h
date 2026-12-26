#ifndef TIE_REMASTER_FLIGHT_REMASTERED_EFFECTS_H
#define TIE_REMASTER_FLIGHT_REMASTERED_EFFECTS_H

/* TFTC-C's effect pictures of Remastered mode, read from the TFRemastered folder (cockpits/effects).
 *
 * The animated materials of the 3D cockpits and the ships, the hull wear of the ships and the blast marks take their
 * pictures from here. A scene has only one atlas, so all of them share this one. What uses it must be destroyed before
 * it is. */

#include <stdbool.h>

#include "aeron/scene/effect_atlas.h"
#include "aeron/scene/scene3d.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Call it once at the start of each frame, before anything is loaded. */
void TieRemasteredEffects_BeginFrame(void);

/* Loads the pictures that are always needed when Remastered mode is on and they weren't tried yet. No render pass may
 * be open. Returns true only when it has just loaded them. */
bool TieRemasteredEffects_Prepare(void);

/* The atlas, or NULL when Remastered mode is off. */
AeronEffectAtlas* TieRemasteredEffects_Atlas(void);

/* The list of the blast marks' pictures, or NULL when it isn't loaded. */
const AeronEffectData* TieRemasteredEffects_Data(void);

/* Gives the atlas to `scene`. Call it on every frame, so that the scene never keeps a destroyed one. */
void TieRemasteredEffects_SetScene(AeronScene3D* scene);

/* Destroys the atlas, so that the next use loads it again. */
void TieRemasteredEffects_Release(void);

#ifdef __cplusplus
}
#endif

#endif
