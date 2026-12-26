#ifndef TIE_REMASTER_FLIGHT_REMASTERED_BOLTS_H
#define TIE_REMASTER_FLIGHT_REMASTERED_BOLTS_H

/* The TFTC-C laser bolts and warheads of Remastered mode, read from the TFRemastered folder (ships/bolts/<name>.glb).
 * They are drawn, and light the scene, as OpenXWA does it. A shot whose model is missing keeps the original one. */

#include <stdbool.h>
#include <stdint.h>

#include "aeron/scene/mesh.h"
#include "aeron/scene/scene3d.h"

#ifdef __cplusplus
extern "C" {
#endif

struct TieFlightObjectState;

/* TFTC-C's bolts have up to 18 colours, but no craft fires one above this. */
#define TIE_REMASTERED_BOLT_COLOURS 13

typedef struct TieRemasteredBolt {
	AeronSceneMesh* mesh;
	float bound_radius; /* around the shot's position, in metres */
	float width;		/* the bolt is drawn this many times as wide as its model */
	bool warhead;
	/* AeronSceneMeshInstance.variant for each colour number of TFTC-C: only the colours in use are uploaded. */
	uint8_t variants[TIE_REMASTERED_BOLT_COLOURS];
} TieRemasteredBolt;

/* Loads the bolt of `species` when Remastered mode is on and it wasn't tried yet. No render pass may be open. */
void TieRemasteredBolts_Prepare(uint16_t species);

/* The loaded bolt of `species`, or NULL: draw the original. */
const TieRemasteredBolt* TieRemasteredBolts_Get(uint16_t species);

/* The variant of the mesh in the colour that TFTC-C gives the craft that fired `shot`. */
uint32_t TieRemasteredBolts_Variant(const TieRemasteredBolt* bolt, const struct TieFlightObjectState* shot);

/* The light of a shot at `position`, in scene units. A laser bolt's comes from its model. TFTC-C's warheads have none:
 * they shine along their length with `warhead_color`, a linear colour times the original game's intensity. Returns
 * false when the shot has no Remastered model. */
bool TieRemasteredBolts_Light(const struct TieFlightObjectState* shot, const float position[3],
							  const float warhead_color[3], AeronSceneLight* out);

/* Sets how bright `scene`, whose picture is `height` pixels high, draws the bolts. Call it before AeronScene_Render. */
void TieRemasteredBolts_ConfigureScene(AeronScene3D* scene, int height);

/* Destroys the bolts, so that the next Prepare loads them again. */
void TieRemasteredBolts_Release(void);

#ifdef __cplusplus
}
#endif

#endif
