// The sign beside the clock: a click shows the window, the right button opens a menu with the song and what is done most.
// It has a hidden window and a thread of its own, as an open menu keeps its thread to itself.
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>
#include <stdio.h>
#include <wchar.h>
#include "tray.h"

enum { SIGN = WM_APP + 1, ANEW = WM_APP + 2, OPEN = 1000, QUIT = 1001, LEVEL = 2000 };
// The words, in the order in which tray.blood sends them.
enum { SONG, PLAY, NEXT, BEFORE, LIKE, MIX, AGAIN, LOUD, MUTE, SHOW, SETTINGS, LEAVE, WORDS };
enum { HAS_SONG = 1, LIKED = 2, MIXED = 4, REPEATS = 8, MUTED = 16, INSIDE = 32, KEEPS = 64 };

static HWND g_main, g_tray;
static HANDLE g_thread;
static HICON g_icon;
static NowSay g_say;
static UINT g_taskbar; // Explorer began anew: the sign has to be put there again
static SRWLOCK g_lock = SRWLOCK_INIT;
static wchar_t g_words[WORDS][128];
static int g_flags;
static _Atomic bool g_there; // the taskbar took the sign

static NOTIFYICONDATAW sign(void) { return (NOTIFYICONDATAW){ .cbSize = sizeof(NOTIFYICONDATAW), .hWnd = g_tray, .uID = 1 }; }
static void put_sign(DWORD how) {
    NOTIFYICONDATAW d = sign();
    d.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    d.uCallbackMessage = SIGN;
    d.hIcon = g_icon;
    AcquireSRWLockShared(&g_lock);
    wcsncpy(d.szTip, g_words[SONG][0] ? g_words[SONG] : L"MusiQ", 127);
    ReleaseSRWLockShared(&g_lock);
    BOOL took = Shell_NotifyIconW(how, &d);
    if (how == NIM_ADD) g_there = took;
    if (took && how == NIM_ADD) { d.uVersion = NOTIFYICON_VERSION_4; Shell_NotifyIconW(NIM_SETVERSION, &d); }
}
static void take_icon(void) {
    wchar_t at[1024];
    int size = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForSystem());
    HICON fresh = NULL;
    if (GetModuleFileNameW(NULL, at, 1024)) SHDefExtractIconW(at, 0, 0, &fresh, NULL, (UINT)size);
    g_icon = fresh ? fresh : LoadIconW(NULL, IDI_APPLICATION);
}

void tray_show(void) {
    ShowWindowAsync(g_main, IsIconic(g_main) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g_main);
}
static void add(HMENU m, UINT_PTR id, const wchar_t *text, bool on, bool live) {
    // A single & would underline the letter after it.
    wchar_t t[260];
    size_t k = 0;
    for (const wchar_t *c = text; *c && k < 257; c++) { if (*c == L'&') t[k++] = L'&'; t[k++] = *c; }
    t[k] = 0;
    AppendMenuW(m, MF_STRING | (on ? MF_CHECKED : 0) | (live ? 0 : MF_GRAYED), id, t);
}
static void line(HMENU m) { AppendMenuW(m, MF_SEPARATOR, 0, NULL); }

static HMENU make_menu(void) {
    HMENU m = CreatePopupMenu(), loud = CreatePopupMenu();
    AcquireSRWLockShared(&g_lock);
    int f = g_flags, level = f >> 8;
    bool in = f & INSIDE, song = in && f & HAS_SONG;
    if (song) { add(m, OPEN, g_words[SONG], false, true); SetMenuDefaultItem(m, OPEN, FALSE); line(m); }
    add(m, 1, g_words[PLAY], false, in);
    add(m, 2, g_words[NEXT], false, song);
    add(m, 3, g_words[BEFORE], false, song);
    line(m);
    add(m, 11, g_words[LIKE], f & LIKED, song);
    add(m, 9, g_words[MIX], f & MIXED, in);
    add(m, 10, g_words[AGAIN], f & REPEATS, in);
    for (int p = 100; p > 0; p -= 25) {
        wchar_t t[16];
        swprintf(t, 16, L"%d %%", p);
        add(loud, (UINT_PTR)(LEVEL + p), t, !(f & MUTED) && level > p - 13 && level <= p + 12, true);
    }
    line(loud);
    add(loud, 12, g_words[MUTE], f & MUTED, true);
    AppendMenuW(m, MF_POPUP | (in ? 0 : MF_GRAYED), (UINT_PTR)loud, g_words[LOUD]);
    line(m);
    add(m, OPEN, g_words[SHOW], false, true);
    add(m, 20, g_words[SETTINGS], false, in);
    line(m);
    add(m, QUIT, g_words[LEAVE], false, true);
    ReleaseSRWLockShared(&g_lock);
    return m;
}
static void open_menu(int x, int y) {
    HMENU m = make_menu();
    // Without this the menu would stay when something else is clicked.
    SetForegroundWindow(g_tray);
    int id = TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | (GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : 0), x, y, g_tray, NULL);
    PostMessageW(g_tray, WM_NULL, 0, 0);
    DestroyMenu(m);
    if (id == QUIT) PostMessageW(g_main, WM_CLOSE, TRAY_QUIT, 0);
    else if (id == OPEN) tray_show();
    else if (id > LEVEL) g_say(13, (id - LEVEL) / 100.0);
    else if (id) {
        if (id == 20) tray_show();
        g_say(id, 0);
    }
}

