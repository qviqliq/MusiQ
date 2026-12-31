// Now Playing: tells Windows the song, its cover and its place, and hears what is pressed there. Windows has it as a WinRT
// interface only (SystemMediaTransportControls), so this speaks to that by hand. Called on the window's thread; what is
// pressed arrives on threads of Windows' own.
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <roapi.h>
#include <winstring.h>
#include <shcore.h>
#include <wincodec.h>
#include <windows.media.h>
#include <windows.storage.streams.h>
#include <systemmediatransportcontrolsinterop.h>
#include <stdatomic.h>
#include <stdlib.h>
#include "now.h"

typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControls Controls;
typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControls2 Controls2;
typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsDisplayUpdater Shown;
typedef __x_ABI_CWindows_CMedia_CIMusicDisplayProperties Music;
typedef __x_ABI_CWindows_CMedia_CIMusicDisplayProperties2 Music2;
typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsTimelineProperties Line;
typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsButtonPressedEventArgs Pressed;
typedef __x_ABI_CWindows_CMedia_CIPlaybackPositionChangeRequestedEventArgs Sought;
typedef __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStream Bytes;
typedef __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStreamReference Art;
typedef __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStreamReferenceStatics ArtMaker;
typedef __x_ABI_CWindows_CFoundation_CTimeSpan Span;
typedef __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CSystemMediaTransportControlsButtonPressedEventArgs OnPress;
typedef __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CSystemMediaTransportControlsButtonPressedEventArgsVtbl OnPressTable;
typedef __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CPlaybackPositionChangeRequestedEventArgs OnSeek;
typedef __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CPlaybackPositionChangeRequestedEventArgsVtbl OnSeekTable;

// As windows.media.h and windows.storage.streams.h have them; no library does.
DEFINE_GUID(ID_CONTROLS, 0x99fa3ff4, 0x1742, 0x42a6, 0x90, 0x2e, 0x08, 0x7d, 0x41, 0xf9, 0x65, 0xec);
DEFINE_GUID(ID_CONTROLS2, 0xea98d2f6, 0x7f3c, 0x4af2, 0xa5, 0x86, 0x72, 0x88, 0x98, 0x08, 0xef, 0xb1);
DEFINE_GUID(ID_INTEROP, 0xddb0472d, 0xc911, 0x4a1f, 0x86, 0xd9, 0xdc, 0x3d, 0x71, 0xa9, 0x5f, 0x5a);
DEFINE_GUID(ID_MUSIC2, 0x00368462, 0x97d3, 0x44b9, 0xb0, 0x0f, 0x00, 0x8a, 0xfc, 0xef, 0xaf, 0x18);
DEFINE_GUID(ID_LINE, 0x5125316a, 0xc3a2, 0x475b, 0x85, 0x07, 0x93, 0x53, 0x4d, 0xc8, 0x8f, 0x15);
DEFINE_GUID(ID_BYTES, 0x905a0fe1, 0xbc53, 0x11df, 0x8c, 0x49, 0x00, 0x1e, 0x4f, 0xc6, 0x86, 0xda);
DEFINE_GUID(ID_ART_MAKER, 0x857309dc, 0x3fbf, 0x4e7d, 0x98, 0x6f, 0xef, 0x3b, 0x1a, 0x07, 0xa9, 0x64);
DEFINE_GUID(ID_ON_PRESS, 0x0557e996, 0x7b23, 0x5bae, 0xaa, 0x81, 0xea, 0x0d, 0x67, 0x11, 0x43, 0xa4);
DEFINE_GUID(ID_ON_SEEK, 0x44e34f15, 0xbdc0, 0x50a7, 0xac, 0xe4, 0x39, 0xe9, 0x1f, 0xb7, 0x53, 0xf1);

static NowSay g_say;
static Controls *g_c;
static Controls2 *g_c2;
static Art *g_art;
static HSTRING g_album; // whose cover g_art is; the song itself when it has no album
static _Atomic bool g_shown;

#define DROP(p) do { if (p) { (p)->lpVtbl->Release(p); (p) = NULL; } } while (0)

static HSTRING text(const uint8_t *s, uint64_t n) {
    HSTRING h = NULL;
    int k = n ? MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)n, NULL, 0) : 0;
    HSTRING_BUFFER b;
    wchar_t *w;
    if (k <= 0 || FAILED(WindowsPreallocateStringBuffer((UINT32)k, &w, &b))) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)n, w, k);
    if (FAILED(WindowsPromoteStringBuffer(b, &h))) { WindowsDeleteStringBuffer(b); return NULL; }
    return h;
}
static HRESULT factory(const wchar_t *name, REFIID id, void **out) {
    HSTRING_HEADER head;
    HSTRING h;
    HRESULT r = WindowsCreateStringReference(name, (UINT32)wcslen(name), &head, &h);
    return FAILED(r) ? r : RoGetActivationFactory(h, id, out);
}
static HRESULT make(const wchar_t *name, REFIID id, void **out) {
    HSTRING_HEADER head;
    HSTRING h;
    IInspectable *x = NULL;
    HRESULT r = WindowsCreateStringReference(name, (UINT32)wcslen(name), &head, &h);
    if (SUCCEEDED(r)) r = RoActivateInstance(h, &x);
    if (SUCCEEDED(r)) r = x->lpVtbl->QueryInterface(x, id, out);
    DROP(x);
    return r;
}

