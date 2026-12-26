#ifndef TIE_RUNTIME_PRESENTATION_FLIGHT_MARKER_H
#define TIE_RUNTIME_PRESENTATION_FLIGHT_MARKER_H

#include <stdbool.h>

typedef struct AeronCommandBuffer AeronCommandBuffer;
typedef struct TieCameraState TieCameraState;
typedef struct TieSnapshot TieSnapshot;

/* Records the marker texture upload on the startup command buffer. */
bool TieFlightMarker_Init(AeronCommandBuffer* startup_cmd);
/* `camera` is the camera that the flight is drawn with: the marker's place is around its forward axis. */
void TieFlightMarker_Submit(const TieSnapshot* snapshot, const TieCameraState* camera);
void TieFlightMarker_Shutdown(void);

#endif
