// What the window toolkit leaves out, for Windows: a window without Windows' own title bar, dragging the window by its empty parts, remembering its
// place, choosing folders, the clipboard. The same calls as mac/bloodify.m. All of it is called on the main thread but bl_wake,
// bl_visible, bl_browse, bl_step and bl_give_back.
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <psapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <shobjidl.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "now.h"
#include "tray.h"
#include "taskbar.h"

uint64_t blood_ui_post_event(uint64_t host, uint64_t kind, uint64_t mods, int64_t a, int64_t b);
uint64_t blood_ui_toggle_fullscreen(uint64_t host);

static _Atomic uint64_t g_host = 0;
static _Atomic bool g_visible = true, g_pending = false;
static HWND g_window;
static UINT g_front; // the message by which a second MusiQ asks the first to come to the front

// One wake at a time is enough: the window looks at everything when it comes round.
void bl_wake(void) {
    uint64_t h = atomic_load(&g_host);
    if (h && !atomic_exchange(&g_pending, true)) blood_ui_post_event(h, 0x5001, 0, 0, 0);
}
void bl_awake(void) { atomic_store(&g_pending, false); }
void bl_host(uint64_t host) { atomic_store(&g_host, host); }
int32_t bl_visible(void) { return atomic_load(&g_visible); }

// ---- text

static wchar_t *wide(const uint8_t *p, uint64_t n) {
    int k = n ? MultiByteToWideChar(CP_UTF8, 0, (const char *)p, (int)n, NULL, 0) : 0;
    wchar_t *w = calloc((size_t)k + 1, sizeof *w);
    if (w && k) MultiByteToWideChar(CP_UTF8, 0, (const char *)p, (int)n, w, k);
    return w;
}
// 0 when it doesn't fit.
static uint64_t give(const wchar_t *w, uint8_t *out, uint64_t room) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 1 || (uint64_t)n - 1 > room) return 0;
    char *s = malloc((size_t)n);
    if (!s) return 0;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    memcpy(out, s, (size_t)n - 1);
    free(s);
    return (uint64_t)n - 1;
}

// ---- what the media keys, the mouse and the folder panel say, for the window to fetch

typedef struct { int32_t what; double value; } Said;
static SRWLOCK g_lock = SRWLOCK_INIT;
static Said g_said[64];
static uint32_t g_head, g_tail;
static wchar_t *g_paths[64];
static uint32_t g_path_head, g_path_tail;

