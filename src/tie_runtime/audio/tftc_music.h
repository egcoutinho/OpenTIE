#ifndef TIE_RUNTIME_AUDIO_TFTC_MUSIC_H
#define TIE_RUNTIME_AUDIO_TFTC_MUSIC_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* TFTC-C's digital soundtrack, played when the TFTC music source is
 * selected. In the front end the music script picks the piece. In flight
 * tie_updatemusic picks the state, by TFTC's own music rules in TFTC mode,
 * and this module switches pieces as XWA's iMUSE does: an 800 ms crossfade,
 * and TFTC's ramp between the intro and the first enemy contact. IMC files
 * are read from the TFTC-C installation. */

/* `tie_state` is a tie_updatemusic state (1..11); 0 stops. */
void TieTftcMusic_SetFlightState(int tie_state);
/* Fades the flight music out at the end of a mission. */
void TieTftcMusic_StopFlight(void);

/* Front end: plays the IMC file `file` (relative to the TFTC-C folder),
 * looping, crossfading from the piece before; NULL fades it out. The same
 * file asked for again carries on. */
void TieTftcMusic_PlayRoom(const char* file);
/* Brackets a screen change: a piece the next screen asks for again carries
 * on, one it does not ask for fades out at the end. */
void TieTftcMusic_BeginRoomChange(void);
void TieTftcMusic_EndRoomChange(void);

/* TIE's in-game pause. */
void TieTftcMusic_Pause(bool paused);
/* Once per frame. `volume` is TIE's music volume, 0..16. */
void TieTftcMusic_Update(int volume);
void TieTftcMusic_Shutdown(void);

#ifdef __cplusplus
}
#endif

#endif
