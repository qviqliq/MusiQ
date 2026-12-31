// Another process's sound, and that of its children, taken before it is heard.
//
// Windows hands out what a process plays after the volume it has in the mixer. So where it is to be mute, that volume is
// set to -80 dB, which nobody hears, and what comes is made as much louder again: the samples are floats all the way, so
// nothing is lost. When the tap closes the volume goes back up; Windows remembers it beyond the process, so whoever opens a
// tap also puts right what a crash of ours left behind.
//
// One thread of ours does it all. It looks four times a second for the process and its places in the mixer.
#define COBJMACROS
#include "sound_win.h"
#include <windows.h>
#include <initguid.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <tlhelp32.h>
#include <stdlib.h>
#include <string.h>

DEFINE_GUID(tap_enumerator, 0xBCDE0395, 0xE52F, 0x467C, 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E);
DEFINE_GUID(tap_i_enumerator, 0xA95664D2, 0x9614, 0x4F35, 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6);
DEFINE_GUID(tap_i_client, 0x1CB9AD4C, 0xDBFA, 0x4C32, 0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2);
DEFINE_GUID(tap_i_capture, 0xC8ADBD64, 0xE71E, 0x48A0, 0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17);
DEFINE_GUID(tap_i_manager, 0x77AA99A0, 0x1BD6, 0x484F, 0x8B, 0xC7, 0x2C, 0x65, 0x4C, 0x9A, 0x9B, 0x6F);
DEFINE_GUID(tap_i_control, 0xBFB7FF88, 0x7239, 0x4FC9, 0x8F, 0xA2, 0x07, 0xC9, 0x50, 0xBE, 0x9C, 0x6D);
DEFINE_GUID(tap_i_volume, 0x87CE5498, 0x68D6, 0x44E5, 0x92, 0x15, 0x6D, 0xA4, 0x7E, 0xF8, 0x83, 0xD8);
DEFINE_GUID(tap_i_handler, 0x41D949AB, 0x9862, 0x444A, 0x80, 0xF6, 0xC2, 0x61, 0x33, 0x4D, 0xA5, 0xEB);
DEFINE_GUID(tap_i_agile, 0x94EA2B94, 0xE9CC, 0x49E0, 0xC0, 0xFF, 0xEE, 0x64, 0xCA, 0x8F, 0x5B, 0x90);

#define RATE 44100
#define ROOM 88200 // frames
#define LOOK 250   // ms
#define HUSH 0.0001f

struct sm_tap {
    DWORD pid;
    bool mute;
    HANDLE thread, wake, due;
    IAudioClient *client;
    IAudioCaptureClient *from;
    ULONGLONG tried;
    SRWLOCK lock; // for what follows
    bool closing, open;
    int32_t error;
    ULONGLONG opened, sounded;
    uint64_t in, out;
    float ring[2 * ROOM];
};

// ---- Being told that the sound is ours