static void say(int32_t what, double value) {
    AcquireSRWLockExclusive(&g_lock);
    if (g_tail - g_head < 64) g_said[g_tail++ % 64] = (Said){ what, value };
    ReleaseSRWLockExclusive(&g_lock);
    bl_wake();
}
int32_t bl_next(double *value) {
    int32_t what = 0;
    AcquireSRWLockExclusive(&g_lock);
    if (g_head != g_tail) {
        Said s = g_said[g_head++ % 64];
        *value = s.value;
        what = s.what;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return what;
}
uint64_t bl_path(uint8_t *out, uint64_t room) {
    AcquireSRWLockExclusive(&g_lock);
    wchar_t *p = g_path_head != g_path_tail ? g_paths[g_path_head++ % 64] : NULL;
    ReleaseSRWLockExclusive(&g_lock);
    // The app joins paths with '/', which Windows takes as well.
    if (p) for (wchar_t *c = p; *c; c++) if (*c == L'\\') *c = L'/';
    uint64_t n = p ? give(p, out, room) : 0;
    free(p);
    return n;
}

// ---- the window

static DWORD g_copies; // the clipboard's count when the person went to get a key
static bool g_watch;

// The window keeps the frame Windows gives it, with its shadow, its round corners and its edges to pull, but not the title
// bar: the app draws up to the top (`draw_frame`).
static bool fills_screen(HWND w) { return !(GetWindowLongW(w, GWL_STYLE) & WS_CAPTION); }
static int edge_of(HWND w) {
    UINT dpi = GetDpiForWindow(w);
    return GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
}
static LRESULT no_title(HWND w, WPARAM a, LPARAM b) {
    RECT *r = &((NCCALCSIZE_PARAMS *)b)->rgrc[0];
    LONG top = r->top;
    LRESULT e = DefSubclassProc(w, WM_NCCALCSIZE, a, b);
    if (e) return e;
    r->top = top;
    // At its largest the window stands out over the screen by its edges.
    if (IsZoomed(w)) {
        r->top += edge_of(w);
        // A taskbar that hides itself needs a line of the screen, or it never comes back.
        APPBARDATA bar = { .cbSize = sizeof bar };
        if (SHAppBarMessage(ABM_GETSTATE, &bar) & ABS_AUTOHIDE) r->bottom -= 2;
    }
    return 0;
}
static LRESULT where(HWND w, WPARAM a, LPARAM b) {
    POINT p = { (short)LOWORD(b), (short)HIWORD(b) };
    RECT r;
    ScreenToClient(w, &p);
    GetClientRect(w, &r);
    if (!PtInRect(&r, p)) return DefSubclassProc(w, WM_NCHITTEST, a, b);
    // The upper edge lies inside now.
    int dpi = (int)GetDpiForWindow(w), corner = MulDiv(12, dpi, 96);
    if (IsZoomed(w) || p.y >= MulDiv(5, dpi, 96)) return HTCLIENT;
    return p.x < corner ? HTTOPLEFT : p.x >= r.right - corner ? HTTOPRIGHT : HTTOP;
}

static void remember_place(void);
static LRESULT CALLBACK ours(HWND w, UINT m, WPARAM a, LPARAM b, UINT_PTR id, DWORD_PTR more) {
    (void)id; (void)more;
    switch (m) {
    case WM_NCCALCSIZE:
        if (a && !fills_screen(w)) return no_title(w, a, b);
        break;
    case WM_NCHITTEST:
        if (!fills_screen(w)) return where(w, a, b);
        break;
    case WM_XBUTTONDOWN: // the two buttons on the side of a mouse: back and forward
        say(GET_XBUTTON_WPARAM(a) == XBUTTON1 ? 42 : 43, 0);
        return TRUE;
    case WM_APPCOMMAND: {
        if (now_shown()) break; // Windows' player gets it then, and tells us
        int what = 0;
        switch (GET_APPCOMMAND_LPARAM(b)) {
        case APPCOMMAND_MEDIA_PLAY_PAUSE: what = 1; break;
        case APPCOMMAND_MEDIA_NEXTTRACK: what = 2; break;
        case APPCOMMAND_MEDIA_PREVIOUSTRACK: what = 3; break;
        case APPCOMMAND_MEDIA_PLAY: what = 4; break;
        case APPCOMMAND_MEDIA_PAUSE: case APPCOMMAND_MEDIA_STOP: what = 5; break;
        }
        if (!what) break;
        say(what, 0);
        return TRUE;
    }
    case WM_COMMAND: {
        int what = buttons_clicked(a);
        if (!what) break;
        say(what, 0);
        return 0;
    }
    case WM_CLOSE:
        if (a == TRAY_QUIT || !tray_keeps()) break;
        ShowWindow(w, SW_HIDE);
        return 0;
    case WM_DESTROY:
        remember_place();
        break;
    case WM_SHOWWINDOW: // hidden to the tray, or back from it
        atomic_store(&g_visible, a && !IsIconic(w));
        bl_wake();
        break;
    case WM_SIZE:
        atomic_store(&g_visible, a != SIZE_MINIMIZED);
        bl_wake();
        break;
    case WM_ACTIVATEAPP:
        if (a && g_watch) say(41, 0);
        break;
    }
    if (m == buttons_ready()) tray_buttons();
    if (m == g_front && g_front) {
        tray_show();
        return 0;
    }
    return DefSubclassProc(w, m, a, b);
}

// %LOCALAPPDATA%\MusiQ\window: where the window was.
static bool place_file(wchar_t *out, size_t room) {
    PWSTR base = NULL;
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0, NULL, &base))) return false;
    swprintf(out, room, L"%ls\\MusiQ\\window", base);
    CoTaskMemFree(base);
    return true;
}
static void remember_place(void) {
    wchar_t path[MAX_PATH + 32];
    WINDOWPLACEMENT p = { .length = sizeof p };
    // Not the whole screen: that is no place to come back to.
    if (!g_window || fills_screen(g_window) || !GetWindowPlacement(g_window, &p) || !place_file(path, MAX_PATH + 32)) return;
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD n;
    WriteFile(f, &p, sizeof p, &n, NULL);
    CloseHandle(f);
}
static void go_to_place(void) {
    wchar_t path[MAX_PATH + 32];
    WINDOWPLACEMENT p;
    DWORD n = 0;
    if (!place_file(path, MAX_PATH + 32)) return;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    BOOL ok = ReadFile(f, &p, sizeof p, &n, NULL);
    CloseHandle(f);
    // Not where no screen is any more.
    if (!ok || n != sizeof p || p.length != sizeof p || !MonitorFromRect(&p.rcNormalPosition, MONITOR_DEFAULTTONULL)) return;
    if (p.showCmd != SW_SHOWMAXIMIZED) p.showCmd = SW_SHOWNORMAL;
    SetWindowPlacement(g_window, &p);
}

