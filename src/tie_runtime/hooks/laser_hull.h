#ifndef TIE_RUNTIME_HOOKS_LASER_HULL_H
#define TIE_RUNTIME_HOOKS_LASER_HULL_H

#include <stdbool.h>
#include <stdint.h>

/* Laser hits by ship shape (config flight.laser_hits: hull).
 *
 * Both original games test a laser against a small craft with a cube that is
 * bigger than most hulls and does not turn with the craft, so a shot between
 * the wings of a B-wing or over the canopy of an X-wing counts as a hit. With
 * this rule a laser of the player that hits the cube must also pass within
 * half a metre of the flight engine's model of the craft (in Remastered mode
 * that is still the TIE98 model, not the one on the screen). It only turns
 * hits into misses.
 *
 * Call these after collide_lasercraftcollide returned a hit: they read the
 * positions of the shot and of the target from the same globals. */

/* A shot in flight. Always false for warheads and for the shots of others. */
bool TieLaserHull_ShotMisses(uint16_t shot_obj_idx, uint16_t target_obj_idx);
/* A shot the player would fire now: laserxold is the muzzle, and the shot
 * appears shot_length ahead of it. */
bool TieLaserHull_AimMisses(uint16_t shooter_obj_idx, int32_t shot_speed, int32_t shot_length,
							uint16_t target_obj_idx);

#endif
