// The sign beside the clock: a click shows the window, the right button opens a menu with the song and what is done most.
// It has a hidden window and a thread of its own, as an open menu keeps its thread to itself.
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <oleacc.h>
#include <shellscalingapi.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>
#include "tray.h"
#include "taskbar.h"

enum { SIGN = WM_APP + 1, ANEW = WM_APP + 2, BUTTONS = WM_APP + 3, OPEN = 1000, QUIT = 1001, LEVEL = 2000 };
// The words, in the order in which tray.blood sends them.
enum { SONG, PLAY, NEXT, BEFORE, LIKE, MIX, AGAIN, LOUD, MUTE, SHOW, SETTINGS, LEAVE, WORDS };
enum { HAS_SONG = 1, LIKED = 2, MIXED = 4, REPEATS = 8, MUTED = 16, INSIDE = 32, KEEPS = 64, PLAYS = 128 };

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
    if (how == NIM_ADD) {
        g_there = took;
        // While somebody signs in the taskbar may be too busy to answer.
        if (!took) SetTimer(g_tray, 1, 2000, NULL);
    }
    if (took && how == NIM_ADD) { d.uVersion = NOTIFYICON_VERSION_4; Shell_NotifyIconW(NIM_SETVERSION, &d); }
}
static void take_icon(void) {
    wchar_t at[1024];
    int size = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForSystem());
    HICON fresh = NULL;
    if (GetModuleFileNameW(NULL, at, 1024)) SHDefExtractIconW(at, 0, 0, &fresh, NULL, (UINT)size);
    g_icon = fresh ? fresh : LoadIconW(NULL, IDI_APPLICATION);
}

static void give_buttons(void) {
    struct buttons b = { 0 };
    AcquireSRWLockShared(&g_lock);
    b.plays = g_flags & PLAYS;
    b.can_play = g_flags & INSIDE;
    b.can_skip = b.can_play && g_flags & HAS_SONG;
    wcscpy(b.play, g_words[PLAY]);
    wcscpy(b.next, g_words[NEXT]);
    wcscpy(b.before, g_words[BEFORE]);
    ReleaseSRWLockShared(&g_lock);
    buttons_show(g_main, &b);
}
void tray_buttons(void) { if (g_tray) PostMessageW(g_tray, BUTTONS, 0, 0); }

void tray_show(void) {
    bl_unhide();
    ShowWindowAsync(g_main, IsIconic(g_main) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g_main);
}

// ---- the menu, drawn as the app is

// The colours of the theme, as in the app: red, green, blue. Main, bright, the edge, the ground, a picked line from left to
// right, a rule from left to right.
static _Atomic uint32_t g_paint[8] = { 0xe0122f, 0xff3550, 0x3a1a21, 0x120c0e, 0x4a1520, 0x2a1318, 0x5a1c28, 0x1d1416 };
#define DARK g_paint[3]
#define TEXT_ 0xf6f0f0
#define DIM_ 0xb5aaac
#define FAINT_ 0x8b7f81
#define BRIGHT_ g_paint[1]
#define GRAVE 0xe0122f // to quit is red in every theme
enum { HEAD, ROW, RULE, PICK };
// What Windows keeps for each line. The first member is how screen readers find the words of a menu that draws itself.
struct entry { MSAAMENUINFO said; int kind; const wchar_t *sign; bool on, live, more; wchar_t text[128], by[128]; };
static struct entry g_lines[24];
static int g_count, g_dpi = 96;
static HFONT g_name, g_words_font, g_small, g_signs;
static HICON g_large;

static int px(int n) { return MulDiv(n, g_dpi, 96); }
static COLORREF colour(uint32_t rgb) { return RGB(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255); }

static HFONT font(const wchar_t *family, int size, DWORD smooth) {
    return CreateFontW(-px(size), 0, 0, 0, FW_DONTCARE, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, smooth, DEFAULT_PITCH, family);
}
static void take_fonts(void) {
    static bool have;
    wchar_t at[1024], file[1100];
    if (!have && GetModuleFileNameW(NULL, at, 1024) && wcsrchr(at, L'\\')) {
        *wcsrchr(at, L'\\') = 0;
        const wchar_t *all[] = { L"half", L"medium", L"regular" };
        for (int i = 0; i < 3; i++) {
            swprintf(file, 1100, L"%ls\\fonts\\geist-%ls.ttf", at, all[i]);
            AddFontResourceExW(file, FR_PRIVATE, NULL);
        }
        have = true;
    }
    g_name = font(L"Bloodify Geist half", 15, CLEARTYPE_QUALITY);
    g_words_font = font(L"Bloodify Geist medium", 14, CLEARTYPE_QUALITY);
    g_small = font(L"Bloodify Geist regular", 13, CLEARTYPE_QUALITY);
    g_signs = font(L"Segoe Fluent Icons", 15, ANTIALIASED_QUALITY);
    if (GetModuleFileNameW(NULL, at, 1024)) SHDefExtractIconW(at, 0, 0, &g_large, NULL, (UINT)px(34));
}
static void drop_fonts(void) {
    DeleteObject(g_name); DeleteObject(g_words_font); DeleteObject(g_small); DeleteObject(g_signs);
    if (g_large) DestroyIcon(g_large);
    g_large = NULL;
}