static BOOL CALLBACK find(HWND w, LPARAM out) {
    if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER)) return TRUE;
    *(HWND *)out = w;
    return FALSE;
}

// ---- started by Windows

#define RUN L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
// Where the Task Manager writes that somebody turned it off there: an odd number at the beginning.
#define ALLOWED L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run"

int32_t bl_autostart(int32_t on) {
    if (on == 0) RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN, L"MusiQ");
    if (on == 1) {
        wchar_t me[MAX_PATH], line[MAX_PATH + 20];
        DWORD n = GetModuleFileNameW(NULL, me, MAX_PATH);
        if (n && n < MAX_PATH) {
            swprintf(line, MAX_PATH + 20, L"\"%ls\" --autostart", me);
            RegSetKeyValueW(HKEY_CURRENT_USER, RUN, L"MusiQ", REG_SZ, line, (DWORD)((wcslen(line) + 1) * 2));
            RegDeleteKeyValueW(HKEY_CURRENT_USER, ALLOWED, L"MusiQ");
        }
    }
    if (RegGetValueW(HKEY_CURRENT_USER, RUN, L"MusiQ", RRF_RT_REG_SZ, NULL, NULL, NULL)) return 0;
    BYTE told[64];
    DWORD n = sizeof told;
    return RegGetValueW(HKEY_CURRENT_USER, ALLOWED, L"MusiQ", RRF_RT_REG_BINARY, NULL, told, &n) || !n || !(told[0] & 1);
}

// The toolkit shows its window as soon as it makes it. To stay hidden without a flash, the wish to show is taken out.
static _Atomic bool g_hidden = false;
static HWND g_made;
static HHOOK g_hook;
void bl_unhide(void) { atomic_store(&g_hidden, false); }

static LRESULT CALLBACK stays_hidden(HWND w, UINT m, WPARAM a, LPARAM b, UINT_PTR id, DWORD_PTR more) {
    (void)id; (void)more;
    if (m == WM_WINDOWPOSCHANGING && atomic_load(&g_hidden)) {
        WINDOWPOS *p = (WINDOWPOS *)b;
        p->flags = (p->flags & ~(UINT)SWP_SHOWWINDOW) | SWP_NOACTIVATE;
    }
    return DefSubclassProc(w, m, a, b);
}
static LRESULT CALLBACK made(int what, WPARAM a, LPARAM b) {
    if (what == HCBT_CREATEWND && !g_made) {
        const CREATESTRUCTW *c = ((CBT_CREATEWNDW *)b)->lpcs;
        if (!c->hwndParent && (c->style & WS_CAPTION) == WS_CAPTION && (c->style & WS_THICKFRAME)) {
            g_made = (HWND)a;
            SetWindowSubclass(g_made, stays_hidden, 2, 0);
        }
    }
    return CallNextHookEx(g_hook, what, a, b);
}
void bl_before(int32_t hidden) {
    if (!hidden) return;
    atomic_store(&g_hidden, true);
    g_hook = SetWindowsHookExW(WH_CBT, made, NULL, GetCurrentThreadId());
}

void bl_edge(void) {
    COLORREF line = tray_edge();
    if (g_window) DwmSetWindowAttribute(g_window, 34 /* DWMWA_BORDER_COLOR */, &line, sizeof line);
}