struct waiter { IActivateAudioInterfaceCompletionHandler face; LONG count; HANDLE done; };
static HRESULT STDMETHODCALLTYPE ask(IActivateAudioInterfaceCompletionHandler *h, REFIID id, void **out) {
    bool ok = IsEqualIID(id, &IID_IUnknown) || IsEqualIID(id, &tap_i_handler) || IsEqualIID(id, &tap_i_agile);
    *out = ok ? h : NULL;
    if (ok) IActivateAudioInterfaceCompletionHandler_AddRef(h);
    return ok ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE keep(IActivateAudioInterfaceCompletionHandler *h) { return (ULONG)InterlockedIncrement(&((struct waiter *)h)->count); }
static ULONG STDMETHODCALLTYPE let_go(IActivateAudioInterfaceCompletionHandler *h) {
    struct waiter *w = (struct waiter *)h;
    LONG n = InterlockedDecrement(&w->count);
    if (!n) { CloseHandle(w->done); free(w); }
    return (ULONG)n;
}
static HRESULT STDMETHODCALLTYPE done(IActivateAudioInterfaceCompletionHandler *h, IActivateAudioInterfaceAsyncOperation *op) {
    (void)op;
    SetEvent(((struct waiter *)h)->done);
    return S_OK;
}
static IActivateAudioInterfaceCompletionHandlerVtbl waiting = { ask, keep, let_go, done };

static HRESULT client_of(DWORD pid, IAudioClient **out) {
    AUDIOCLIENT_ACTIVATION_PARAMS p = { .ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK };
    p.ProcessLoopbackParams.TargetProcessId = pid;
    p.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
    PROPVARIANT v = { .vt = VT_BLOB };
    v.blob.cbSize = sizeof p;
    v.blob.pBlobData = (BYTE *)&p;
    struct waiter *w = calloc(1, sizeof *w);
    if (!w) return E_OUTOFMEMORY;
    w->face.lpVtbl = &waiting;
    w->count = 1;
    w->done = CreateEventW(NULL, TRUE, FALSE, NULL);
    IActivateAudioInterfaceAsyncOperation *op = NULL;
    HRESULT e = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, &tap_i_client, &v, &w->face, &op);
    if (SUCCEEDED(e) && WaitForSingleObject(w->done, 3000) != WAIT_OBJECT_0) e = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    IUnknown *got = NULL;
    HRESULT how = E_FAIL;
    if (SUCCEEDED(e)) e = IActivateAudioInterfaceAsyncOperation_GetActivateResult(op, &how, &got);
    if (SUCCEEDED(e)) e = how;
    if (SUCCEEDED(e) && got) e = IUnknown_QueryInterface(got, &tap_i_client, (void **)out);
    if (got) IUnknown_Release(got);
    if (op) IActivateAudioInterfaceAsyncOperation_Release(op);
    IActivateAudioInterfaceCompletionHandler_Release(&w->face);
    return e;
}

// ---- The mixer

#define KIN 32
// The process and those it started.
static int kin(DWORD pid, DWORD *out) {
    int n = 0;
    out[n++] = pid;
    HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (all == INVALID_HANDLE_VALUE) return n;
    for (int k = 0; k < n; k++) {
        PROCESSENTRY32W p = { .dwSize = sizeof p };
        for (BOOL ok = Process32FirstW(all, &p); ok && n < KIN; ok = Process32NextW(all, &p))
            if (p.th32ParentProcessID == out[k] && p.th32ProcessID != out[k]) {
                int i = 0;
                while (i < n && out[i] != p.th32ProcessID) i++;
                if (i == n) out[n++] = p.th32ProcessID;
            }
    }
    CloseHandle(all);
    return n;
}

