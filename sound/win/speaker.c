// The speaker on Windows: a ring that Blood writes, and a thread that feeds WASAPI from it.
//
// The ring's part, down to `sm_speaker_unplug`, is the same as in mac/speaker.c. Below it, one thread of ours (`feed`) has the
// device to itself: it opens, starts, fills and stops it, and looks at the wishes (play, volume, flush), which are atomics.
// When the device goes away under the music, the music pauses; when the person chooses another, it moves there.
#define COBJMACROS
#include "sound_win.h"
#include <windows.h>
#include <initguid.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

// The headers name these, and for C no library of Windows holds them.
const CLSID CLSID_MMDeviceEnumerator = { 0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E } };
const IID IID_IMMDeviceEnumerator = { 0xA95664D2, 0x9614, 0x4F35, { 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6 } };
const IID IID_IAudioClient = { 0x1CB9AD4C, 0xDBFA, 0x4C32, { 0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2 } };
const IID IID_IAudioRenderClient = { 0xF294ACFC, 0x3146, 0x4483, { 0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2 } };

#define RATE 44100
#define FADE 441  // frames of a pause, a resume and a flush: 10 ms
#define SWEEP 882 // frames for the volume from 0 to 1: 20 ms
#define TAIL 220  // frames in which the last sample dies away when nothing follows it: 5 ms
#define MOMENTS 256
#define KEPT (3 * RATE) // frames kept behind those handed over, for going back to what was heard

#define MS 1000000ull // in ns
#define NAP (500 * MS)     // from the end of a pause's fade to letting the device sleep
#define TRY (100 * MS)     // between tries to start while Windows settles
#define TRIES (6000 * MS)  // how long to try
#define WATCH (500 * MS)   // a look at the device while it plays, in case no news came
#define DRAIN (1000 * MS)  // the longest wait for the last frames before a change of device

// Atomics that work on another core's cache lines side by side slow each other down.
#define APART _Alignas(128)

// Marks what must never block.
#ifndef REALTIME
#define REALTIME
#endif

// A run of frames given to the device, and when the first of them reaches it.
struct moment {
    _Atomic uint64_t stamp; // odd while it is being written
    _Atomic uint64_t first, count, at;
};

struct sm_speaker {
    float *ring;
    uint64_t mask;
    uint64_t room; // most frames that may lie in the ring

    // The caller's side. Counts of frames since the beginning, so they only grow.
    APART _Atomic uint64_t written;
    _Atomic uint64_t flushed; // everything before this frame is to be dropped
    _Atomic uint64_t last;    // no more is coming after this frame
    _Atomic bool playing;
    _Atomic float volume;
    _Atomic uint64_t floor; // the latest answer of `heard`

    // The callback's side.
    APART _Atomic uint64_t read;
    _Atomic uint64_t moment_count;
    _Atomic uint64_t underruns, missing;
    _Atomic bool quiet;  // has faded out
    _Atomic bool inside; // it is running right now
    _Atomic uint64_t beats; // how often it ran
    float fade;         // 0 silent, 1 open
    float level;        // the volume on its way
    float before[2];    // the last frame given out
    float tail[2];      // where the sound broke off, and how much of its dying away is left
    uint32_t tail_left;
    bool starved;
    uint64_t dropped;   // the last flush that was done
    uint64_t stamp_seen, stamp_frames;
    struct moment moments[MOMENTS];

    // Set by the feeding thread.
    APART _Atomic bool hold;    // fade out and wait, though the wish is to play
    _Atomic uint64_t forgotten; // moments before this one no longer count
    _Atomic bool closing, unplugged;
    _Atomic int32_t error;
    _Atomic uint64_t latency; // ns from the first frame's time to the ear

    // The feeding thread's own.
    HANDLE thread, wake, due, ready;
    int32_t first_error;
    IMMDeviceEnumerator *all;
    IMMDevice *device;
    IAudioClient *client;
    IAudioRenderClient *into;
    wchar_t *id;     // of `device`
    UINT32 size;     // frames its buffer holds
    uint64_t looked; // when the default output was last asked for
    uint64_t hold_since, idle_since, tries_since;
};

