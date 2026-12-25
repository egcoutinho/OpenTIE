#ifndef TIE_REMASTER_FLIGHT_REMASTERED_SHIPS_H
#define TIE_REMASTER_FLIGHT_REMASTERED_SHIPS_H

/* The TFTC-C ship models of Remastered mode, read from the TFRemastered folder (ships/<name>.glb).
 *
 * They are only drawn: collisions, hardpoints, the AI and the target box keep using the original model, which stays
 * loaded. A species with no Remastered model, or whose file is missing or broken, is drawn with the original. */

#include <stdint.h>

#include "aeron/render.h"
#include "aeron/scene/mesh.h"
#include "aeron/scene/scene3d.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TieRemasteredShip {
	AeronSceneMesh* mesh;
	/* Takes the TFTC-C model to the original's place and size: row-major, metres, in the model frame. It goes on
	 * the right of the craft's own transform. */
	float local[16];
	float bound_radius; /* around the craft's origin, with `local` applied, in metres */
	/* Hides the parts that TFTC-C's default profile hides, or NULL when it hides none. */
	AeronSceneMeshTable* table;
} TieRemasteredShip;

/* Loads the ship of `species` when Remastered mode is on and it wasn't tried yet. No render pass may be open. */
void TieRemasteredShips_Prepare(AeronCommandBuffer* cmd, uint16_t species);

/* The loaded ship of `species`, or NULL: draw the original. */
const TieRemasteredShip* TieRemasteredShips_Get(uint16_t species);

/* Destroys the ships, so that the next Prepare loads them again. */
void TieRemasteredShips_Release(void);

#ifdef __cplusplus
}
#endif

#endif
