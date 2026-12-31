#ifndef TIE_REMASTER_FLIGHT_COCKPIT3D_H
#define TIE_REMASTER_FLIGHT_COCKPIT3D_H

/* Remastered-mode 3D cockpit.
 *
 * Draws a cooked .glb cockpit (converted offline from the TFTC-C cockpit
 * models into the TFRemastered cache folder) as a scene mesh instance fixed
 * to the player's craft. While it is drawn, the 2D cockpit art is replaced by
 * the framebuffer-level flight HUD (the same output as the "cockpit off"
 * view). Any problem loading the model leaves the 2D cockpit in place.
 *
 * Needs the HD scene backend (TIE98 flight). Drawn only while Remastered mode
 * is active (remastered_mode.h); `enabled` below is the debug option. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct AeronCommandBuffer;
struct AeronScene3D;
struct AeronSceneCamera;
struct AeronSceneScreenFrame;
struct TieSnapshot;
struct TieCameraState;

#ifdef __cplusplus
extern "C" {
#endif

/* Called once at startup. `cache_dir` is the TFRemastered cache folder. */
void TieFlightCockpit3d_Configure(bool enabled, const char* cache_dir);

/* Whether the pilot's head sways with the craft's turns and speed. On by default; it applies at once. */
void TieFlightCockpit3d_SetHeadSway(bool on);

/* True in Remastered mode with the 3D cockpit option on, whatever the view or the craft. */
bool TieFlightCockpit3d_Enabled(void);

/* True when this frame's cockpit view is drawn in 3D instead of as 2D art. */
bool TieFlightCockpit3d_Active(const struct TieSnapshot* snap);

/* True when this frame has Remastered mode's HUD: on the screens of the 3D cockpit, or, in the view without a cockpit
 * (the "." key), on the screen itself. Both views have the same camera and reticle. */
bool TieFlightCockpit3d_ModernHud(const struct TieSnapshot* snap);

/* The pilot's eye in the cockpit model's frame, in metres (x right, y backward, z up). False without a cockpit. */
bool TieFlightCockpit3d_EyeMeters(const struct TieSnapshot* snap, float eye[3]);

/* How far from the eye the loaded cockpit model reaches, in scene units, or 0 when the cockpit isn't drawn in 3D.
 * Anything nearer than this in the scene's depth is the cockpit. */
float TieFlightCockpit3d_ExtentUnits(const struct TieSnapshot* snap);

/* With Remastered mode's HUD (ModernHud), makes `camera` look through the whole output
 * with the cockpit's own field of view instead of the classic cockpit window,
 * with the forward axis at the height where OpenXWA has it.
 * Call it on a copy of the snapshot's camera, before TieRenderMath_BuildCamera. */
void TieFlightCockpit3d_AdjustCamera(const struct TieSnapshot* snap, struct TieCameraState* camera);

/* Loads the model for the current view on first use. Call outside any render
 * pass, before the scene frame starts. */
void TieFlightCockpit3d_Prepare(struct AeronCommandBuffer* cmd, const struct TieSnapshot* snap);

/* The screen sources (TIE_SCREEN_SOURCE_*, one bit each) that the loaded cockpit model's screens sample,
 * or 0 when the model isn't loaded or has no screens. */
uint64_t TieFlightCockpit3d_ScreenSources(const struct TieSnapshot* snap);

/* The image of the craft's outline in the HUD pictures (group 26000, the object type times 100) for the cockpit of
 * the current view, or 0 when the craft has none. */
int TieFlightCockpit3d_HullIcon(const struct TieSnapshot* snap);

/* The first of the HUD pictures of the reticle that the current view's craft has for its warheads, or 0 without a 3D
 * cockpit. */
int TieFlightCockpit3d_WarheadReticle(const struct TieSnapshot* snap);

/* Fills in how the scene shows the cockpit's screens this frame: their brightness, the background that tells whether
 * the target is in range or locked, and the holograms. */
void TieFlightCockpit3d_ScreenLook(const struct TieSnapshot* snap, struct AeronSceneScreenFrame* frame);

/* Reads a file of at most `max_bytes` from the Remastered folder. The caller frees *bytes with free(). */
bool TieFlightCockpit3d_ReadFile(const char* path, size_t max_bytes, uint8_t** bytes, size_t* size);

/* Meters the scene's exposure the way OpenXWA does, but only to light the cockpit: the image is still presented at
 * the fixed exposure, so the sky and the ships don't change. Call it once per frame, right after AeronScene_Begin.
 * The meter runs only while the 3D cockpit is drawn; otherwise the scene has the fixed exposure 1.
 * With `hold` it keeps its last reading. */
void TieFlightCockpit3d_UpdateExposure(struct AeronScene3D* scene, const struct TieSnapshot* snap, bool hold);

/* What the cockpit's own light (screens, emission, cabin lamp) is multiplied by this frame, so that it looks as it
 * does at OpenXWA's metered exposure. 1 until the meter has a reading and while the 3D cockpit is off. */
float TieFlightCockpit3d_LightGain(void);

/* Adds the cockpit instance to the frame's scene, which `camera` shows. `prev` is the last frame's snapshot when FSR is on, which needs the
 * cockpit's motion on the screen, and NULL otherwise: motion blur takes the cockpit as fixed to the camera.
 * `screens_apart` draws its see-through screens into AeronScene_ScreenLayer, for the hyperspace jump. */
void TieFlightCockpit3d_Submit(struct AeronScene3D* scene, const struct TieSnapshot* snap,
							   const struct TieSnapshot* prev, const struct AeronSceneCamera* camera,
							   double animation_seconds, bool screens_apart);

/* Frees the GPU mesh and the model; they load again on next use. Called when
 * the flight renderer shuts down, which also happens on a rebuild. */
void TieFlightCockpit3d_Release(void);

/* Also closes the cache folder. Called once at exit. */
void TieFlightCockpit3d_Shutdown(void);

#ifdef __cplusplus
}
#endif

#endif
