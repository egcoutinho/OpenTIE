#ifndef TIE_REMASTER_FLIGHT_REMASTERED_SHIPS_H
#define TIE_REMASTER_FLIGHT_REMASTERED_SHIPS_H

/* The TFTC-C ship models of Remastered mode, read from the TFRemastered folder (ships/<name>.glb).
 *
 * They are only drawn: collisions, hardpoints, the AI and the target box keep using the original model, which stays
 * loaded. Only the parts in tie_runtime/flight_assets/hit_parts.c are hit where they are drawn. A species with no
 * Remastered model, or whose file is missing or broken, is drawn with the original. */

#include <stdbool.h>
#include <stdint.h>

#include "aeron/scene/mesh.h"
#include "aeron/scene/scene3d.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A part of a TFTC-C model that stands for one of the original's: a gun, a launcher, an antenna or a shield dome. */
typedef struct TieRemasteredShipPart {
	uint16_t species;
	uint8_t part;     /* the number of the TFTC-C part */
	uint8_t original; /* the number of the original's part. When that one is gone, this one is hidden. */
	int16_t move[3];  /* takes it to the original's place, in OPT units: side, length, height */
	int16_t roll;     /* then turns it about the ship's length, in degrees, to stand on the hull there */
} TieRemasteredShipPart;

typedef struct TieRemasteredShip {
	AeronSceneMesh* mesh;
	/* Takes the TFTC-C model, which already has the original's size, to the original's place: row-major, metres, in
	 * the model frame. It goes on the right of the craft's own transform. */
	float local[16];
	float bound_radius; /* around the craft's origin, with `local` applied, in metres */
	/* Hides the parts that TFTC-C's default profile hides, or NULL when it hides none. */
	AeronSceneMeshTable* table;
	/* Those of this species, or none: remastered_ship_parts.h. */
	const TieRemasteredShipPart* parts;
	uint32_t part_count;
	float dock_lift; /* TieRemasteredShipEntry.dock_lift */
} TieRemasteredShip;

/* Loads the ship of `species` when Remastered mode is on and it wasn't tried yet. No render pass may be open. */
void TieRemasteredShips_Prepare(uint16_t species);

/* The loaded ship of `species`, or NULL: draw the original. */
const TieRemasteredShip* TieRemasteredShips_Get(uint16_t species);

/* Whether the folder has the model of every ship in hit_parts.c, so that the shots can count where it is drawn. */
bool TieRemasteredShips_HasHitParts(void);

/* Destroys the ships, so that the next Prepare loads them again. */
void TieRemasteredShips_Release(void);

#ifdef __cplusplus
}
#endif

#endif