int32_t bl_setup(uint64_t host) {
    atomic_store(&g_host, host);
    if (g_hook) UnhookWindowsHookEx(g_hook);
    g_hook = NULL;
    g_window = g_made;
    if (!g_window) EnumThreadWindows(GetCurrentThreadId(), find, (LPARAM)&g_window);
    if (!g_window) return 0;
    SetWindowSubclass(g_window, ours, 1, 0);
    bl_edge();
    SetWindowPos(g_window, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    go_to_place();
    now_begin(g_window, say);
    tray_begin(g_window, say);
    if (atomic_load(&g_hidden) && !tray_begun()) tray_show(); // nothing else could bring it back
    atomic_store(&g_visible, IsWindowVisible(g_window) && !IsIconic(g_window));
    return 1;
}

// 0 when another MusiQ runs already; that one is brought to the front.
int32_t bl_alone(void) {
    g_front = RegisterWindowMessageW(L"MusiQ.ToTheFront");
    if (CreateMutexW(NULL, FALSE, L"Local\\MusiQ.Runs") && GetLastError() == ERROR_ALREADY_EXISTS) {
        AllowSetForegroundWindow(ASFW_ANY);
        PostMessageW(HWND_BROADCAST, g_front, 0, 0);
        return 0;
    }
    return 1;
}

// Windows keeps no thread to itself that ours would have to share: the toolkit draws while an edge is pulled.
int32_t bl_follow(void) { return 0; }
int32_t bl_live(void) { return 0; }
void bl_size(double *w, double *h) {
    RECT r = { 0 };
    if (g_window && !IsIconic(g_window)) GetClientRect(g_window, &r);
    double k = g_window ? GetDpiForWindow(g_window) / 96.0 : 1;
    *w = r.right / k;
    *h = r.bottom / k;
}

// Around a change of the zoom, 0 before it and 1 after it. The toolkit makes the window larger by the zoom, and takes it for
// lower than it is by the title that `no_title` took away. So the window gets its own size back, and the toolkit is told
// what is inside.
void bl_zoomed(int32_t after) {
    static RECT was;
    if (!g_window || IsIconic(g_window)) return;
    if (!after) { GetWindowRect(g_window, &was); return; }
    if (!IsZoomed(g_window) && !fills_screen(g_window)) SetWindowPos(g_window, NULL, was.left, was.top, was.right - was.left, was.bottom - was.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    RECT r;
    GetClientRect(g_window, &r);
    SendMessageW(g_window, WM_SIZE, IsZoomed(g_window) ? SIZE_MAXIMIZED : SIZE_RESTORED, MAKELPARAM(r.right, r.bottom));
}

void bl_lights(int32_t on) { (void)on; }
void bl_drag(int32_t twice) {
    if (!g_window) return;
    if (twice) { PostMessageW(g_window, WM_SYSCOMMAND, IsZoomed(g_window) ? SC_RESTORE : SC_MAXIMIZE, 0); return; }
    if (!(GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000)) return;
    ReleaseCapture();
    PostMessageW(g_window, WM_SYSCOMMAND, SC_MOVE | HTCAPTION, 0);
}
int32_t bl_frame(void) { return !g_window || fills_screen(g_window) ? 0 : IsZoomed(g_window) ? 2 : 1; }
void bl_window(int32_t what) {
    if (!g_window) return;
    if (what) PostMessageW(g_window, WM_CLOSE, 0, 0);
    else PostMessageW(g_window, WM_SYSCOMMAND, SC_MINIMIZE, 0);
}
void bl_fullscreen(void) { blood_ui_toggle_fullscreen(atomic_load(&g_host)); }
void bl_hide_pointer(void) { SetCursor(NULL); }
double bl_pointer_up(void) {
    POINT p;
    RECT r;
    if (!g_window || !GetCursorPos(&p) || !ScreenToClient(g_window, &p) || !GetClientRect(g_window, &r) || !PtInRect(&r, p)) return -1;
    return (r.bottom - p.y) * 96.0 / GetDpiForWindow(g_window);
}
int32_t bl_still(void) {
    BOOL moves = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &moves, 0);
    return !moves;
}
// The line and the clock are drawn by the app itself here.
void bl_line(int32_t what, double at, double total, double wake, double zoom, const uint8_t *font, uint64_t n) {
    (void)what; (void)at; (void)total; (void)wake; (void)zoom; (void)font; (void)n;
}

void bl_busy(int32_t on) { (void)on; } // a sound that plays keeps Windows awake by itself
void bl_playing(void) {}

// ---- the clipboard

static void copy(const wchar_t *w) {
    size_t n = (wcslen(w) + 1) * sizeof *w;
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, n);
    if (!h) return;
    void *p = GlobalLock(h);
    if (p) memcpy(p, w, n);
    GlobalUnlock(h);
    if (p && OpenClipboard(g_window)) {
        EmptyClipboard();
        if (SetClipboardData(CF_UNICODETEXT, h)) h = NULL;
        CloseClipboard();
    }
    if (h) GlobalFree(h);
}
void bl_copy(const uint8_t *s, uint64_t n) {
    wchar_t *w = wide(s, n);
    if (w) copy(w);
    free(w);
}

