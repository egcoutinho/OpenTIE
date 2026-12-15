#ifndef TIE_REMASTER_FLIGHT_REMASTERED_MODE_H
#define TIE_REMASTER_FLIGHT_REMASTERED_MODE_H

/* Remastered mode: one switch for everything it changes (the sky, the 3D
 * cockpit, and what comes next). Music is separate and has its own switch.
 *
 * Every Remastered feature asks TieRemasteredMode_Active() and keeps no on/off
 * state of its own. A switch bumps the generation; the flight renderer sees it
 * change and releases what the features loaded (TieFlightRenderer_
 * ApplyRemasteredMode in passes.c), so each feature reloads from the right
 * source. A new feature is configured in TieRemasteredMode_Configure and
 * released in that renderer function. */

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Called once at startup. `cache_dir` is the TFRemastered folder; `active` is
 * the starting state; `cockpit_3d` is the 3D cockpit debug option. The mode is
 * available only when the folder opens and holds remastered.yaml. */
void TieRemasteredMode_Configure(bool active, const char* cache_dir, bool cockpit_3d);

/* The TFRemastered folder can be used, so the mode can be switched. */
bool TieRemasteredMode_Available(void);
bool TieRemasteredMode_Active(void);

/* Does nothing when the mode is unavailable or already in that state. */
void TieRemasteredMode_SetActive(bool on);

/* Changes with every switch. */
unsigned TieRemasteredMode_Generation(void);

/* Closes every feature. Called once at exit. */
void TieRemasteredMode_Shutdown(void);

#ifdef __cplusplus
}
#endif

#endif
