#ifndef TIE_REMASTER_FLIGHT_REMASTERED_HULL_H
#define TIE_REMASTER_FLIGHT_REMASTERED_HULL_H

/* Reads the hull that shots and craft hit from the same file, and with the same fit, as the ship that is drawn. The
 * simulation asks for it when it loads a mission (tie_runtime/flight_assets/drawn_hull.h), whether or not the mode is
 * still on: a flight keeps the hulls that it started with. */

#include <stdbool.h>
#include <stdint.h>

#include "tie_runtime/flight_assets/drawn_hull.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A TieDrawnHullLoader. */
bool TieRemasteredHull_Load(uint16_t species, TieDrawnFace** faces, uint32_t* face_count);

#ifdef __cplusplus
}
#endif

#endif