static LRESULT CALLBACK heard(HWND w, UINT m, WPARAM a, LPARAM b) {
    switch (m) {
    case SIGN:
        if (LOWORD(b) == NIN_SELECT || LOWORD(b) == NIN_KEYSELECT) tray_show();
        if (LOWORD(b) == WM_CONTEXTMENU) open_menu(GET_X_LPARAM(a), GET_Y_LPARAM(a));
        return 0;
    case ANEW: put_sign(NIM_MODIFY); return 0;
    case WM_CLOSE: {
        NOTIFYICONDATAW d = sign();
        Shell_NotifyIconW(NIM_DELETE, &d);
        DestroyWindow(w);
        return 0;
    }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    if (m == g_taskbar && g_taskbar) { put_sign(NIM_ADD); return 0; }
    return DefWindowProcW(w, m, a, b);
}

// A dark menu where Windows is dark. Windows has this for its own programs, by number only; without it the menu is light.
static void follow_dark(void) {
    HMODULE u = LoadLibraryExW(L"uxtheme.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!u) return;
    int (WINAPI *prefer)(int) = (int (WINAPI *)(int))(void *)GetProcAddress(u, MAKEINTRESOURCEA(135));
    void (WINAPI *flush)(void) = (void (WINAPI *)(void))(void *)GetProcAddress(u, MAKEINTRESOURCEA(136));
    if (prefer) prefer(1);
    if (flush) flush();
}

static DWORD WINAPI live(void *ready) {
    WNDCLASSW c = { .lpfnWndProc = heard, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"MusiQ.Tray" };
    RegisterClassW(&c);
    g_taskbar = RegisterWindowMessageW(L"TaskbarCreated");
    // Not a message-only window: those do not hear that the taskbar was made anew.
    g_tray = CreateWindowExW(WS_EX_TOOLWINDOW, c.lpszClassName, L"MusiQ", WS_POPUP, 0, 0, 0, 0, NULL, NULL, c.hInstance, NULL);
    if (g_tray) { take_icon(); put_sign(NIM_ADD); }
    SetEvent(ready);
    MSG m;
    while (g_tray && GetMessageW(&m, NULL, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    return 0;
}

void tray_begin(HWND window, NowSay say) {
    if (g_thread) return;
    g_main = window;
    g_say = say;
    follow_dark();
    HANDLE ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_thread = CreateThread(NULL, 0, live, ready, 0, NULL);
    if (g_thread) WaitForSingleObject(ready, 3000);
}
bool tray_keeps(void) {
    AcquireSRWLockShared(&g_lock);
    bool wish = g_flags & KEEPS;
    ReleaseSRWLockShared(&g_lock);
    return wish && g_there;
}
void tray_end(void) {
    if (!g_thread || !g_tray) return;
    PostMessageW(g_tray, WM_CLOSE, 0, 0);
    WaitForSingleObject(g_thread, 500);
}

// The words, one to a line, and how things stand; the volume in percent lies above the lowest eight bits.
void bl_tray(const uint8_t *words, uint64_t n, int32_t flags) {
    if (!g_tray) return;
    AcquireSRWLockExclusive(&g_lock);
    const char *p = (const char *)words, *end = p + n;
    for (int i = 0; i < WORDS; i++) {
        const char *q = p;
        while (q < end && *q != '\n') q++;
        int k = q > p ? MultiByteToWideChar(CP_UTF8, 0, p, (int)(q - p), g_words[i], 127) : 0;
        g_words[i][k] = 0;
        p = q < end ? q + 1 : end;
    }
    g_flags = flags;
    ReleaseSRWLockExclusive(&g_lock);
    PostMessageW(g_tray, ANEW, 0, 0);
}
