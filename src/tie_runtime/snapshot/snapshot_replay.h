#ifndef TIE_RUNTIME_SNAPSHOT_REPLAY_H
#define TIE_RUNTIME_SNAPSHOT_REPLAY_H

/* Records what the in-game replay viewer paints into the classic framebuffer
 * (pod buttons and text windows) so the HD cockpit renderer can draw the same
 * pod. The replay UI calls these next to its own drawing; the snapshot copies
 * the result out once per tick. */

#include "tie_runtime/snapshot/snapshot_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A replay screen is starting: forget everything drawn by the previous one. */
void TieReplayPod_Begin(void);

/* replay_drawreplaybutton blitted camerap.PNL shape `idx` at (x, y). */
void TieReplayPod_NoteButton(uint16_t idx, int x, int y);

/* A festring text window was cleared and (maybe) written. `text` may be empty. */
void TieReplayPod_NoteText(int slot, int left, int top, int right, int bottom, int x, int y, int centered,
						   int font, int color, int bg, const char* text);

/* Copies the recorded state into `out` (active is left for the caller). */
void TieReplayPod_Copy(TieReplayPodState* out);

#ifdef __cplusplus
}
#endif

#endif