// Nothing is read unless something was copied after the person went to get a key, and then once.
void bl_key_watch(void) { g_copies = GetClipboardSequenceNumber(); g_watch = true; }
uint64_t bl_key_copied(uint8_t *out, uint64_t room) {
    DWORD now = GetClipboardSequenceNumber();
    if (!g_watch || now == g_copies || !IsClipboardFormatAvailable(CF_UNICODETEXT) || !OpenClipboard(g_window)) return 0;
    g_copies = now;
    uint64_t n = 0;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    const wchar_t *w = h ? GlobalLock(h) : NULL;
    if (w) {
        size_t most = GlobalSize(h) / sizeof *w, a = 0, b = wcsnlen(w, most);
        while (a < b && wcschr(L" \t\r\n", w[a])) a++;
        while (b > a && wcschr(L" \t\r\n", w[b - 1])) b--;
        bool key = b - a >= 17 && b - a <= 405 && !wcsncmp(w + a, L"spak_", 5);
        for (size_t i = a; key && i < b; i++) key = w[i] < 128 && (iswalnum(w[i]) || wcschr(L"_.~+/=-", w[i]));
        if (key && b - a <= room) for (size_t i = a; i < b; i++) out[n++] = (uint8_t)w[i];
        GlobalUnlock(h);
    }
    CloseClipboard();
    return n;
}

// ---- the last steps on the way to a song, and when: any thread may tell one

static struct { ULONGLONG at; char what[200]; } g_steps[40];
static uint32_t g_step;
void bl_step(const uint8_t *s, uint64_t n) {
    char t[200];
    snprintf(t, sizeof t, "%.*s", (int)(n < 199 ? n : 199), (const char *)s);
    char *p = strstr(t, " ms: ");
    p = p ? p + 5 : t;
    while (*p == '+' || *p == ' ') p++;
    AcquireSRWLockExclusive(&g_lock);
    g_steps[g_step % 40].at = GetTickCount64();
    snprintf(g_steps[g_step++ % 40].what, 200, "%s", p);
    ReleaseSRWLockExclusive(&g_lock);
}
// Only what helps: no names, no account, no songs.
void bl_details(const uint8_t *why, uint64_t n) {
    static char t[12000];
    int k = snprintf(t, sizeof t, "MusiQ for Windows\r\n%.*s\r\nSteps, in seconds before now:\r\n", (int)(n < 1000 ? n : 1000), (const char *)why);
    ULONGLONG now = GetTickCount64();
    AcquireSRWLockExclusive(&g_lock);
    for (uint32_t i = g_step > 40 ? g_step - 40 : 0; i < g_step && k < (int)sizeof t - 260; i++) k += snprintf(t + k, sizeof t - (size_t)k, "%8.1f  %s\r\n", (double)(now - g_steps[i % 40].at) / 1000, g_steps[i % 40].what);
    ReleaseSRWLockExclusive(&g_lock);
    bl_copy((const uint8_t *)t, (uint64_t)k);
}

// ---- other programs

void bl_reveal(const uint8_t *s, uint64_t n) {
    wchar_t *w = wide(s, n);
    if (!w) return;
    for (wchar_t *c = w; *c; c++) if (*c == L'/') *c = L'\\';
    PIDLIST_ABSOLUTE id = NULL;
    if (SUCCEEDED(SHParseDisplayName(w, NULL, &id, 0, NULL))) { SHOpenFolderAndSelectItems(id, 0, NULL, 0); CoTaskMemFree((void *)id); }
    free(w);
}
static DWORD WINAPI open_page(void *p) {
    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ShellExecuteW(NULL, L"open", p, NULL, NULL, SW_SHOWNORMAL);
    if (SUCCEEDED(com)) CoUninitialize();
    free(p);
    return 0;
}
void bl_browse(const uint8_t *s, uint64_t n) {
    wchar_t *w = wide(s, n);
    if (!w || wcsncmp(w, L"https://", 8)) { free(w); return; }
    HANDLE t = CreateThread(NULL, 0, open_page, w, 0, NULL);
    if (t) CloseHandle(t); else free(w);
}

