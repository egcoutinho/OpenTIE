#ifndef TIE_RUNTIME_INPUT_RUMBLE_H
#define TIE_RUNTIME_INPUT_RUMBLE_H

#include <stdbool.h>
#include <stdint.h>

typedef struct AeronInputSnapshot AeronInputSnapshot;

enum { TIE_RUMBLE_STRENGTH_MIN = 0, TIE_RUMBLE_STRENGTH_MAX = 8 };

typedef struct TieRumbleOptions {
	bool enabled;
	int strength; /* 0..8; XWA's scale (strength * 1250 of 10000) */
} TieRumbleOptions;

typedef enum TieRumbleEvent {
	TIE_RUMBLE_LASER,
	TIE_RUMBLE_WARHEAD,
	TIE_RUMBLE_SHIELD_HIT,
	TIE_RUMBLE_HULL_HIT,
	TIE_RUMBLE_EXPLOSION_NEAR,
	TIE_RUMBLE_EXPLOSION_MID,
	TIE_RUMBLE_COLLISION,
	TIE_RUMBLE_SYSTEMS_DOWN,
	TIE_RUMBLE_DESTROYED,
	TIE_RUMBLE_HYPER_OUT,
	TIE_RUMBLE_HYPER_IN,
	TIE_RUMBLE_EVENT_COUNT
} TieRumbleEvent;

bool TieRumble_OptionsValid(const TieRumbleOptions* options);
void TieRumble_SetOptions(const TieRumbleOptions* options);
const TieRumbleOptions* TieRumble_Options(void);

/* Called from the flight code when something happens to the player. */
void TieRumble_Play(TieRumbleEvent event);
/* Ends it before its time. */
void TieRumble_Cancel(TieRumbleEvent event);
/* A crash with a craft, at the relative speed: the faster, the longer. */
void TieRumble_PlayCollision(int32_t speed);
/* Once per host frame. flying is false in menus, pause and replays. */
void TieRumble_Update(const AeronInputSnapshot* input, int32_t delta_us, bool flying);
void TieRumble_Stop(void);

#endif
