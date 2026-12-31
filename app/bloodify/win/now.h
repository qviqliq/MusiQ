// The player that Windows shows by the clock and on the lock screen, and the media keys that go with it (now.c).
#pragma once
#include <windows.h>
#include <stdbool.h>
#include <stdint.h>

// What somebody asked for there: 1 play or pause, 2 next, 3 previous, 4 play, 5 pause, 6 to `value` seconds. From any thread.
typedef void (*NowSay)(int32_t what, double value);
bool now_begin(HWND window, NowSay say);
// Whether Windows has a song of ours: then the media keys come from there, and only from there.
bool now_shown(void);
