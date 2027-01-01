// MusiQ's sign beside the clock and its menu (tray.c).
#pragma once
#include "now.h"
// `say` gets the numbers of `said` in mac.blood. The menu keeps a thread of its own: while it is open the window goes on.
void tray_begin(HWND window, NowSay say);
void tray_end(void);
void tray_buttons(void); // the taskbar made its button for the window: ours go under its picture
// Whether the window's cross is to hide it only: the person wants it so, and there is a sign to bring it back with.
bool tray_keeps(void);
bool tray_begun(void);
// The colour of the edge of a window in the theme, a COLORREF.
uint32_t tray_edge(void);
void bl_edge(void); // gives the window that edge
// What WM_CLOSE carries when the menu's last line was picked: then MusiQ does end.
enum { TRAY_QUIT = 0x4d51 };
// Brings the window back, hidden or minimized.
void tray_show(void);
void bl_unhide(void); // the window may show from now on
