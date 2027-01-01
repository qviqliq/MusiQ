// Previous, play or pause, and next, under the picture that the taskbar shows of the window (taskbar.c).
#pragma once
#include <windows.h>
#include <stdbool.h>

// How they stand and what they are called. All of it from one thread, which has a message loop and COM.
struct buttons { bool plays, can_play, can_skip; wchar_t play[128], next[128], before[128]; };
void buttons_show(HWND window, const struct buttons *b);
// The taskbar made the window's button anew, or Windows changed its colours: they are to be given again.
void buttons_forget(void);
// The number of `said` in mac.blood when a WM_COMMAND is a click on one of them, else 0.
int buttons_clicked(WPARAM a);
// The message that comes to the window when the taskbar has made its button.
UINT buttons_ready(void);