// Sets the volume of every place the process has in the mixer, on whichever device; -1 leaves it. Answers how many there are.
static int set_level(DWORD pid, float level) {
    DWORD ours[KIN];
    int many = kin(pid, ours), found = 0;
    IMMDeviceEnumerator *all = NULL;
    IMMDeviceCollection *devices = NULL;
    UINT count = 0;
    if (FAILED(CoCreateInstance(&tap_enumerator, NULL, CLSCTX_ALL, &tap_i_enumerator, (void **)&all))) return 0;
    if (SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(all, eRender, DEVICE_STATE_ACTIVE, &devices))) IMMDeviceCollection_GetCount(devices, &count);
    for (UINT d = 0; d < count; d++) {
        IMMDevice *device = NULL;
        IAudioSessionManager2 *manager = NULL;
        IAudioSessionEnumerator *places = NULL;
        int n = 0;
        if (SUCCEEDED(IMMDeviceCollection_Item(devices, d, &device)) && SUCCEEDED(IMMDevice_Activate(device, &tap_i_manager, CLSCTX_ALL, NULL, (void **)&manager))
            && SUCCEEDED(IAudioSessionManager2_GetSessionEnumerator(manager, &places))) IAudioSessionEnumerator_GetCount(places, &n);
        for (int i = 0; i < n; i++) {
            IAudioSessionControl *place = NULL;
            IAudioSessionControl2 *more = NULL;
            ISimpleAudioVolume *volume = NULL;
            DWORD whose = 0;
            if (SUCCEEDED(IAudioSessionEnumerator_GetSession(places, i, &place)) && SUCCEEDED(IAudioSessionControl_QueryInterface(place, &tap_i_control, (void **)&more))
                && SUCCEEDED(IAudioSessionControl2_GetProcessId(more, &whose))) {
                bool mine = false;
                for (int k = 0; k < many; k++) mine |= ours[k] == whose;
                float is = -1;
                if (mine && SUCCEEDED(IAudioSessionControl2_QueryInterface(more, &tap_i_volume, (void **)&volume)) && SUCCEEDED(ISimpleAudioVolume_GetMasterVolume(volume, &is))) {
                    found++;
                    if (level >= 0 && is != level) ISimpleAudioVolume_SetMasterVolume(volume, level, NULL);
                }
            }
            if (volume) ISimpleAudioVolume_Release(volume);
            if (more) IAudioSessionControl2_Release(more);
            if (place) IAudioSessionControl_Release(place);
        }
        if (places) IAudioSessionEnumerator_Release(places);
        if (manager) IAudioSessionManager2_Release(manager);
        if (device) IMMDevice_Release(device);
    }
    if (devices) IMMDeviceCollection_Release(devices);
    IMMDeviceEnumerator_Release(all);
    return found;
}

// ---- The thread

static void shut(struct sm_tap *t) {
    if (t->client) IAudioClient_Stop(t->client);
    if (t->from) IAudioCaptureClient_Release(t->from);
    if (t->client) IAudioClient_Release(t->client);
    t->from = NULL;
    t->client = NULL;
    AcquireSRWLockExclusive(&t->lock);
    t->open = false;
    ReleaseSRWLockExclusive(&t->lock);
}

static HRESULT listen_to(struct sm_tap *t) {
    WAVEFORMATEX ours = { .wFormatTag = WAVE_FORMAT_IEEE_FLOAT, .nChannels = 2, .nSamplesPerSec = RATE, .nAvgBytesPerSec = RATE * 8, .nBlockAlign = 8, .wBitsPerSample = 32 };
    HRESULT e = client_of(t->pid, &t->client);
    if (SUCCEEDED(e)) e = IAudioClient_Initialize(t->client, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 200000, 0, &ours, NULL);
    if (SUCCEEDED(e)) e = IAudioClient_SetEventHandle(t->client, t->due);
    if (SUCCEEDED(e)) e = IAudioClient_GetService(t->client, &tap_i_capture, (void **)&t->from);
    if (SUCCEEDED(e)) e = IAudioClient_Start(t->client);
    return e;
}

static void put(struct sm_tap *t, const float *in, uint64_t frames, float gain) {
    AcquireSRWLockExclusive(&t->lock);
    bool sound = false;
    for (uint64_t i = 0; i < frames; i++) {
        float l = in ? in[2 * i] * gain : 0, r = in ? in[2 * i + 1] * gain : 0;
        sound |= l != 0 || r != 0;
        if (t->in - t->out == ROOM) continue; // nobody listens
        float *to = t->ring + 2 * (t->in % ROOM);
        to[0] = l > 1 ? 1 : l < -1 ? -1 : l;
        to[1] = r > 1 ? 1 : r < -1 ? -1 : r;
        t->in++;
    }
    if (sound) t->sounded = GetTickCount64();
    ReleaseSRWLockExclusive(&t->lock);
}

