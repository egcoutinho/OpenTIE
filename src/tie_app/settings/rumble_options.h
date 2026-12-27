#ifndef TIE_MODERN_RUMBLE_OPTIONS_H
#define TIE_MODERN_RUMBLE_OPTIONS_H

#include <stdbool.h>
#include <stddef.h>

#include "tie_app/config/app_config.h"

typedef bool (*TieRumbleOptionsApplyFn)(const TieRumbleOptions* previous,
									   const TieRumbleOptions* requested, void* user, char* error,
									   size_t error_capacity);
typedef bool (*TieRumbleOptionsPersistFn)(const TieRumbleOptions* options, void* user, char* error,
										 size_t error_capacity);

bool TieRumbleOptions_Configure(const TieRumbleOptions* requested, TieRumbleOptionsApplyFn apply,
							   TieRumbleOptionsPersistFn persist, void* user);
void TieRumbleOptions_Shutdown(void);
void TieRumbleOptions_Get(TieRumbleOptions* out);
bool TieRumbleOptions_Set(const TieRumbleOptions* options, char* error, size_t error_capacity);
bool TieRumbleOptions_Flush(char* error, size_t error_capacity);

#endif
