#include "tie_runtime/snapshot/snapshot_replay.h"

#include <string.h>

static TieReplayPodState s_pod;

void TieReplayPod_Begin(void) { memset(&s_pod, 0, sizeof s_pod); }

void TieReplayPod_NoteButton(uint16_t idx, int x, int y) {
	const unsigned slot = (unsigned)idx >> 1;
	if (slot >= TIE_REPLAY_POD_BUTTONS || idx > 0xFFu)
		return;
	TieReplayPodButton* button = &s_pod.button[slot];
	button->shown = 1;
	button->sprite = (uint8_t)idx;
	button->x = (int16_t)x;
	button->y = (int16_t)y;
}

void TieReplayPod_NoteText(int slot, int left, int top, int right, int bottom, int x, int y, int centered,
						   int font, int color, int bg, const char* text) {
	if (slot < 0 || slot >= TIE_REPLAY_POD_TEXTS)
		return;
	TieReplayPodText* t = &s_pod.text[slot];
	memset(t, 0, sizeof *t);
	t->active = 1;
	t->centered = (uint8_t)(centered != 0);
	t->font = (uint8_t)font;
	t->color = (uint8_t)color;
	t->bg = (uint8_t)bg;
	t->x = (int16_t)x;
	t->y = (int16_t)y;
	t->left = (int16_t)left;
	t->top = (int16_t)top;
	t->right = (int16_t)right;
	t->bottom = (int16_t)bottom;
	size_t i = 0;
	for (; text && i + 1 < sizeof t->text && text[i]; ++i)
		t->text[i] = text[i];
	t->text[i] = '\0';
}

void TieReplayPod_Copy(TieReplayPodState* out) {
	if (out)
		*out = s_pod;
}
