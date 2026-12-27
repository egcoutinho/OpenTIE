#ifndef TIE_REMASTER_FLIGHT_REMASTERED_DUST_H
#define TIE_REMASTER_FLIGHT_REMASTERED_DUST_H

/* Remastered mode: small streaks of dust around the camera, which show how fast the craft moves. It is OpenXWA's
 * speed effect (speed_effect.c). The dust stays in its place in the world and repeats every 165 m on each axis, so
 * the camera is always in a box of dust. It needs no file. The game's space debris option turns it off. */

#include "aeron/scene/scene3d.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TieFlightCamera TieFlightCamera;
typedef struct TieSnapshot TieSnapshot;

#define TIE_DUST_MAX_PARTICLES 1024

typedef struct TieRemasteredDustParams {
	float brightness; /* at full speed, 0 to 1; 0 turns the dust off */
	int particles;    /* how many streaks the box holds, 0 to TIE_DUST_MAX_PARTICLES */
} TieRemasteredDustParams;

void TieRemasteredDust_SetParams(const TieRemasteredDustParams* params);

/* Adds the streaks to this frame of `scene`. */
void TieRemasteredDust_Submit(AeronScene3D* scene, const TieSnapshot* snap, const TieFlightCamera* fcam);

/* Frees the picture. The next Submit makes it again. */
void TieRemasteredDust_Release(void);

#ifdef __cplusplus
}
#endif

#endif
