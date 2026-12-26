#ifndef TIE_REMASTER_FLIGHT_REMASTERED_SKY_H
#define TIE_REMASTER_FLIGHT_REMASTERED_SKY_H

/* Remastered-mode sky.
 *
 * Per-mission cube maps converted from the TFTC-C cubemaps live in the
 * TFRemastered cache folder:
 *
 *   skyboxes/missions.tsv   one line per mission, whitespace separated:
 *                           <key> <cube file> <yaw> <pitch> <roll> <intensity>
 *                           where <key> is "b<battle>m<mission>" (for example b1m1)
 *                           and the angles are degrees.
 *   skyboxes/<cube file>    a KTX2 cube (BC6H or RGBA16F), for example d-34-1.ktx2
 *
 * A mission with no line, or with a missing cube, keeps its original sky. */

#include <stdbool.h>

#include "aeron/vfs.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TieRemasteredSkyChoice {
	char key[16];      /* the mission that the sky belongs to, which is another one for a stand-in */
	char path[96];     /* relative to the cache folder, for example "skyboxes/d-34-1.ktx2" */
	float rotation[3]; /* yaw, pitch, roll in degrees, each in [0, 360) */
	float intensity;
} TieRemasteredSkyChoice;

/* Called once at startup by TieRemasteredMode_Configure. `cache_dir` is the
 * TFRemastered folder. Whether the sky is used follows Remastered mode
 * (remastered_mode.h): with the mode off, Find reports no sky. */
void TieRemasteredSky_Configure(const char* cache_dir);

/* The folder's file system, or NULL when it could not be opened. */
AeronVfs* TieRemasteredSky_Vfs(void);

/* `mission_name` is TieSnapshot.mission_name ("b1m3fm" gives the key "b1m3").
 * False means this mission has no Remastered sky. */
bool TieRemasteredSky_Find(const char* mission_name, TieRemasteredSkyChoice* out);

/* Closes the cache folder. Called once at exit. */
void TieRemasteredSky_Shutdown(void);

#ifdef __cplusplus
}
#endif

#endif