// On a thread of its own: the panel keeps its thread until it is closed, and the music's place has to go on.
static DWORD WINAPI ask_folder(void *p) {
    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileOpenDialog *d = NULL;
    IShellItemArray *all = NULL;
    DWORD n = 0;
    if (SUCCEEDED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&d))) {
        IFileOpenDialog_SetOptions(d, FOS_PICKFOLDERS | FOS_ALLOWMULTISELECT | FOS_FORCEFILESYSTEM);
        if (SUCCEEDED(IFileOpenDialog_Show(d, (HWND)p)) && SUCCEEDED(IFileOpenDialog_GetResults(d, &all))) IShellItemArray_GetCount(all, &n);
        for (DWORD i = 0; i < n; i++) {
            IShellItem *x = NULL;
            PWSTR name = NULL;
            if (SUCCEEDED(IShellItemArray_GetItemAt(all, i, &x)) && SUCCEEDED(IShellItem_GetDisplayName(x, SIGDN_FILESYSPATH, &name))) {
                AcquireSRWLockExclusive(&g_lock);
                bool room = g_path_tail - g_path_head < 64;
                if (room) g_paths[g_path_tail++ % 64] = _wcsdup(name);
                ReleaseSRWLockExclusive(&g_lock);
                if (room) say(40, 0);
            }
            CoTaskMemFree(name);
            if (x) IShellItem_Release(x);
        }
        if (all) IShellItemArray_Release(all);
        IFileOpenDialog_Release(d);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return 0;
}
void bl_folder(void) {
    HANDLE t = CreateThread(NULL, 0, ask_folder, g_window, 0, NULL);
    if (t) CloseHandle(t);
}

// ---- itself

// The folder of the program when the fonts lie in it, else "".
uint64_t bl_resources(uint8_t *out, uint64_t room) {
    wchar_t at[1024], fonts[1040];
    DWORD n = GetModuleFileNameW(NULL, at, 1024);
    if (!n || n >= 1024) return 0;
    wchar_t *cut = wcsrchr(at, L'\\');
    if (!cut) return 0;
    *cut = 0;
    swprintf(fonts, 1040, L"%ls\\fonts", at);
    if (GetFileAttributesW(fonts) == INVALID_FILE_ATTRIBUTES) return 0;
    for (wchar_t *c = at; *c; c++) if (*c == L'\\') *c = L'/';
    return give(at, out, room);
}
// The installer goes into the folder that this MusiQ runs from, closes it and opens the new one: /UPDATE in setup/setup.c.
int32_t bl_install(const uint8_t *s, uint64_t n) {
    wchar_t *setup = wide(s, n), me[MAX_PATH], line[MAX_PATH * 3];
    DWORD k = GetModuleFileNameW(NULL, me, MAX_PATH);
    wchar_t *end = k && k < MAX_PATH ? wcsrchr(me, L'\\') : NULL;
    PROCESS_INFORMATION p;
    STARTUPINFOW how = { .cb = sizeof how };
    bool ok = false;
    if (setup && end && wcslen(setup) < MAX_PATH) {
        *end = 0;
        for (wchar_t *c = setup; *c; c++) if (*c == L'/') *c = L'\\';
        swprintf(line, MAX_PATH * 3, L"\"%ls\" /UPDATE \"/D=%ls\"", setup, me);
        ok = CreateProcessW(setup, line, NULL, NULL, FALSE, 0, NULL, NULL, &how, &p);
        if (ok) { CloseHandle(p.hThread); CloseHandle(p.hProcess); }
    }
    free(setup);
    return ok;
}

int32_t bl_pid(void) { return (int32_t)GetCurrentProcessId(); }
// Megabytes in use, and the seconds of processor time so far.
double bl_memory(void) {
    PROCESS_MEMORY_COUNTERS_EX m = { .cb = sizeof m };
    return GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&m, sizeof m) ? (double)m.PrivateUsage / 1048576 : 0;
}
double bl_cpu(void) {
    FILETIME a, b, k, u;
    if (!GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u)) return 0;
    return (double)(((uint64_t)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((uint64_t)u.dwHighDateTime << 32 | u.dwLowDateTime)) / 1e7;
}
void bl_give_back(void) { HeapCompact(GetProcessHeap(), 0); }
// Everything is saved: the threads that wait for the network need not be waited for.
void bl_leave(void) { remember_place(); tray_end(); ExitProcess(0); }
