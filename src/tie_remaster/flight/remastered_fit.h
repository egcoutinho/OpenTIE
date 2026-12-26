#ifndef TIE_REMASTER_FLIGHT_REMASTERED_FIT_H
#define TIE_REMASTER_FLIGHT_REMASTERED_FIT_H

/* Gives a TFTC-C ship the size and the place of the original, with the numbers of remastered_ship_table.h and
 * remastered_ship_parts.h. The drawing (remastered_ships.c) and the hull that shots and craft hit (remastered_hull.c)
 * both use it, so they are always the same shape. */

#include <stdint.h>

#include "aeron/asset/flight_model.h"
#include "aeron/scene/mesh.h"
#include "tie_runtime/flight_assets/turning_part.h"
#include "tie_remaster/flight/remastered_ship_table.h"
#include "tie_remaster/flight/remastered_ships.h"

#ifdef __cplusplus
extern "C" {
#endif

/* How one part moves after its ship has got its size. */
typedef struct TieShipFitMove {
	bool moves;
	float centre[2]; /* side and height of the point that it turns about, in metres */
	float cosine, sine;
	float move[3]; /* in metres */
} TieShipFitMove;

typedef struct TieShipFit {
	const TieRemasteredShipEntry* entry;
	const AeronFlightModel* model;
	/* The rows of remastered_ship_parts.h for this ship, or none. */
	const TieRemasteredShipPart* parts;
	uint32_t part_count;
	float size[3];     /* along the model's own axes */
	float bow, length; /* where the hull starts, and how long it is, in metres */
	TieShipFitMove moves[AERON_MAX_MESH_COMPONENTS];
} TieShipFit;

/* The entry of `species` in the ship table, or NULL. */
const TieRemasteredShipEntry* TieShipFit_Find(uint16_t species);
/* Prepares the fit of `model`, as the importer wrote it to `file` and TieShipSplit_Apply divided it. It keeps both
 * pointers, and reads the model's components, engine glows and bounds: change those only when the fit is done. */
void TieShipFit_Init(TieShipFit* fit, const TieRemasteredShipEntry* entry, const AeronFlightModel* model,
					 const char* file);
/* Takes a point of part `part` to the fitted ship, and turns its normal and tangent with the surface. The normal and
 * the tangent may both be NULL. Everything is in metres, along the model's own axes. */
void TieShipFit_Vertex(const TieShipFit* fit, uint32_t part, float pos[3], float normal[3], float tangent[3]);
/* The matrix that then turns the ship to the game's axes and moves it to its place: row-major, metres. */
void TieShipFit_Matrix(const TieRemasteredShipEntry* entry, float out[16]);
/* Takes a point of part `part`, in metres along the model's own axes, to the game's place and units. */
TieModelVec3f TieShipFit_Point(const TieShipFit* fit, uint32_t part, AeronFlightVec3 point);
/* Finds the parts that turn like those of `original`, the model that this ship replaces, and returns how many. They are
 * in the fitted ship: call it with the model as it was given to TieShipFit_Init. */
uint32_t TieShipFit_Turns(const TieShipFit* fit, const TieFlightModelView* original,
						  TieShipTurn out[TIE_SHIP_MAX_TURNS]);
/* The components that TFTC-C's default profile hides (spare cockpits, other droids, other wings), or NULL. */
const AeronFlightComponentSet* TieShipFit_HiddenParts(const AeronFlightModel* model);

#ifdef __cplusplus
}
#endif

#endif
