// MusiQ's sign beside the clock and its menu (tray.c).
#pragma once
#include "now.h"
// `say` gets the numbers of `said` in mac.blood. The menu keeps a thread of its own: while it is open the window goes on.
void tray_begin(HWND window, NowSay say);
void tray_end(void);
// Whether the window's cross is to hide it only: the person wants it so, and there is a sign to bring it back with.
bool tray_keeps(void);
// What WM_CLOSE carries when the menu's last line was picked: then MusiQ does end.
enum { TRAY_QUIT = 0x4d51 };
// Brings the window back, hidden or minimized.
void tray_show(void);
