#ifndef TIE_REMASTER_FLIGHT_REMASTERED_TURNS_H
#define TIE_REMASTER_FLIGHT_REMASTERED_TURNS_H

/* How far the S-foils, guns and antennas of the Remastered ships are turned when they are drawn. The game only turns
 * them every 29 ticks, about 8 times a second, so here they glide from one angle to the next. What shots hit doesn't
 * glide: it is up to an eighth of a second ahead. */

#include "tie_remaster/flight/remastered_ships.h"

#ifdef __cplusplus
extern "C" {
#endif

struct TieSnapshot;
struct TieFlightObjectState;

/* The angles of `ship`'s turns for the craft `craft`, in radians. Asking again for the same snapshot gives the same
 * angles. */
void TieRemasteredTurns_Angles(const struct TieSnapshot* snapshot, const struct TieFlightObjectState* craft,
							   const TieRemasteredShip* ship, float out[TIE_SHIP_MAX_TURNS]);

#ifdef __cplusplus
}
#endif

#endif