static HRESULT take(struct sm_tap *t, float gain) {
    for (;;) {
        BYTE *b;
        UINT32 n = 0;
        DWORD flags = 0;
        HRESULT e = IAudioCaptureClient_GetBuffer(t->from, &b, &n, &flags, NULL, NULL);
        if (FAILED(e) || e == AUDCLNT_S_BUFFER_EMPTY || !n) return e;
        put(t, flags & AUDCLNT_BUFFERFLAGS_SILENT ? NULL : (const float *)b, n, gain);
        IAudioCaptureClient_ReleaseBuffer(t->from, n);
    }
}

static DWORD WINAPI follow(void *p) {
    struct sm_tap *t = p;
    HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, t->pid);
    HANDLE both[2] = { t->wake, t->due };
    ULONGLONG looked = 0;
    float gain = 1; // against the volume that was set
    while (!t->closing) {
        ULONGLONG now = GetTickCount64();
        if (!process || WaitForSingleObject(process, 0) != WAIT_TIMEOUT) break;
        if (!looked || now - looked >= LOOK) {
            looked = now;
            int places = set_level(t->pid, t->mute ? HUSH : -1);
            if (places && !t->client && (!t->tried || now - t->tried >= 1000)) {
                t->tried = now;
                HRESULT e = listen_to(t);
                if (FAILED(e)) {
                    shut(t);
                    // Better heard by itself than not at all.
                    if (t->mute) set_level(t->pid, 1);
                }
                gain = t->mute ? 1 / HUSH : 1;
                AcquireSRWLockExclusive(&t->lock);
                t->error = FAILED(e) ? e : 0;
                t->open = SUCCEEDED(e);
                t->opened = GetTickCount64();
                ReleaseSRWLockExclusive(&t->lock);
            }
        }
        WaitForMultipleObjects(2, both, FALSE, LOOK);
        if (t->client && FAILED(take(t, gain))) shut(t);
    }
    shut(t);
    if (t->mute && process) set_level(t->pid, 1);
    if (process) CloseHandle(process);
    if (SUCCEEDED(com)) CoUninitialize();
    return 0;
}

// ---- The caller's side

struct sm_tap *sm_tap_new(int32_t pid, bool mute) {
    struct sm_tap *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->pid = (DWORD)pid;
    t->mute = mute;
    if (pid <= 0) return t; // nobody: only `sm_tap_put` fills it
    t->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    t->due = CreateEventW(NULL, FALSE, FALSE, NULL);
    t->thread = t->wake && t->due ? CreateThread(NULL, 0, follow, t, 0, NULL) : NULL;
    if (!t->thread) { sm_tap_free(t); return NULL; }
    return t;
}

void sm_tap_free(struct sm_tap *t) {
    if (!t) return;
    if (t->thread) {
        t->closing = true;
        SetEvent(t->wake);
        WaitForSingleObject(t->thread, INFINITE);
        CloseHandle(t->thread);
    }
    if (t->wake) CloseHandle(t->wake);
    if (t->due) CloseHandle(t->due);
    free(t);
}

void sm_tap_put(struct sm_tap *t, const float *in, size_t samples) { put(t, in, samples / 2, 1); }

uint64_t sm_tap_read(struct sm_tap *t, float *out, size_t samples) {
    AcquireSRWLockExclusive(&t->lock);
    uint64_t n = 0;
    for (; n < samples / 2 && t->out < t->in; n++, t->out++) memcpy(out + 2 * n, t->ring + 2 * (t->out % ROOM), 8);
    ReleaseSRWLockExclusive(&t->lock);
    return n;
}

void sm_tap_state(struct sm_tap *t, struct sm_tap_state *out) {
    memset(out, 0, sizeof *out);
    AcquireSRWLockExclusive(&t->lock);
    ULONGLONG now = GetTickCount64();
    out->waiting = t->in - t->out;
    out->quiet_ms = t->sounded ? now - t->sounded : UINT64_MAX;
    out->open = t->open;
    out->open_ms = t->open ? now - t->opened : 0;
    out->error = t->error;
    ReleaseSRWLockExclusive(&t->lock);
}