// ---- what is pressed. The two that listen live as long as the program does, so nobody counts them.

static ULONG STDMETHODCALLTYPE press_count(OnPress *x) { (void)x; return 1; }
static ULONG STDMETHODCALLTYPE seek_count(OnSeek *x) { (void)x; return 1; }
static HRESULT as(REFIID id, REFIID ours, void *x, void **out) {
    bool yes = IsEqualIID(id, &IID_IUnknown) || IsEqualIID(id, &IID_IAgileObject) || IsEqualIID(id, ours);
    *out = yes ? x : NULL;
    return yes ? S_OK : E_NOINTERFACE;
}
static HRESULT STDMETHODCALLTYPE press_as(OnPress *x, REFIID id, void **out) { return as(id, &ID_ON_PRESS, x, out); }
static HRESULT STDMETHODCALLTYPE seek_as(OnSeek *x, REFIID id, void **out) { return as(id, &ID_ON_SEEK, x, out); }
static HRESULT STDMETHODCALLTYPE pressed(OnPress *x, Controls *c, Pressed *e) {
    (void)x; (void)c;
    enum __x_ABI_CWindows_CMedia_CSystemMediaTransportControlsButton b;
    if (!e || FAILED(e->lpVtbl->get_Button(e, &b))) return S_OK;
    switch (b) {
    case SystemMediaTransportControlsButton_Play: g_say(4, 0); break;
    case SystemMediaTransportControlsButton_Pause:
    case SystemMediaTransportControlsButton_Stop: g_say(5, 0); break;
    case SystemMediaTransportControlsButton_Next: g_say(2, 0); break;
    case SystemMediaTransportControlsButton_Previous: g_say(3, 0); break;
    default: break;
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sought(OnSeek *x, Controls *c, Sought *e) {
    (void)x; (void)c;
    Span to;
    if (e && SUCCEEDED(e->lpVtbl->get_RequestedPlaybackPosition(e, &to)) && to.Duration >= 0) g_say(6, (double)to.Duration / 1e7);
    return S_OK;
}
static OnPressTable g_press_table = { press_as, press_count, press_count, pressed };
static OnSeekTable g_seek_table = { seek_as, seek_count, seek_count, sought };
static OnPress g_press = { &g_press_table };
static OnSeek g_seek = { &g_seek_table };

bool now_begin(HWND window, NowSay say) {
    if (g_c) return true;
    // The toolkit may have begun COM on this thread already, one way or the other: both do.
    HRESULT com = RoInitialize(RO_INIT_SINGLETHREADED);
    if (FAILED(com) && com != RPC_E_CHANGED_MODE) return false;
    ISystemMediaTransportControlsInterop *i = NULL;
    EventRegistrationToken t;
    g_say = say;
    if (SUCCEEDED(factory(L"Windows.Media.SystemMediaTransportControls", &ID_INTEROP, (void **)&i))) i->lpVtbl->GetForWindow(i, window, &ID_CONTROLS, (void **)&g_c);
    DROP(i);
    if (!g_c) return false;
    g_c->lpVtbl->put_IsEnabled(g_c, FALSE);
    g_c->lpVtbl->put_IsPlayEnabled(g_c, TRUE);
    g_c->lpVtbl->put_IsPauseEnabled(g_c, TRUE);
    g_c->lpVtbl->put_IsStopEnabled(g_c, TRUE);
    g_c->lpVtbl->put_IsNextEnabled(g_c, TRUE);
    g_c->lpVtbl->put_IsPreviousEnabled(g_c, TRUE);
    g_c->lpVtbl->add_ButtonPressed(g_c, &g_press, &t);
    if (SUCCEEDED(g_c->lpVtbl->QueryInterface(g_c, &ID_CONTROLS2, (void **)&g_c2))) g_c2->lpVtbl->add_PlaybackPositionChangeRequested(g_c2, &g_seek, &t);
    return true;
}
bool now_shown(void) { return atomic_load(&g_shown); }

// ---- what plays

static void tell_song(HSTRING name, HSTRING by, HSTRING album) {
    Shown *d = NULL;
    Music *m = NULL;
    Music2 *m2 = NULL;
    if (FAILED(g_c->lpVtbl->get_DisplayUpdater(g_c, &d))) return;
    d->lpVtbl->put_Type(d, MediaPlaybackType_Music);
    if (SUCCEEDED(d->lpVtbl->get_MusicProperties(d, &m))) {
        m->lpVtbl->put_Title(m, name);
        m->lpVtbl->put_Artist(m, by);
        if (SUCCEEDED(m->lpVtbl->QueryInterface(m, &ID_MUSIC2, (void **)&m2))) m2->lpVtbl->put_AlbumTitle(m2, album);
    }
    d->lpVtbl->put_Thumbnail(d, g_art);
    d->lpVtbl->Update(d);
    DROP(m2);
    DROP(m);
    DROP(d);
}
static void tell_place(double length, double at) {
    Line *l = NULL;
    if (!g_c2 || FAILED(make(L"Windows.Media.SystemMediaTransportControlsTimelineProperties", &ID_LINE, (void **)&l))) return;
    Span zero = { 0 }, end = { (INT64)(length * 1e7) }, here = { (INT64)((at < length ? at : length) * 1e7) };
    l->lpVtbl->put_StartTime(l, zero);
    l->lpVtbl->put_MinSeekTime(l, zero);
    l->lpVtbl->put_EndTime(l, end);
    l->lpVtbl->put_MaxSeekTime(l, end);
    l->lpVtbl->put_Position(l, here);
    g_c2->lpVtbl->UpdateTimelineProperties(g_c2, l);
    DROP(l);
}

// `state`: 0 nothing, 1 plays, 2 is paused. Windows moves the place on by itself while it plays.
void bl_now(const uint8_t *name, uint64_t nn, const uint8_t *by, uint64_t bn, const uint8_t *album, uint64_t an, double length, double at, int32_t state) {
    if (!g_c) return;
    if (state == 0) {
        g_c->lpVtbl->put_PlaybackStatus(g_c, MediaPlaybackStatus_Closed);
        g_c->lpVtbl->put_IsEnabled(g_c, FALSE);
        atomic_store(&g_shown, false);
        return;
    }
    HSTRING n = text(name, nn), b = text(by, bn), a = text(album, an);
    // A cover goes with its album: the next one's comes a moment later, or never.
    INT32 same = 0;
    HSTRING whose = a ? a : n;
    WindowsCompareStringOrdinal(whose, g_album, &same);
    if (same) { // not the same: which comes first
        DROP(g_art);
        WindowsDeleteString(g_album);
        WindowsDuplicateString(whose, &g_album);
    }
    g_c->lpVtbl->put_IsEnabled(g_c, TRUE);
    g_c->lpVtbl->put_PlaybackStatus(g_c, state == 1 ? MediaPlaybackStatus_Playing : MediaPlaybackStatus_Paused);
    tell_song(n, b, a);
    tell_place(length, at);
    atomic_store(&g_shown, true);
    WindowsDeleteString(n);
    WindowsDeleteString(b);
    WindowsDeleteString(a);
}

static HRESULT write_png(IStream *to, const uint8_t *rgba, uint32_t side) {
    IWICImagingFactory *f = NULL;
    IWICBitmap *b = NULL;
    IWICBitmapEncoder *e = NULL;
    IWICBitmapFrameEncode *p = NULL;
    HRESULT r = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&f);
    if (SUCCEEDED(r)) r = IWICImagingFactory_CreateBitmapFromMemory(f, side, side, &GUID_WICPixelFormat32bppRGBA, side * 4, side * side * 4, (BYTE *)rgba, &b);
    if (SUCCEEDED(r)) r = IWICImagingFactory_CreateEncoder(f, &GUID_ContainerFormatPng, NULL, &e);
    if (SUCCEEDED(r)) r = IWICBitmapEncoder_Initialize(e, to, WICBitmapEncoderNoCache);
    if (SUCCEEDED(r)) r = IWICBitmapEncoder_CreateNewFrame(e, &p, NULL);
    if (SUCCEEDED(r)) r = IWICBitmapFrameEncode_Initialize(p, NULL);
    if (SUCCEEDED(r)) r = IWICBitmapFrameEncode_WriteSource(p, (IWICBitmapSource *)b, NULL);
    if (SUCCEEDED(r)) r = IWICBitmapFrameEncode_Commit(p);
    if (SUCCEEDED(r)) r = IWICBitmapEncoder_Commit(e);
    DROP(p);
    DROP(e);
    DROP(b);
    DROP(f);
    return r;
}
// The cover of the song that was told last; bl_now shows it.
void bl_art(const uint8_t *rgba, uint64_t n, uint32_t side) {
    if (!g_c || !side || n != (uint64_t)side * side * 4) return;
    Bytes *s = NULL;
    IStream *to = NULL;
    ArtMaker *m = NULL;
    Art *art = NULL;
    HRESULT r = make(L"Windows.Storage.Streams.InMemoryRandomAccessStream", &ID_BYTES, (void **)&s);
    if (SUCCEEDED(r)) r = CreateStreamOverRandomAccessStream((IUnknown *)s, &IID_IStream, (void **)&to);
    if (SUCCEEDED(r)) r = write_png(to, rgba, side);
    if (SUCCEEDED(r)) r = IStream_Commit(to, STGC_DEFAULT);
    if (SUCCEEDED(r)) r = factory(L"Windows.Storage.Streams.RandomAccessStreamReference", &ID_ART_MAKER, (void **)&m);
    if (SUCCEEDED(r)) r = m->lpVtbl->CreateFromStream(m, s, &art);
    if (SUCCEEDED(r)) { DROP(g_art); g_art = art; }
    DROP(m);
    DROP(to);
    DROP(s);
}