// A box with round corners and smooth edges, `from` at its left running into `to` at its right.
static void box(uint32_t *to_px, int wide, int high, RECT r, float round, uint32_t from, uint32_t to) {
    float mx = (r.left + r.right) * 0.5f, my = (r.top + r.bottom) * 0.5f, hx = (r.right - r.left) * 0.5f - round, hy = (r.bottom - r.top) * 0.5f - round;
    for (int y = max(r.top, 0); y < min(r.bottom, high); y++) for (int x = max(r.left, 0); x < min(r.right, wide); x++) {
        float dx = max(fabsf(x + 0.5f - mx) - hx, 0), dy = max(fabsf(y + 0.5f - my) - hy, 0);
        float in = min(max(round + 0.5f - sqrtf(dx * dx + dy * dy), 0), 1), k = (float)(x - r.left) / (float)(r.right - r.left);
        uint32_t *p = to_px + (size_t)y * (size_t)wide + x, out = 0;
        for (int s = 0; s < 24; s += 8) {
            float c = (float)(from >> s & 255) * (1 - k) + (float)(to >> s & 255) * k, was = (float)(*p >> s & 255);
            out |= (uint32_t)(was + (c - was) * in + 0.5f) << s;
        }
        *p = out;
    }
}
static void words(HDC d, HFONT f, uint32_t rgb, const wchar_t *t, int x, int y, int w, int h, UINT how) {
    RECT r = { x, y, x + w, y + h };
    SelectObject(d, f);
    SetTextColor(d, colour(rgb));
    DrawTextW(d, t, -1, &r, how | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
}

static int wide(HFONT f, const wchar_t *t) {
    HDC d = GetDC(NULL);
    HGDIOBJ was = SelectObject(d, f);
    SIZE s = { 0 };
    GetTextExtentPoint32W(d, t, (int)wcslen(t), &s);
    SelectObject(d, was);
    ReleaseDC(NULL, d);
    return s.cx;
}
static void measure(MEASUREITEMSTRUCT *m) {
    const struct entry *e = (const struct entry *)m->itemData;
    const int high[] = { 58, 36, 11, 34 };
    m->itemHeight = (UINT)px(high[e->kind]);
    int w = e->kind == HEAD ? px(62) + max(wide(g_name, e->text), wide(g_small, e->by)) + px(16) : e->kind == ROW ? px(44) + wide(g_words_font, e->text) + px(40) : e->kind == PICK ? px(150) : 0;
    m->itemWidth = (UINT)(e->kind == PICK ? w : min(max(w, px(252)), px(330)));
}

static void draw(const DRAWITEMSTRUCT *i) {
    const struct entry *e = (const struct entry *)i->itemData;
    int w = i->rcItem.right - i->rcItem.left, h = i->rcItem.bottom - i->rcItem.top;
    // The menu's own window is known only here: a thin edge and round corners for it.
    HWND menu = WindowFromDC(i->hDC);
    if (menu) {
        COLORREF edge = colour(g_paint[2]);
        DWORD round = 2; // DWMWCP_ROUND
        DwmSetWindowAttribute(menu, 34 /* DWMWA_BORDER_COLOR */, &edge, sizeof edge);
        DwmSetWindowAttribute(menu, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &round, sizeof round);
    }
    BITMAPINFO b = { .bmiHeader = { .biSize = sizeof b.bmiHeader, .biWidth = w, .biHeight = -h, .biPlanes = 1, .biBitCount = 32 } };
    uint32_t *p = NULL;
    HDC d = CreateCompatibleDC(i->hDC);
    HBITMAP to = CreateDIBSection(d, &b, DIB_RGB_COLORS, (void **)&p, NULL, 0);
    if (d && to) {
        HGDIOBJ was = SelectObject(d, to), had = GetCurrentObject(d, OBJ_FONT);
        uint32_t dark = DARK;
        for (int k = 0; k < w * h; k++) p[k] = dark;
        SetBkMode(d, TRANSPARENT);
        bool hot = (i->itemState & ODS_SELECTED) && e->live;
        RECT pill = { px(3), px(1), w - px(3), h - px(1) };
        if (hot) box(p, w, h, pill, (float)px(9), i->itemID == QUIT ? GRAVE : g_paint[4], i->itemID == QUIT ? 0xb80d24 : g_paint[5]);
        uint32_t ink = !e->live ? 0x6b6062 : hot ? 0xffffff : TEXT_;
        if (e->kind == HEAD) {
            if (g_large) DrawIconEx(d, px(13), (h - px(34)) / 2, g_large, px(34), px(34), 0, NULL, DI_NORMAL);
            bool two = e->by[0];
            words(d, g_name, 0xffffff, e->text, px(58), two ? px(9) : 0, w - px(70), two ? px(21) : h, DT_LEFT);
            if (two) words(d, g_small, DIM_, e->by, px(58), px(29), w - px(70), px(20), DT_LEFT);
        } else if (e->kind == RULE) {
            RECT r = { px(14), h / 2, w - px(14), h / 2 + max(px(1), 1) };
            box(p, w, h, r, 0, g_paint[6], g_paint[7]);
        } else {
            int x = px(e->kind == PICK ? 16 : 46);
            if (e->sign) words(d, g_signs, !e->live ? ink : e->on ? BRIGHT_ : hot ? 0xffffff : DIM_, e->sign, px(12), 0, px(24), h, DT_CENTER);
            words(d, g_words_font, e->on && e->kind == PICK ? BRIGHT_ : ink, e->text, x, 0, w - x - px(30), h, DT_LEFT);
            if (e->more) words(d, g_signs, hot ? 0xffffff : FAINT_, L"\xE76C", w - px(32), 0, px(20), h, DT_CENTER);
            if (e->on) {
                RECT dot = { w - px(24), h / 2 - px(3), w - px(18), h / 2 + px(3) };
                GdiFlush();
                box(p, w, h, dot, (float)px(3), BRIGHT_, BRIGHT_);
            }
        }
        BitBlt(i->hDC, i->rcItem.left, i->rcItem.top, w, h, d, 0, 0, SRCCOPY);
        SelectObject(d, had);
        SelectObject(d, was);
    }
    if (to) DeleteObject(to);
    if (d) DeleteDC(d);
    // Else Windows draws its own black arrow over ours.
    ExcludeClipRect(i->hDC, i->rcItem.left, i->rcItem.top, i->rcItem.right, i->rcItem.bottom);
}

static struct entry *add(HMENU m, int kind, UINT_PTR id, const wchar_t *sign, const wchar_t *text, bool on, bool live) {
    if (g_count == 24) return NULL;
    struct entry *e = &g_lines[g_count++];
    *e = (struct entry){ .kind = kind, .sign = sign, .on = on, .live = live };
    wcsncpy(e->text, text, 127);
    e->said = (MSAAMENUINFO){ .dwMSAASignature = MSAA_MENU_SIG, .cchWText = (DWORD)wcslen(e->text), .pszWText = e->text };
    AppendMenuW(m, MF_OWNERDRAW | (kind == RULE ? MF_SEPARATOR : 0) | (on ? MF_CHECKED : 0) | (live ? 0 : MF_GRAYED), id, (LPCWSTR)e);
    return e;
}
static void line(HMENU m) { add(m, RULE, 0, NULL, L"", false, false); }

static HMENU make_menu(HBRUSH back) {
    HMENU m = CreatePopupMenu(), loud = CreatePopupMenu();
    g_count = 0;
    AcquireSRWLockShared(&g_lock);
    int f = g_flags, level = f >> 8;
    bool in = f & INSIDE, song = in && f & HAS_SONG;
    // The song and, on a line below, who sings it. A name may have a dash as well: the last one parts them.
    struct entry *top = add(m, HEAD, OPEN, NULL, song ? g_words[SONG] : L"MusiQ", false, true);
    wchar_t *cut = NULL;
    for (wchar_t *c = top->text; song && (c = wcsstr(c, L" \x2014 ")); c += 3) cut = c;
    if (cut) { wcscpy(top->by, cut + 3); *cut = 0; }
    line(m);
    add(m, ROW, 1, f & PLAYS ? L"\xE769" : L"\xE768", g_words[PLAY], false, in);
    add(m, ROW, 2, L"\xE893", g_words[NEXT], false, song);
    add(m, ROW, 3, L"\xE892", g_words[BEFORE], false, song);
    line(m);
    add(m, ROW, 11, f & LIKED ? L"\xEB52" : L"\xEB51", g_words[LIKE], song && f & LIKED, song);
    add(m, ROW, 9, L"\xE8B1", g_words[MIX], in && f & MIXED, in);
    add(m, ROW, 10, L"\xE8EE", g_words[AGAIN], in && f & REPEATS, in);
    for (int p = 100; p > 0; p -= 25) {
        wchar_t t[16];
        swprintf(t, 16, L"%d %%", p);
        add(loud, PICK, (UINT_PTR)(LEVEL + p), NULL, t, !(f & MUTED) && level > p - 13 && level <= p + 12, true);
    }
    line(loud);
    add(loud, PICK, 12, NULL, g_words[MUTE], f & MUTED, true);
    struct entry *e = add(m, ROW, (UINT_PTR)loud, f & MUTED ? L"\xE74F" : L"\xE767", g_words[LOUD], false, in);
    e->more = true;
    MENUITEMINFOW sub = { .cbSize = sizeof sub, .fMask = MIIM_SUBMENU, .hSubMenu = loud };
    SetMenuItemInfoW(m, (UINT)GetMenuItemCount(m) - 1, TRUE, &sub);
    line(m);
    add(m, ROW, OPEN, L"\xE8A7", g_words[SHOW], false, true);
    add(m, ROW, 20, L"\xE713", g_words[SETTINGS], false, in);
    line(m);
    add(m, ROW, QUIT, L"\xE7E8", g_words[LEAVE], false, true);
    ReleaseSRWLockShared(&g_lock);
    MENUINFO look = { .cbSize = sizeof look, .fMask = MIM_BACKGROUND | MIM_STYLE | MIM_APPLYTOSUBMENUS, .dwStyle = MNS_NOCHECK, .hbrBack = back };
    SetMenuInfo(m, &look);
    return m;
}
static void open_menu(int x, int y) {
    UINT dx = 96, dy = 96;
    GetDpiForMonitor(MonitorFromPoint((POINT){ x, y }, MONITOR_DEFAULTTONEAREST), MDT_EFFECTIVE_DPI, &dx, &dy);
    g_dpi = (int)dy;
    take_fonts();
    HBRUSH back = CreateSolidBrush(colour(DARK));
    HMENU m = make_menu(back);
    // Without this the menu would stay when something else is clicked.
    SetForegroundWindow(g_tray);
    int id = TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | (GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : 0), x, y, g_tray, NULL);
    PostMessageW(g_tray, WM_NULL, 0, 0);
    DestroyMenu(m);
    DeleteObject(back);
    drop_fonts();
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
    case WM_TIMER: KillTimer(w, a); if (!g_there) put_sign(NIM_ADD); return 0;
    case WM_MEASUREITEM: measure((MEASUREITEMSTRUCT *)b); return TRUE;
    case WM_DRAWITEM: draw((const DRAWITEMSTRUCT *)b); return TRUE;
    case ANEW: put_sign(NIM_MODIFY); give_buttons(); return 0;
    case WM_SETTINGCHANGE:
    case BUTTONS: buttons_forget(); give_buttons(); return 0;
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

// The thin frame around the menu is Windows': dark, where it lets us. It has this for its own programs, by number only.
static void follow_dark(void) {
    HMODULE u = LoadLibraryExW(L"uxtheme.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!u) return;
    int (WINAPI *prefer)(int) = (int (WINAPI *)(int))(void *)GetProcAddress(u, MAKEINTRESOURCEA(135));
    void (WINAPI *flush)(void) = (void (WINAPI *)(void))(void *)GetProcAddress(u, MAKEINTRESOURCEA(136));
    if (prefer) prefer(2);
    if (flush) flush();
}

static DWORD WINAPI live(void *ready) {
    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    WNDCLASSW c = { .lpfnWndProc = heard, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"MusiQ.Tray" };
    RegisterClassW(&c);
    g_taskbar = RegisterWindowMessageW(L"TaskbarCreated");
    // Not a message-only window: those do not hear that the taskbar was made anew.
    g_tray = CreateWindowExW(WS_EX_TOOLWINDOW, c.lpszClassName, L"MusiQ", WS_POPUP, 0, 0, 0, 0, NULL, NULL, c.hInstance, NULL);
    if (g_tray) { take_icon(); put_sign(NIM_ADD); }
    SetEvent(ready);
    MSG m;
    while (g_tray && GetMessageW(&m, NULL, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    if (SUCCEEDED(com)) CoUninitialize();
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
bool tray_begun(void) { return g_tray != NULL; }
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

void bl_colours(const uint32_t *rgb, uint64_t n) {
    for (uint64_t i = 0; i < n && i < 8; i++) g_paint[i] = rgb[i];
    bl_edge();
}
uint32_t tray_edge(void) { return colour(g_paint[2]); }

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
