// The three buttons under the picture of the window that the taskbar shows. Windows draws them; ours are the signs and the words.
#define COBJMACROS
#include <windows.h>
#include <shobjidl.h>
#include <math.h>
#include <stdint.h>
#include <wchar.h>
#include "taskbar.h"

enum { FIRST = 0x4d00, PLAY = 1, NEXT = 2, BEFORE = 3 }; // the numbers of `said`
enum { TRIANGLE, BARS, FORTH, BACK, SIGNS };

static ITaskbarList3 *g_bar;
static HICON g_signs[SIGNS];
static int g_size;
static bool g_light, g_given;
static struct buttons g_last;

UINT buttons_ready(void) {
    static UINT m;
    if (!m) m = RegisterWindowMessageW(L"TaskbarButtonCreated");
    return m;
}
int buttons_clicked(WPARAM a) {
    int id = LOWORD(a) - FIRST;
    return HIWORD(a) == THBN_CLICKED && id >= PLAY && id <= BEFORE ? id : 0;
}
void buttons_forget(void) { g_given = false; }

// Whether a place in a square from 0 to 1 belongs to the sign.
static bool inside(int sign, float x, float y) {
    float up = fabsf(y - 0.5f);
    if (sign == BACK) x = 1 - x;
    switch (sign) {
    case TRIANGLE: return x >= 0.27f && up <= 0.36f * (0.89f - x) / 0.62f;
    case BARS: return up <= 0.34f && ((x >= 0.22f && x <= 0.41f) || (x >= 0.59f && x <= 0.78f));
    default: return (x >= 0.16f && up <= 0.34f * (0.72f - x) / 0.56f) || (up <= 0.34f && x >= 0.73f && x <= 0.84f);
    }
}
static HICON draw_sign(int sign, int size, uint32_t ink) {
    BITMAPINFO b = { .bmiHeader = { .biSize = sizeof b.bmiHeader, .biWidth = size, .biHeight = -size, .biPlanes = 1, .biBitCount = 32 } };
    uint32_t *p = NULL;
    HBITMAP picture = CreateDIBSection(NULL, &b, DIB_RGB_COLORS, (void **)&p, NULL, 0), mask = CreateBitmap(size, size, 1, 1, NULL);
    HICON made = NULL;
    if (picture && mask) {
        for (int y = 0; y < size; y++) for (int x = 0; x < size; x++) {
            uint32_t in = 0;
            for (int k = 0; k < 64; k++) in += inside(sign, ((float)x + ((float)(k % 8) + 0.5f) / 8) / (float)size, ((float)y + ((float)(k / 8) + 0.5f) / 8) / (float)size);
            p[y * size + x] = in * 255 / 64 << 24 | ink;
        }
        made = CreateIconIndirect(&(ICONINFO){ .fIcon = TRUE, .hbmMask = mask, .hbmColor = picture });
    }
    if (picture) DeleteObject(picture);
    if (mask) DeleteObject(mask);
    return made;
}
// Light signs on a dark taskbar, dark ones on a light.
static void take_signs(HWND window) {
    DWORD light = 0, n = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"SystemUsesLightTheme", RRF_RT_REG_DWORD, NULL, &light, &n);
    int size = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForWindow(window));
    if (g_signs[0] && size == g_size && g_light == !!light) return;
    g_size = size;
    g_light = light;
    for (int i = 0; i < SIGNS; i++) {
        if (g_signs[i]) DestroyIcon(g_signs[i]);
        g_signs[i] = draw_sign(i, size, light ? 0x1b1b1b : 0xffffff);
    }
}

static THUMBBUTTON button(int id, int sign, const wchar_t *tip, bool live) {
    THUMBBUTTON b = { .dwMask = THB_ICON | THB_TOOLTIP | THB_FLAGS, .iId = (UINT)(FIRST + id), .hIcon = g_signs[sign], .dwFlags = live ? THBF_ENABLED : THBF_DISABLED };
    wcsncpy(b.szTip, tip, ARRAYSIZE(b.szTip) - 1);
    return b;
}
void buttons_show(HWND window, const struct buttons *b) {
    if (g_given && !memcmp(b, &g_last, sizeof *b)) return;
    if (!g_bar) {
        if (FAILED(CoCreateInstance(&CLSID_TaskbarList, NULL, CLSCTX_INPROC_SERVER, &IID_ITaskbarList3, (void **)&g_bar))) return;
        ITaskbarList3_HrInit(g_bar);
    }
    take_signs(window);
    THUMBBUTTON all[] = {
        button(BEFORE, BACK, b->before, b->can_skip),
        button(PLAY, b->plays ? BARS : TRIANGLE, b->play, b->can_play),
        button(NEXT, FORTH, b->next, b->can_skip),
    };
    // They can be added once to each button of the taskbar, and changed from then on. Which it is only the taskbar knows.
    if (!g_given) ITaskbarList3_ThumbBarAddButtons(g_bar, window, 3, all);
    g_given = SUCCEEDED(ITaskbarList3_ThumbBarUpdateButtons(g_bar, window, 3, all));
    g_last = *b;
}
