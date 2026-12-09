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
 * TFTC's ramp between the intro and the first enemy contact, and TFTC's
 * stings for kills, losses, arrivals, hyperspace and ejection. IMC files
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

/* What a sting marks, as TFTC's iMUSE hook tells them apart. */
typedef enum TieTftcSting {
	TIE_TFTC_STING_KILL,			 /* the player destroyed an enemy */
	TIE_TFTC_STING_LOSS,			 /* a craft on the player's side was destroyed */
	TIE_TFTC_STING_ARRIVAL_IMPERIAL, /* arrivals, by IFF */
	TIE_TFTC_STING_ARRIVAL_REBEL,
	TIE_TFTC_STING_ARRIVAL_RED,
	TIE_TFTC_STING_ARRIVAL_OTHER, /* Blue, Yellow, Purple */
	TIE_TFTC_STING_HYPERSPACE,	  /* the player jumps out */
	TIE_TFTC_STING_EJECT,		  /* the player's craft is lost */
	TIE_TFTC_STING_COUNT
} TieTftcSting;

/* In flight, plays TFTC's sting for `sting` once over the flight music, then
 * returns to the current state's piece. `large` is a starship or platform.
 * XWA's limits apply: a sting that played last, or any sting within the last
 * 15 s, is skipped, except large craft, hyperspace and the ramp. */
void TieTftcMusic_PlaySting(TieTftcSting sting, bool large);

/* TIE's in-game pause. */
void TieTftcMusic_Pause(bool paused);
/* Once per frame. `volume` is TIE's music volume, 0..16. */
void TieTftcMusic_Update(int volume);
void TieTftcMusic_Shutdown(void);

#ifdef __cplusplus
}
#endif

#endif
