#ifndef TIE_REMASTER_FLIGHT_REMASTERED_SPLIT_H
#define TIE_REMASTER_FLIGHT_REMASTERED_SPLIT_H

/* Divides the TFTC-C parts that hold two parts of the original, so that each can break off on its own: the rows of
 * kTieRemasteredShipSplits. */

#include <stdbool.h>
#include <stdint.h>

#include "aeron/asset/flight_model.h"

#ifdef __cplusplus
extern "C" {
#endif

/* How many parts are added to the model of `species`. */
uint32_t TieShipSplit_Count(uint16_t species);
/* Adds them to `model`, as read from the file and not fitted yet. An engine glow goes with its nozzle. False when the
 * model doesn't have the `parts` that the rows were made for, when it can't take more, or when out of memory; it is
 * unchanged then. */
bool TieShipSplit_Apply(uint16_t species, uint32_t parts, AeronFlightModel* model);

#ifdef __cplusplus
}
#endif

#endif
