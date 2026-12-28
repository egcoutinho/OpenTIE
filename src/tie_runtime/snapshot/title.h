#ifndef TIE_RUNTIME_SNAPSHOT_TITLE_H
#define TIE_RUNTIME_SNAPSHOT_TITLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void TieTitleSnapshot_Reset(void);
void TieTitleSnapshot_SetOrigin(int index, int16_t y);
/* How many steps the game has darkened the lines by, at the end of the scene. */
void TieTitleSnapshot_SetFade(int16_t steps);
int16_t TieTitleSnapshot_Fade(void);
int TieTitleSnapshot_LineCount(void);
bool TieTitleSnapshot_ReadLine(int index, char* text, size_t capacity, float* initial_y);

#endif
