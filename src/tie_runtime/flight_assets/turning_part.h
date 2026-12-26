#ifndef TIE_RUNTIME_FLIGHT_ASSETS_TURNING_PART_H
#define TIE_RUNTIME_FLIGHT_ASSETS_TURNING_PART_H

#include "tie/tie.h"
#include "tie_runtime/flight_assets/model_types.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The parts of a Remastered ship that turn: S-foils, guns and antennas. What is drawn and what is hit both take the
 * angle from here, so they are always in the same place.
 *
 * Everything is in the original model's frame and units. A positive angle turns counterclockwise when the axis points at
 * you. */
typedef struct TieTurningPart {
	uint8_t part;     /* the number of the part in the drawn model */
	uint8_t original; /* the original's part that it stands for */
	TieModelVec3f pivot;
	/* At right angles to each other, and 1 long: what it turns about, where it faces at rest, and where it faces after a
	 * quarter turn. */
	TieModelVec3f axis, front, side;
	/* Where the original faces at rotation 0 and after a quarter turn. Both are 0 for a gun that the original has fixed:
	 * it only turns to its target. */
	TieModelVec3f original_front, original_side;
	/* Only for S-foils, or 0: the original's rotation when they are closed, and the angle of this part then. */
	uint8_t closed;
	float closed_angle;
} TieTurningPart;

/* The place of what the gunner of the original's part `original` shoots at, in the ship's frame. False when that part
 * has no gunner, or the gunner has no target. */
bool TieTurningPart_Target(const FlightObject* ship, uint8_t original, TieModelVec3f* target);

/* How far the part is turned, in radians. `rotation` is what the game stores for the original's part
 * (CraftData.mesh_rotation), and `target` is where its gunner aims, or NULL. */
float TieTurningPart_Angle(const TieTurningPart* part, uint8_t rotation, const TieModelVec3f* target);

/* Turns a point about the part's axis. */
TieModelVec3f TieTurningPart_Turn(const TieTurningPart* part, TieModelVec3f point, float angle);

#ifdef __cplusplus
}
#endif

#endif