static uint64_t now_ns(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    uint64_t q = (uint64_t)t.QuadPart, r = (uint64_t)f.QuadPart;
    return q / r * 1000000000 + q % r * 1000000000 / r;
}

// ---- Filling the device's buffer ----

static void remember(struct sm_speaker *s, uint64_t first, uint64_t count, uint64_t at) REALTIME {
    if (!count) return;
    uint64_t n = atomic_load_explicit(&s->moment_count, memory_order_relaxed);
    struct moment *m = &s->moments[n % MOMENTS];
    atomic_store_explicit(&m->stamp, 2 * n + 1, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    atomic_store_explicit(&m->first, first, memory_order_relaxed);
    atomic_store_explicit(&m->count, count, memory_order_relaxed);
    atomic_store_explicit(&m->at, at, memory_order_relaxed);
    atomic_store_explicit(&m->stamp, 2 * n + 2, memory_order_release);
    atomic_store_explicit(&s->moment_count, n + 1, memory_order_release);
}

// One frame towards `open`. Smooth at both ends.
static float step_fade(struct sm_speaker *s, bool open) REALTIME {
    const float step = 1.0f / FADE;
    if (open) s->fade = s->fade + step < 1 ? s->fade + step : 1;
    else s->fade = s->fade - step > 0.5f * step ? s->fade - step : 0;
    return s->fade * s->fade * (3 - 2 * s->fade);
}

static float step_level(struct sm_speaker *s, float want) REALTIME {
    const float step = 1.0f / SWEEP;
    if (s->level < want) s->level = s->level + step < want ? s->level + step : want;
    else if (s->level > want) s->level = s->level - step > want ? s->level - step : want;
    return s->level;
}

// Plays up to `n` frames from the ring, fading towards `open`; ends early when it is closed.
static uint32_t play(struct sm_speaker *s, float *out, uint64_t from, uint32_t n, bool open) REALTIME {
    float want = atomic_load_explicit(&s->volume, memory_order_relaxed);
    if (s->fade == 0) s->level = want; // nobody hears it jump
    uint32_t i = 0;
    while (i < n) {
        if (open && s->fade == 1 && s->level == want) {
            // The usual case: whole pieces.
            uint64_t at = (from + i) & s->mask;
            uint64_t piece = s->mask + 1 - at < n - i ? s->mask + 1 - at : n - i;
            if (want == 1) memcpy(out + 2 * i, s->ring + 2 * at, piece * 8);
            else for (uint64_t k = 0; k < 2 * piece; k++) out[2 * i + k] = s->ring[2 * at + k] * want;
            i += (uint32_t)piece;
            continue;
        }
        if (!open && s->fade == 0) break;
        float gain = step_fade(s, open) * step_level(s, want);
        const float *in = s->ring + 2 * ((from + i) & s->mask);
        out[2 * i] = in[0] * gain;
        out[2 * i + 1] = in[1] * gain;
        i++;
    }
    return i;
}

// Adds what is left of the tail to the frames `from` to `to`, whatever is there: silence or a new start.
static void add_tail(struct sm_speaker *s, float *out, uint32_t from, uint32_t to) REALTIME {
    for (uint32_t i = from; i < to && s->tail_left; i++) {
        float gain = (float)--s->tail_left / TAIL;
        out[2 * i] += s->tail[0] * gain;
        out[2 * i + 1] += s->tail[1] * gain;
    }
}

// The sound ends before frame `i` without having faded: its last sample shall die away, not fall.
static void break_off(struct sm_speaker *s, const float *out, uint32_t i) REALTIME {
    if (s->fade == 0) return;
    s->tail[0] = i ? out[2 * i - 2] : s->before[0];
    s->tail[1] = i ? out[2 * i - 1] : s->before[1];
    s->tail_left = TAIL;
    s->fade = 0;
}

// Fills `out` with `n` frames, the first of which reaches the device at `at` (ns).
static void render(struct sm_speaker *s, float *out, uint32_t n, uint64_t at) REALTIME {
    uint64_t read = atomic_load_explicit(&s->read, memory_order_relaxed);
    bool playing = atomic_load_explicit(&s->playing, memory_order_acquire) &&
                   !atomic_load_explicit(&s->hold, memory_order_acquire);
    // First `flushed`, then `written`: what was written is never less than what was flushed.
    uint64_t flushed = atomic_load_explicit(&s->flushed, memory_order_acquire);
    uint64_t written = atomic_load_explicit(&s->written, memory_order_acquire);

    uint32_t done = 0;
    bool dropping = flushed != s->dropped;
    if (dropping) {
        // Fade out over what is about to be dropped, then go on behind it.
        uint64_t old = flushed - read;
        uint32_t k = play(s, out, read, old < n ? (uint32_t)old : n, false);
        remember(s, read, k, at);
        add_tail(s, out, 0, k);
        done = k;
        if (s->fade == 0 || k == old) {
            break_off(s, out, k);
            read = s->dropped = flushed;
            dropping = s->starved = false;
        } else {
            read += k;
        }
    }
    if (done < n && !dropping) {
        uint64_t have = written - read;
        uint32_t want = have < n - done ? (uint32_t)have : n - done;
        uint32_t k = play(s, out + 2 * done, read, want, playing);
        remember(s, read, k, at + (uint64_t)done * 1000000000 / RATE);
        add_tail(s, out, done, done + k);
        if (k) s->starved = false;
        read += k;
        done += k;
        bool finished = atomic_load_explicit(&s->last, memory_order_relaxed) == written;
        // Before the first frame after a flush nobody misses anything yet.
        if (done < n && playing && !finished && read > flushed) {
            if (!s->starved) atomic_fetch_add_explicit(&s->underruns, 1, memory_order_relaxed);
            atomic_fetch_add_explicit(&s->missing, n - done, memory_order_relaxed);
            s->starved = true;
        }
    }
    if (done < n) {
        break_off(s, out, done);
        memset(out + 2 * done, 0, (size_t)(n - done) * 8);
        add_tail(s, out, done, n);
    }
    if (n) memcpy(s->before, out + 2 * n - 2, sizeof s->before);
    atomic_store_explicit(&s->quiet, s->fade == 0 && s->tail_left == 0, memory_order_relaxed);
    atomic_store_explicit(&s->read, read, memory_order_release);
}
// ---- The caller's side ----

struct sm_speaker *sm_speaker_new(uint64_t room) {
    uint64_t size = 1024;
    while (size < room + KEPT) size *= 2;
    struct sm_speaker *s = _aligned_malloc(sizeof *s, 128);
    if (!s) return NULL;
    memset(s, 0, sizeof *s);
    s->ring = calloc(size, 8);
    if (!s->ring) { _aligned_free(s); return NULL; }
    s->mask = size - 1;
    s->room = room;
    s->last = UINT64_MAX;
    s->volume = 1;
    s->quiet = true;
    return s;
}

uint64_t sm_speaker_write(struct sm_speaker *s, const float *in, size_t samples) {
    uint64_t written = atomic_load_explicit(&s->written, memory_order_relaxed);
    uint64_t used = written - atomic_load_explicit(&s->read, memory_order_acquire);
    uint64_t n = samples / 2;
    if (used >= s->room) return 0;
    if (n > s->room - used) n = s->room - used;
    uint64_t at = written & s->mask, piece = s->mask + 1 - at < n ? s->mask + 1 - at : n;
    memcpy(s->ring + 2 * at, in, piece * 8);
    memcpy(s->ring, in + 2 * piece, (n - piece) * 8);
    atomic_store_explicit(&s->written, written + n, memory_order_release);
    return n;
}

static void soon(struct sm_speaker *s);

void sm_speaker_play(struct sm_speaker *s, bool on) {
    if (on) {
        s->unplugged = false;
        s->error = 0;
    }
    s->playing = on;
    soon(s);
}

void sm_speaker_flush(struct sm_speaker *s) {
    atomic_store_explicit(&s->flushed, atomic_load_explicit(&s->written, memory_order_relaxed), memory_order_release);
    soon(s);
}

void sm_speaker_finish(struct sm_speaker *s) { s->last = atomic_load_explicit(&s->written, memory_order_relaxed); }

void sm_speaker_volume(struct sm_speaker *s, float volume) {
    s->volume = volume > 1 ? 1 : volume > 0 ? volume : 0;
}

// The frame that sounds at `now`: the newest run that has begun by then says how far we are.
static uint64_t sounding(struct sm_speaker *s, uint64_t now) {
    uint64_t late = s->latency;
    now = now > late ? now - late : 0;
    uint64_t count = atomic_load_explicit(&s->moment_count, memory_order_acquire), oldest = 0;
    uint64_t forgotten = atomic_load_explicit(&s->forgotten, memory_order_acquire);
    for (uint64_t k = 1; k + forgotten <= count && k < MOMENTS - 8; k++) {
        struct moment *m = &s->moments[(count - k) % MOMENTS];
        uint64_t stamp = atomic_load_explicit(&m->stamp, memory_order_acquire);
        uint64_t first = atomic_load_explicit(&m->first, memory_order_relaxed);
        uint64_t frames = atomic_load_explicit(&m->count, memory_order_relaxed);
        uint64_t at = atomic_load_explicit(&m->at, memory_order_relaxed);
        atomic_thread_fence(memory_order_acquire);
        if (stamp != 2 * (count - k) + 2 || atomic_load_explicit(&m->stamp, memory_order_relaxed) != stamp) break;
        if (at <= now) {
            uint64_t gone = (now - at) >= 10000000000 ? frames : (now - at) * RATE / 1000000000;
            return first + (gone < frames ? gone : frames);
        }
        oldest = first;
    }
    return oldest;
}

// The same, but never less than an answer before: a change of device changes the latency, and what was
// heard stays heard. Only `go_back` takes it back.
static uint64_t heard_by(struct sm_speaker *s, uint64_t now) {
    uint64_t floor = atomic_load(&s->floor), at;
    do {
        at = sounding(s, now);
        if (at < floor) at = floor;
    } while (!atomic_compare_exchange_strong(&s->floor, &floor, at));
    return at;
}

void sm_speaker_state(struct sm_speaker *s, uint64_t now, struct sm_speaker_state *out) {
    uint64_t at = heard_by(s, now ? now : now_ns()), flushed = s->flushed;
    // `written` last: it is never behind the others.
    uint64_t read = s->read, written = s->written;
    out->heard = at > flushed ? at - flushed : 0;
    out->queued = written - (read > flushed ? read : flushed);
    if (out->queued > s->mask + 1) out->queued = s->mask + 1; // asked beside a busy writer
    out->underruns = s->underruns;
    out->missing = s->missing;
    out->latency_ns = s->latency;
    out->error = s->error;
    out->playing = s->playing;
    out->unplugged = s->unplugged;
}

void sm_speaker_pull(struct sm_speaker *s, float *out, size_t samples, uint64_t at) {
    render(s, out, (uint32_t)(samples / 2), at);
}

// Only while no callback runs: the frames from `heard` on are to be played again. They were handed
// over, but the device never played them.
static void go_back(struct sm_speaker *s, uint64_t heard) {
    uint64_t read = s->read, most = s->mask + 1 - s->room;
    if (heard + most < read) heard = read - most;
    if (heard > read) heard = read;
    // A flush was before or after it all; what it drops stays dropped.
    if (heard < s->dropped) heard = s->dropped;
    s->forgotten = s->moment_count;
    s->floor = heard;
    if (s->dropped != s->flushed) heard = s->dropped = s->flushed;
    s->read = heard;
    s->fade = 0;
    s->tail_left = 0;
    s->before[0] = s->before[1] = 0;
    s->starved = false;
    s->quiet = true;
}

void sm_speaker_unplug(struct sm_speaker *s) {
    s->playing = false;
    s->unplugged = true;
    go_back(s, heard_by(s, now_ns()));
}

// ---- The feeding thread ----

static void soon(struct sm_speaker *s) { if (s->wake) SetEvent(s->wake); }

static HRESULT default_device(struct sm_speaker *s, IMMDevice **out, wchar_t **id) {
    *out = NULL;
    HRESULT e = IMMDeviceEnumerator_GetDefaultAudioEndpoint(s->all, eRender, eConsole, out);
    if (SUCCEEDED(e) && FAILED(e = IMMDevice_GetId(*out, id))) { IMMDevice_Release(*out); *out = NULL; }
    return e;
}

static bool is_there(IMMDevice *d) {
    DWORD state = 0;
    return d && SUCCEEDED(IMMDevice_GetState(d, &state)) && state == DEVICE_STATE_ACTIVE;
}

// Lets go of the device. What it was given and never played will be played again.
static void drop_unit(struct sm_speaker *s, uint64_t heard) {
    if (s->client) IAudioClient_Stop(s->client);
    go_back(s, heard);
    if (s->into) IAudioRenderClient_Release(s->into);
    if (s->client) IAudioClient_Release(s->client);
    if (s->device) IMMDevice_Release(s->device);
    CoTaskMemFree(s->id);
    s->into = NULL; s->client = NULL; s->device = NULL; s->id = NULL;
    s->hold = false;
}

// Gives the device what fits. The first of these frames is heard after those that wait there already.
static HRESULT fill(struct sm_speaker *s) {
    UINT32 waiting = 0;
    HRESULT e = IAudioClient_GetCurrentPadding(s->client, &waiting);
    if (FAILED(e) || waiting >= s->size) return e;
    BYTE *out;
    UINT32 n = s->size - waiting;
    e = IAudioRenderClient_GetBuffer(s->into, n, &out);
    if (FAILED(e)) return e;
    render(s, (float *)out, n, now_ns() + (uint64_t)waiting * 1000000000 / RATE);
    atomic_fetch_add_explicit(&s->beats, 1, memory_order_relaxed);
    return IAudioRenderClient_ReleaseBuffer(s->into, n, 0);
}

static HRESULT start(struct sm_speaker *s) {
    HRESULT e = default_device(s, &s->device, &s->id);
    if (SUCCEEDED(e)) e = IMMDevice_Activate(s->device, &IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&s->client);
    WAVEFORMATEX ours = { .wFormatTag = WAVE_FORMAT_IEEE_FLOAT, .nChannels = 2, .nSamplesPerSec = RATE, .nAvgBytesPerSec = RATE * 8, .nBlockAlign = 8, .wBitsPerSample = 32 };
    // Windows brings it to the device's own rate, with its better resampler. 40 ms: enough for a busy machine.
    if (SUCCEEDED(e)) e = IAudioClient_Initialize(s->client, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 400000, 0, &ours, NULL);
    if (SUCCEEDED(e)) e = IAudioClient_SetEventHandle(s->client, s->due);
    if (SUCCEEDED(e)) e = IAudioClient_GetBufferSize(s->client, &s->size);
    if (SUCCEEDED(e)) e = IAudioClient_GetService(s->client, &IID_IAudioRenderClient, (void **)&s->into);
    REFERENCE_TIME late = 0;
    if (SUCCEEDED(e) && SUCCEEDED(IAudioClient_GetStreamLatency(s->client, &late))) s->latency = (uint64_t)late * 100;
    if (SUCCEEDED(e)) e = fill(s);
    if (SUCCEEDED(e)) e = IAudioClient_Start(s->client);
    return e;
}

// One look at everything, and the next thing done. Answers for how many ms there is nothing to do.
static DWORD step(struct sm_speaker *s) {
    uint64_t now = now_ns();

    // 1. The device wants more, or is gone.
    if (s->client && FAILED(fill(s))) {
        bool there = is_there(s->device);
        drop_unit(s, heard_by(s, now));
        // It went away under the music: pause, and keep what wasn't heard. One that only got another format is opened anew.
        if (s->playing && !there) { s->playing = false; s->unplugged = true; }
    }

    // 2. Is another one the default now? Then fade, let the last frames be heard, and go there.
    if (s->client && s->playing && !s->hold && now - s->looked > WATCH) {
        s->looked = now;
        IMMDevice *d;
        wchar_t *id;
        if (SUCCEEDED(default_device(s, &d, &id))) {
            if (wcscmp(id, s->id)) { s->hold = true; s->hold_since = now; }
            CoTaskMemFree(id);
            IMMDevice_Release(d);
        }
    }
    if (s->hold && !((!s->quiet || heard_by(s, now) < s->read) && now - s->hold_since < DRAIN)) drop_unit(s, heard_by(s, now));

    // 3. Play, if that is the wish.
    if (s->playing && !s->client) {
        s->idle_since = 0;
        s->looked = now;
        HRESULT e = start(s);
        if (FAILED(e)) {
            drop_unit(s, heard_by(s, now));
            if (!s->tries_since) s->tries_since = now;
            if (now - s->tries_since < TRIES) return TRY / MS;
            s->error = e;
            s->playing = false;
        }
        s->tries_since = 0;
    }
    if (s->playing) { s->idle_since = 0; return WATCH / MS; }
    s->tries_since = 0;

    // 4. Paused: let the fade reach the ear, then let the device sleep.
    if (s->client) {
        if (!s->idle_since) s->idle_since = now;
        if (now - s->idle_since < NAP + s->latency) return NAP / MS;
        drop_unit(s, heard_by(s, now));
    }
    s->idle_since = 0;
    // Nobody fills a buffer now: drop what was flushed here.
    if (s->dropped != s->flushed) go_back(s, s->flushed);
    return INFINITE;
}

static DWORD WINAPI feed(void *p) {
    struct sm_speaker *s = p;
    HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    HRESULT e = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator, (void **)&s->all);
    if (SUCCEEDED(e)) {
        IMMDevice *d;
        wchar_t *id;
        e = default_device(s, &d, &id);
        if (SUCCEEDED(e)) { CoTaskMemFree(id); IMMDevice_Release(d); }
    }
    s->first_error = FAILED(e) ? e : 0;
    SetEvent(s->ready);
    if (SUCCEEDED(e)) {
        DWORD task = 0, ms = INFINITE;
        HANDLE much = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
        HANDLE both[2] = { s->wake, s->due };
        for (;;) {
            WaitForMultipleObjects(2, both, FALSE, ms);
            if (s->closing) break;
            ms = step(s);
        }
        drop_unit(s, s->floor);
        if (much) AvRevertMmThreadCharacteristics(much);
    }
    if (s->all) IMMDeviceEnumerator_Release(s->all);
    s->all = NULL;
    if (SUCCEEDED(com)) CoUninitialize();
    return 0;
}

int32_t sm_speaker_connect(struct sm_speaker *s) {
    s->ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    s->due = CreateEventW(NULL, FALSE, FALSE, NULL);
    s->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->ready || !s->due || !s->wake) return E_OUTOFMEMORY;
    s->thread = CreateThread(NULL, 0, feed, s, 0, NULL);
    if (!s->thread) return E_OUTOFMEMORY;
    WaitForSingleObject(s->ready, INFINITE);
    return s->first_error;
}

void sm_speaker_free(struct sm_speaker *s) {
    if (!s) return;
    if (s->thread) {
        s->playing = false;
        soon(s);
        // A fade, not a click, if it was playing.
        for (int i = 0; i < 6 && !s->quiet; i++) Sleep(10);
        s->closing = true;
        soon(s);
        WaitForSingleObject(s->thread, INFINITE);
        CloseHandle(s->thread);
    }
    if (s->ready) CloseHandle(s->ready);
    if (s->due) CloseHandle(s->due);
    if (s->wake) CloseHandle(s->wake);
    free(s->ring);
    _aligned_free(s);
}
