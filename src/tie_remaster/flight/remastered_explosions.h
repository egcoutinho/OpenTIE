#ifndef TIE_REMASTER_FLIGHT_REMASTERED_EXPLOSIONS_H
#define TIE_REMASTER_FLIGHT_REMASTERED_EXPLOSIONS_H

/* Remastered-mode explosions.
 *
 * The importer turns TFTC-C's explosion image groups into flat flipbooks (Aeron's flat flipbook format: pictures
 * with a flow from each to the next, so they blend along their motion). They live in the TFRemastered folder:
 *
 *   explosions/explosions.tsv   one line for each species of the original's effects, whitespace separated:
 *                               <species> <flipbook name> <size scale>
 *                               and one for each kind of particle, which starts with its name:
 *                               trail <flipbook name> <size scale>    the glow that fire is made of
 *                               sparks <flipbook name> <size scale>   the sparks of a part that broke off
 *   explosions/<name>.yaml      the flipbook, with <name>_colour.ktx2 and <name>_flow.ktx2
 *
 * A species with no line, or whose flipbook does not load, keeps the original game's sprite. */

#include <stdbool.h>
#include <stdint.h>

#include "aeron/scene/flipbook_pool.h"
#include "aeron/scene/particles.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The index, in the pool, of the flipbook for `species`, and its size scale. Returns -1 when Remastered mode is
 * off, the species has no flipbook, or the pool could not be loaded. The pool is loaded on first use, which needs
 * the render device. */
int TieRemasteredExplosions_Flipbook(uint8_t species, float* scale);

/* Loads the pool now, if Remastered mode is on and it is not loaded yet: call it outside a render pass, so the
 * first explosion does not have to. Returns whether a pool is loaded. */
bool TieRemasteredExplosions_Prepare(void);

/* The pool, or NULL when nothing is loaded. */
const AeronFlipbookPool* TieRemasteredExplosions_Pool(void);

typedef enum TieParticleKind { TIE_PARTICLE_FIRE, TIE_PARTICLE_SPARK, TIE_PARTICLE_KINDS } TieParticleKind;

/* The ring that holds the particles of every kind, or NULL when the folder has none. It is destroyed with the pool. */
AeronParticleRing* TieRemasteredExplosions_TrailRing(void);

/* The index of a kind's look in that ring, or -1 when the folder doesn't have it. `clip_s` gets how long its
 * flipbook lasts, in seconds. */
int TieRemasteredExplosions_Look(TieParticleKind kind, float* clip_s);

/* Destroys the pool, so the next use loads it again from the folder. Called when Remastered mode is switched,
 * and at exit. */
void TieRemasteredExplosions_Release(void);

#ifdef __cplusplus
}
#endif

#endif
