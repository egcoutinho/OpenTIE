#ifndef TIE_RUNTIME_FLIGHT_ASSETS_DRAWN_HULL_H
#define TIE_RUNTIME_FLIGHT_ASSETS_DRAWN_HULL_H

#include "tie/tie.h"
#include "tie_runtime/flight_assets/model_types.h"
#include "tie_runtime/flight_assets/turning_part.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The hull of a big ship as Remastered mode draws it, for what hits it: shots, other craft, and the AI that looks for
 * a free way.
 *
 * Only the shape is new. A hit still counts for a part of the original model, with its hit points: a drawn gun stands
 * for the original's gun, and anywhere else it is the original part nearest to the spot. TieFlightTiming_RemasteredHits()
 * tells whether a flight uses these hulls. Smaller craft, up to TIE_DRAWN_HULL_MIN_EXTENT, are hit in a cube and have
 * none. */

/* collide_lasercraftcollide and static_laserstaticcollide test bigger objects against their polygons. */
#define TIE_DRAWN_HULL_MIN_EXTENT 1400
#define TIE_DRAWN_HULL_NO_PART 0xFFu

typedef struct TieDrawnFace {
	/* In the original model's frame and units. The side that is drawn is the one where the corners go around
	 * counterclockwise. */
	TieModelVec3f corners[3];
	uint8_t part; /* the original part that this face stands for, or TIE_DRAWN_HULL_NO_PART */
	uint8_t piece; /* the part of the drawn model: some originals have one on each side of the ship */
} TieDrawnFace;

typedef struct TieDrawnModel {
	TieDrawnFace* faces; /* those of a piece follow each other */
	uint32_t face_count;
	TieTurningPart* turns; /* the pieces that turn; `faces` has them at rest */
	uint32_t turn_count;
} TieDrawnModel;

/* Gives the model of the ship that is drawn for `original`, in memory that the caller frees. False when it is drawn
 * with the original, or can't be read. */
typedef bool (*TieDrawnHullLoader)(const TieFlightModelView* original, TieDrawnModel* model);

typedef struct TieDrawnHull TieDrawnHull;

/* Set by Remastered mode. */
void TieDrawnHull_SetLoader(TieDrawnHullLoader loader);
/* The hull for `original`, loaded the first time, or NULL when shots and craft hit the original one. It keeps pointing
 * to `original`. */
const TieDrawnHull* TieDrawnHull_Get(const TieFlightModelView* original);
/* Drops all hulls. The model cache calls it before it drops the models. */
void TieDrawnHull_ReleaseAll(void);

/* The original model, except that the parts with a drawn counterpart have the box and corners of the nearest one, and that
 * the bounds of mesh 0 hold the whole hull (only static objects read those). */
const TieFlightModelView* TieDrawnHull_View(const TieDrawnHull* hull);

/* Moves a point from `start` to `end`, in the ship's frame. Returns the original part that it hits first, counted from
 * 1, and how far along the way in *fraction; or 0. Only the drawn side of a face counts, so whatever starts inside the
 * ship can leave it. A ship that turned since the last step may have moved its hull over `start`, by `turned` units at
 * most: a face still counts when `start` is that far behind it. `ship` tells which parts are gone and where the guns
 * point; NULL for an object that has no such state. */
int TieDrawnHull_Sweep(const TieDrawnHull* hull, const FlightObject* ship, const TieModelVec3f* start,
					   const TieModelVec3f* end, float turned, float* fraction);

#ifdef __cplusplus
}
#endif

#endif
