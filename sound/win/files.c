// Sound files through Windows: any format Media Foundation reads, and AIFF, as stereo f32 at 44.1 kHz.
//
// The file is decoded at its own rate and mixed to stereo. When that isn't ours, a resampler of ours follows. It keeps no state:
// every frame is worked out from the frames around it, so a seek finds the very same samples.
#define COBJMACROS
#include "sound_win.h"
#include <windows.h>
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <propvarutil.h>
#include <wmcodecdsp.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define RATE 44100
#define MOST_CHANNELS 32
#define HALF 48        // frames on each side of the resampler's window, at the lower of the two rates
#define MOST_PHASES 1024
#define RUN_UP 8192    // decoded and thrown away after a seek: AAC leans on what came before
#define NOT_SOUND MF_E_UNSUPPORTED_BYTESTREAM_TYPE

// An MP3: we find its frames, and Windows only decodes them. Its own reader guesses where a frame lies in time.
struct mp3 {
    HANDLE file, map;
    const uint8_t *bytes;
    uint64_t size;
    uint64_t *at; // where every frame begins
    int64_t count, next; // `next` is given to the decoder next
    uint32_t each;       // samples of a frame, 1152 or 576
    int64_t skip;        // the encoder's silence before the music
    int64_t place;       // the number of the next frame of sound that comes out
    IMFTransform *decoder;
};

struct sm_file {
    IMFSourceReader *reader;
    struct mp3 *mp3; // instead of `reader`
    HANDLE aiff; // instead of `reader`
    uint64_t aiff_data;
    uint32_t aiff_bits;
    bool aiff_little, aiff_float, leans;
    uint32_t rate, channels;
    int64_t native_frames, length, at;
    float mix[MOST_CHANNELS][2];
    // Decoded frames in stereo: `have` of them, the first of which is number `first` of the file.
    float *buf;
    size_t have, room;
    int64_t first;
    int64_t from; // what lies before this one, after a seek, isn't sound yet
    bool ended;
    // The resampler: `up` / `down` is ours over theirs. One row of `2 * reach` weights for every phase.
    int64_t up, down, reach;
    float *weights;
};

static int64_t gcd(int64_t a, int64_t b) {
    while (b) { int64_t t = a % b; a = b; b = t; }
    return a;
}

// How loud each speaker of a surround file is on our left and right; `mask` as WAVEFORMATEXTENSIBLE has it.
static void plan_mix(struct sm_file *f, uint32_t mask) {
    memset(f->mix, 0, sizeof f->mix);
    if (f->channels == 1) { f->mix[0][0] = f->mix[0][1] = 1; return; }
    f->mix[0][0] = f->mix[1][1] = 1;
    if (f->channels == 2) return;
    if (!mask) mask = f->channels == 6 ? 0x3f : f->channels == 8 ? 0x63f : 0;
    static const float h = 0.70710678f;
    // Left, right, center, deep, back left and right, left and right of center, back center, side left and right.
    const float loud[11][2] = { { 1, 0 }, { 0, 1 }, { h, h }, { 0, 0 }, { h, 0 }, { 0, h }, { h, 0 }, { 0, h }, { 0.5f, 0.5f }, { h, 0 }, { 0, h } };
    float mix[MOST_CHANNELS][2] = { 0 }, total[2] = { 0, 0 };
    uint32_t c = 0;
    for (uint32_t b = 0; b < 11 && c < f->channels; b++) {
        if (!(mask >> b & 1)) continue;
        for (int k = 0; k < 2; k++) total[k] += mix[c][k] = loud[b][k];
        c++;
    }
    // No layout: the first two are nearly always left and right.
    if (c < f->channels || total[0] == 0 || total[1] == 0) return;
    // Quieter, so that all speakers at once can't pass full scale.
    float most = total[0] > total[1] ? total[0] : total[1];
    for (c = 0; c < f->channels; c++) for (int k = 0; k < 2; k++) f->mix[c][k] = mix[c][k] / most;
}

static bool make_room(struct sm_file *f, size_t n) {
    if (f->have + n <= f->room) return true;
    size_t room = (f->have + n) * 2;
    float *more = realloc(f->buf, room * 8);
    if (!more) return false;
    f->buf = more;
    f->room = room;
    return true;
}

// Puts `n` frames of the file, the first of which is number `at`, behind those that are there.
static int32_t take(struct sm_file *f, const float *in, size_t n, int64_t at) {
    int64_t next = f->first + (int64_t)f->have;
    if (f->have == 0) f->first = next = at > f->from ? at : f->from;
    if (at < next) { // what is there already
        size_t skip = (size_t)(next - at) < n ? (size_t)(next - at) : n;
        in += skip * f->channels;
        n -= skip;
    }
    if (!make_room(f, n)) return E_OUTOFMEMORY;
    float *out = f->buf + 2 * f->have;
    if (f->channels == 2) memcpy(out, in, n * 8);
    else for (size_t i = 0; i < n; i++, in += f->channels) {
        float l = 0, r = 0;
        for (uint32_t c = 0; c < f->channels; c++) { l += in[c] * f->mix[c][0]; r += in[c] * f->mix[c][1]; }
        out[2 * i] = l;
        out[2 * i + 1] = r;
    }
    f->have += n;
    return 0;
}

// ---- AIFF, which Media Foundation doesn't know

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static bool read_at(HANDLE f, uint64_t at, void *out, DWORD n, DWORD *got) {
    OVERLAPPED o = { .Offset = (DWORD)at, .OffsetHigh = (DWORD)(at >> 32) };
    *got = 0;
    return ReadFile(f, out, n, got, &o) || GetLastError() == ERROR_HANDLE_EOF;
}

// False when it is no AIFF, or one that is packed.
static bool open_aiff(struct sm_file *f, struct sm_file_info *info) {
    uint8_t b[64];
    DWORD n;
    if (!read_at(f->aiff, 0, b, 12, &n) || n < 12 || memcmp(b, "FORM", 4) || memcmp(b + 8, "AIF", 3)) return false;
    bool packed_kind = b[11] == 'C', know = false;
    if (!packed_kind && b[11] != 'F') return false;
    uint64_t frames = 0, bytes = 0;
    for (uint64_t at = 12; read_at(f->aiff, at, b, 8, &n) && n == 8 && !(know && f->aiff_data); ) {
        uint32_t size = be32(b + 4);
        if (!memcmp(b, "COMM", 4)) {
            if (!read_at(f->aiff, at + 8, b, packed_kind ? 22 : 18, &n) || n < (packed_kind ? 22u : 18u)) return false;
            f->channels = (uint32_t)b[0] << 8 | b[1];
            frames = be32(b + 2);
            f->aiff_bits = ((uint32_t)b[6] << 8 | b[7]) + 7 & ~7u;
            // The rate is a number of 80 bits.
            int e = ((b[8] & 0x7f) << 8 | b[9]) - 16383;
            f->rate = e >= 0 && e < 31 ? be32(b + 10) >> (31 - e) : 0;
            if (packed_kind) {
                f->aiff_little = !memcmp(b + 18, "sowt", 4);
                f->aiff_float = !memcmp(b + 18, "fl32", 4) || !memcmp(b + 18, "FL32", 4);
                if (!f->aiff_little && !f->aiff_float && memcmp(b + 18, "NONE", 4) && memcmp(b + 18, "twos", 4) && memcmp(b + 18, "in24", 4) && memcmp(b + 18, "in32", 4)) return false;
            }
            know = true;
        } else if (!memcmp(b, "SSND", 4)) {
            if (!read_at(f->aiff, at + 8, b, 8, &n) || n < 8) return false;
            f->aiff_data = at + 16 + be32(b);
            bytes = size - 8;
        }
        at += 8 + (uint64_t)size + (size & 1);
    }
    if (!know || !f->aiff_data || f->aiff_bits < 8 || f->aiff_bits > 32 || (f->aiff_float && f->aiff_bits != 32) || !f->channels) return false;
    uint32_t each = f->channels * f->aiff_bits / 8;
    f->native_frames = (int64_t)(frames < bytes / each ? frames : bytes / each);
    info->format = 'lpcm';
    info->bits = f->aiff_bits;
    info->bit_rate = f->rate * each * 8;
    return true;
}

static int32_t more_aiff(struct sm_file *f) {
    uint8_t raw[24576];
    float s[24576];
    uint32_t w = f->aiff_bits / 8, each = w * f->channels;
    int64_t at = f->first + (int64_t)f->have, left = f->native_frames - at;
    DWORD n = (DWORD)(sizeof raw / each), got = 0;
    if (left <= 0) { f->ended = true; return 0; }
    if ((int64_t)n > left) n = (DWORD)left;
    if (!read_at(f->aiff, f->aiff_data + (uint64_t)at * each, raw, n * each, &got)) return HRESULT_FROM_WIN32(GetLastError());
    n = got / each;
    if (!n) { f->ended = true; return 0; }
    for (size_t i = 0; i < (size_t)n * f->channels; i++) {
        uint32_t v = 0;
        for (uint32_t k = 0; k < w; k++) v |= (uint32_t)raw[i * w + (f->aiff_little ? w - 1 - k : k)] << (24 - 8 * k);
        if (f->aiff_float) memcpy(&s[i], &v, 4);
        else s[i] = (float)((double)(int32_t)v / 2147483648.0);
    }
    return take(f, s, n, at);
}

// ---- Media Foundation

#define SOUND ((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM)

static int32_t open_reader(struct sm_file *f, const wchar_t *path, struct sm_file_info *info) {
    HRESULT e = MFCreateSourceReaderFromURL(path, NULL, &f->reader);
    if (FAILED(e)) return e;
    IMFSourceReader_SetStreamSelection(f->reader, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    e = IMFSourceReader_SetStreamSelection(f->reader, SOUND, TRUE);
    IMFMediaType *own = NULL, *want = NULL, *made = NULL;
    GUID kind = { 0 };
    if (SUCCEEDED(e)) e = IMFSourceReader_GetNativeMediaType(f->reader, SOUND, 0, &own);
    if (SUCCEEDED(e)) e = IMFMediaType_GetGUID(own, &MF_MT_SUBTYPE, &kind);
    UINT32 bits = 0, speed = 0, mask = 0;
    if (own) {
        IMFMediaType_GetUINT32(own, &MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
        IMFMediaType_GetUINT32(own, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, &speed);
    }
    if (SUCCEEDED(e)) e = MFCreateMediaType(&want);
    if (SUCCEEDED(e)) e = IMFMediaType_SetGUID(want, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    if (SUCCEEDED(e)) e = IMFMediaType_SetGUID(want, &MF_MT_SUBTYPE, &MFAudioFormat_Float);
    if (SUCCEEDED(e)) e = IMFSourceReader_SetCurrentMediaType(f->reader, SOUND, NULL, want);
    if (SUCCEEDED(e)) e = IMFSourceReader_GetCurrentMediaType(f->reader, SOUND, &made);
    if (SUCCEEDED(e)) e = IMFMediaType_GetUINT32(made, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &f->rate);
    if (SUCCEEDED(e)) e = IMFMediaType_GetUINT32(made, &MF_MT_AUDIO_NUM_CHANNELS, &f->channels);
    if (SUCCEEDED(e)) { IMFMediaType_GetUINT32(made, &MF_MT_AUDIO_CHANNEL_MASK, &mask); if (f->channels <= MOST_CHANNELS) plan_mix(f, mask); }
    PROPVARIANT v;
    PropVariantInit(&v);
    if (SUCCEEDED(e) && SUCCEEDED(IMFSourceReader_GetPresentationAttribute(f->reader, (DWORD)MF_SOURCE_READER_MEDIASOURCE, &MF_PD_DURATION, &v)) && v.vt == VT_UI8)
        f->native_frames = (int64_t)((double)v.uhVal.QuadPart * f->rate / 1e7 + 0.5);
    PropVariantClear(&v);
    if (own) IMFMediaType_Release(own);
    if (want) IMFMediaType_Release(want);
    if (made) IMFMediaType_Release(made);
    if (FAILED(e)) return e;
    info->format = IsEqualGUID(&kind, &MFAudioFormat_MP3) || IsEqualGUID(&kind, &MFAudioFormat_MPEG) ? '.mp3'
        : IsEqualGUID(&kind, &MFAudioFormat_AAC) ? 'aac ' : IsEqualGUID(&kind, &MFAudioFormat_ALAC) ? 'alac'
        : IsEqualGUID(&kind, &MFAudioFormat_FLAC) ? 'flac'
        : IsEqualGUID(&kind, &MFAudioFormat_PCM) || IsEqualGUID(&kind, &MFAudioFormat_Float) ? 'lpcm' : kind.Data1;
    f->leans = info->format != 'lpcm' && info->format != 'flac' && info->format != 'alac';
    info->bits = f->leans ? 0 : bits;
    info->bit_rate = speed * 8;
    return 0;
}

static int32_t more_read(struct sm_file *f) {
    DWORD flags = 0;
    LONGLONG when = 0;
    IMFSample *s = NULL;
    HRESULT e = IMFSourceReader_ReadSample(f->reader, SOUND, 0, NULL, &flags, &when, &s);
    if (FAILED(e) || flags & MF_SOURCE_READERF_ERROR) { if (s) IMFSample_Release(s); return FAILED(e) ? e : E_FAIL; }
    if (flags & MF_SOURCE_READERF_ENDOFSTREAM) f->ended = true;
    if (!s) return 0;
    IMFMediaBuffer *b = NULL;
    e = IMFSample_ConvertToContiguousBuffer(s, &b);
    BYTE *p;
    DWORD n;
    if (SUCCEEDED(e) && SUCCEEDED(e = IMFMediaBuffer_Lock(b, &p, NULL, &n))) {
        // The time only says where a run begins; within it the frames are counted, as times are rounded.
        int64_t at = f->have ? f->first + (int64_t)f->have : (int64_t)floor((double)when * f->rate / 1e7 + 0.5);
        e = take(f, (const float *)p, n / 4 / f->channels, at);
        IMFMediaBuffer_Unlock(b);
    }
    if (b) IMFMediaBuffer_Release(b);
    IMFSample_Release(s);
    return FAILED(e) ? e : 0;
}

// ---- MP3

// The length in bytes of the frame that begins with `p`; 0 when none does.
static uint32_t frame_of(const uint8_t *p, uint32_t *rate, uint32_t *each, uint32_t *channels, uint32_t *speed) {
    static const uint16_t speeds[2][16] = { { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0 }, { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0 } };
    static const uint32_t rates[3] = { 44100, 48000, 32000 };
    uint32_t version = p[1] >> 3 & 3, k = speeds[version != 3][p[2] >> 4], r = p[2] >> 2 & 3;
    if (p[0] != 0xff || (p[1] & 0xe0) != 0xe0 || version == 1 || (p[1] >> 1 & 3) != 1 || !k || r == 3) return 0;
    *rate = rates[r] >> (version == 3 ? 0 : version == 2 ? 1 : 2);
    *each = version == 3 ? 1152 : 576;
    *channels = p[3] >> 6 == 3 ? 1 : 2;
    *speed = k * 1000;
    return *each / 8 * *speed / *rate + (p[2] >> 1 & 1);
}

static void close_mp3(struct mp3 *m) {
    if (!m) return;
    if (m->decoder) IMFTransform_Release(m->decoder);
    if (m->bytes) UnmapViewOfFile(m->bytes);
    if (m->map) CloseHandle(m->map);
    if (m->file) CloseHandle(m->file);
    free(m->at);
    free(m);
}

// The decoder leaves out as many at every start.
#define LEFT_OUT 528

static HRESULT mp3_decoder(struct sm_file *f, uint32_t speed) {
    struct mp3 *m = f->mp3;
    HRESULT e = CoCreateInstance(&CLSID_CMP3DecMediaObject, NULL, CLSCTX_INPROC_SERVER, &IID_IMFTransform, (void **)&m->decoder);
    if (FAILED(e)) return e;
    MPEGLAYER3WAVEFORMAT w = { .wfx = { WAVE_FORMAT_MPEGLAYER3, (WORD)f->channels, f->rate, speed / 8, 1, 0, MPEGLAYER3_WFX_EXTRA_BYTES }, .wID = MPEGLAYER3_ID_MPEG, .fdwFlags = MPEGLAYER3_FLAG_PADDING_ISO, .nBlockSize = (WORD)(m->each / 8 * speed / f->rate), .nFramesPerBlock = 1 };
    IMFMediaType *in = NULL, *out = NULL;
    e = MFCreateMediaType(&in);
    if (SUCCEEDED(e)) e = MFInitMediaTypeFromWaveFormatEx(in, &w.wfx, sizeof w);
    if (SUCCEEDED(e)) e = IMFTransform_SetInputType(m->decoder, 0, in, 0);
    for (DWORD i = 0; SUCCEEDED(e); i++) {
        GUID kind;
        e = IMFTransform_GetOutputAvailableType(m->decoder, 0, i, &out);
        if (FAILED(e)) break;
        bool right = SUCCEEDED(IMFMediaType_GetGUID(out, &MF_MT_SUBTYPE, &kind)) && IsEqualGUID(&kind, &MFAudioFormat_Float);
        if (right) { e = IMFTransform_SetOutputType(m->decoder, 0, out, 0); IMFMediaType_Release(out); break; }
        IMFMediaType_Release(out);
    }
    if (in) IMFMediaType_Release(in);
    if (SUCCEEDED(e)) e = IMFTransform_ProcessMessage(m->decoder, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    return e;
}

// False when it is no MP3. An error of the decoder goes to `error`.
static bool open_mp3(struct sm_file *f, const wchar_t *path, struct sm_file_info *info, int32_t *error) {
    struct mp3 *m = f->mp3 = calloc(1, sizeof *m);
    if (!m) return false;
    LARGE_INTEGER size;
    m->file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (m->file == INVALID_HANDLE_VALUE) { m->file = NULL; goto no; }
    if (!GetFileSizeEx(m->file, &size) || size.QuadPart < 200) goto no;
    m->size = (uint64_t)size.QuadPart;
    m->map = CreateFileMappingW(m->file, NULL, PAGE_READONLY, 0, 0, NULL);
    m->bytes = m->map ? MapViewOfFile(m->map, FILE_MAP_READ, 0, 0, 0) : NULL;
    if (!m->bytes) goto no;
    const uint8_t *b = m->bytes;
    uint64_t at = 0, end = m->size;
    while (at + 10 < end && !memcmp(b + at, "ID3", 3)) at += 10 + ((uint64_t)(b[at + 6] & 127) << 21 | (uint64_t)(b[at + 7] & 127) << 14 | (uint64_t)(b[at + 8] & 127) << 7 | (b[at + 9] & 127)) + (b[at + 5] & 16 ? 10 : 0);
    uint32_t rate = 0, each = 0, channels = 0, speed = 0, r, h, c, k;
    // Three frames in a row, soon.
    uint64_t begin = at;
    for (; at + 4 < end && at < begin + 65536; at++) {
        uint32_t n = frame_of(b + at, &rate, &each, &channels, &speed);
        if (!n || at + n + 4 > end) continue;
        uint32_t n2 = frame_of(b + at + n, &r, &h, &c, &k);
        if (!n2 || r != rate || h != each) continue;
        if (at + n + n2 + 4 <= end) { if (!frame_of(b + at + n + n2, &r, &h, &c, &k) || r != rate) continue; }
        break;
    }
    if (at + 4 >= end || at >= begin + 65536) goto no;
    f->rate = rate;
    f->channels = channels;
    m->each = each;
    uint64_t sum = 0, room = 0;
    int64_t pad = -1;
    bool first = true;
    while (at + 4 <= end) {
        uint32_t n = frame_of(b + at, &r, &h, &c, &k);
        if (!n || r != rate || h != each) { at++; continue; }
        if (at + n > end) break;
        if (first) {
            // The first may hold no sound, but what the encoder says of the file.
            first = false;
            uint64_t t = at + 4 + (each == 1152 ? (c == 1 ? 17 : 32) : (c == 1 ? 9 : 17));
            bool says = t + 8 <= at + n && (!memcmp(b + t, "Xing", 4) || !memcmp(b + t, "Info", 4));
            if (says) {
                uint32_t flags = be32(b + t + 4);
                uint64_t l = t + 8 + (flags & 1 ? 4 : 0) + (flags & 2 ? 4 : 0) + (flags & 4 ? 100 : 0) + (flags & 8 ? 4 : 0);
                if (l + 24 <= at + n && b[l]) {
                    m->skip = ((int64_t)b[l + 21] << 4 | b[l + 22] >> 4) + 1;
                    pad = (int64_t)(b[l + 22] & 15) << 8 | b[l + 23];
                }
            }
            if (says || (at + 40 <= end && !memcmp(b + at + 36, "VBRI", 4))) { at += n; continue; }
        }
        if ((uint64_t)m->count == room) {
            room = room ? room * 2 : 8192;
            uint64_t *more = realloc(m->at, room * sizeof *more);
            if (!more) goto no;
            m->at = more;
        }
        m->at[m->count++] = at;
        sum += n;
        at += n;
    }
    if (!m->count) goto no;
    int64_t all = m->count * each - LEFT_OUT;
    f->native_frames = all - m->skip;
    // What the encoder filled the last frame with; it counts from before what the decoder leaves out.
    if (pad >= 0 && m->count * each - (m->skip - 1) - pad < f->native_frames) f->native_frames = m->count * each - (m->skip - 1) - pad;
    if (f->native_frames < 0) f->native_frames = 0;
    info->format = '.mp3';
    info->bit_rate = (uint32_t)((double)sum * 8 * rate / ((double)m->count * each));
    m->place = -m->skip;
    plan_mix(f, 0);
    HRESULT e = mp3_decoder(f, speed);
    *error = FAILED(e) ? e : 0;
    return true;
no:
    close_mp3(m);
    f->mp3 = NULL;
    return false;
}

static int32_t more_mp3(struct sm_file *f) {
    struct mp3 *m = f->mp3;
    if (m->next >= m->count || m->place >= f->native_frames) { f->ended = true; return 0; }
    uint64_t at = m->at[m->next];
    uint32_t a, b, c, d, n = frame_of(m->bytes + at, &a, &b, &c, &d);
    IMFSample *in = NULL, *out = NULL;
    IMFMediaBuffer *ib = NULL, *ob = NULL;
    BYTE *p;
    HRESULT e = MFCreateSample(&in);
    if (SUCCEEDED(e)) e = MFCreateMemoryBuffer(n, &ib);
    if (SUCCEEDED(e)) e = IMFMediaBuffer_Lock(ib, &p, NULL, NULL);
    if (SUCCEEDED(e)) { memcpy(p, m->bytes + at, n); IMFMediaBuffer_Unlock(ib); IMFMediaBuffer_SetCurrentLength(ib, n); e = IMFSample_AddBuffer(in, ib); }
    if (SUCCEEDED(e)) e = MFCreateSample(&out);
    if (SUCCEEDED(e)) e = MFCreateMemoryBuffer(1152 * 8 * 4, &ob);
    if (SUCCEEDED(e)) e = IMFSample_AddBuffer(out, ob);
    if (SUCCEEDED(e)) e = IMFTransform_ProcessInput(m->decoder, 0, in, 0);
    m->next++;
    while (SUCCEEDED(e)) {
        MFT_OUTPUT_DATA_BUFFER o = { .pSample = out };
        DWORD state = 0, bytes = 0;
        IMFMediaBuffer_SetCurrentLength(ob, 0);
        e = IMFTransform_ProcessOutput(m->decoder, 0, 1, &o, &state);
        if (o.pEvents) IMFCollection_Release(o.pEvents);
        if (e == MF_E_TRANSFORM_NEED_MORE_INPUT) { e = 0; break; }
        if (FAILED(e) || FAILED(e = IMFMediaBuffer_Lock(ob, &p, NULL, &bytes))) break;
        int64_t got = bytes / 4 / f->channels, from = m->place, keep = got;
        if (from + keep > f->native_frames) keep = f->native_frames - from;
        m->place += got;
        // Before the music, and before where a seek goes.
        int64_t cut = f->have ? 0 : f->from - from;
        if (cut < 0) cut = 0;
        if (keep > cut) e = take(f, (const float *)p + cut * f->channels, (size_t)(keep - cut), from + cut);
        IMFMediaBuffer_Unlock(ob);
        if (!got) break;
    }
    if (ib) IMFMediaBuffer_Release(ib);
    if (ob) IMFMediaBuffer_Release(ob);
    if (in) IMFSample_Release(in);
    if (out) IMFSample_Release(out);
    return FAILED(e) ? e : 0;
}

static int32_t go_mp3(struct sm_file *f, int64_t to) {
    struct mp3 *m = f->mp3;
    HRESULT e = IMFTransform_ProcessMessage(m->decoder, MFT_MESSAGE_COMMAND_FLUSH, 0);
    // A frame may borrow bits from up to nine frames before it, and blends into the next.
    int64_t k = (to + m->skip) / m->each - 12;
    m->next = k > 0 ? k : 0;
    m->place = m->next * m->each - m->skip;
    return FAILED(e) ? e : 0;
}

// ---- both

static int32_t more(struct sm_file *f) { return f->mp3 ? more_mp3(f) : f->aiff ? more_aiff(f) : more_read(f); }

// Makes frame `at` of the file the first that is there or will be read.
static int32_t go_to(struct sm_file *f, int64_t at) {
    if (at < 0) at = 0;
    f->have = 0;
    f->first = f->from = at;
    f->ended = false;
    if (f->aiff) return 0;
    if (f->mp3) return go_mp3(f, at);
    PROPVARIANT v;
    PropVariantInit(&v);
    v.vt = VT_I8;
    int64_t from = at > RUN_UP ? at - RUN_UP : 0;
    v.hVal.QuadPart = from * 10000000 / f->rate;
    HRESULT e = IMFSourceReader_SetCurrentPosition(f->reader, &GUID_NULL, &v);
    return FAILED(e) ? e : 0;
}

// Lets go of what lies before frame `at`.
static void forget(struct sm_file *f, int64_t at) {
    int64_t n = at - f->first;
    if (n <= 0) return;
    if (n > (int64_t)f->have) n = (int64_t)f->have;
    // Moving is work: only when much can go.
    if (n < 16384 && n < (int64_t)f->have) return;
    memmove(f->buf, f->buf + 2 * n, (f->have - (size_t)n) * 8);
    f->have -= (size_t)n;
    f->first += n;
}

// Reads on until frame `to` is there, or the end came.
static int32_t reach(struct sm_file *f, int64_t to) {
    while (!f->ended && f->first + (int64_t)f->have <= to) {
        int32_t e = more(f);
        if (e) return e;
    }
    return 0;
}

static double bessel(double x) {
    double sum = 1, t = 1;
    for (int k = 1; k < 60; k++) { t *= x / 2 / k * (x / 2 / k); sum += t; }
    return sum;
}

static void weigh(const struct sm_file *f, double part, float *out) {
    const double pi = 3.14159265358979323846, beta = 10;
    double cut = f->up < f->down ? (double)f->up / (double)f->down : 1;
    cut *= 0.97;
    double sum = 0, w[4096];
    int64_t n = 2 * f->reach;
    for (int64_t i = 0; i < n; i++) {
        double x = (double)(i - f->reach + 1) - part, u = x / (double)f->reach;
        double s = fabs(x) < 1e-9 ? cut : sin(pi * x * cut) / (pi * x);
        w[i] = fabs(u) < 1 ? s * bessel(beta * sqrt(1 - u * u)) : 0;
        sum += w[i];
    }
    for (int64_t i = 0; i < n; i++) out[i] = (float)(w[i] / sum);
}

static int32_t plan_resampler(struct sm_file *f) {
    int64_t d = gcd(RATE, f->rate);
    f->up = RATE / d;
    f->down = f->rate / d;
    double wide = f->up < f->down ? (double)f->down / (double)f->up : 1;
    f->reach = (int64_t)(HALF * wide) + 1;
    if (f->reach > 2048) f->reach = 2048;
    // For an odd rate the phases are rounded.
    int64_t phases = f->up < MOST_PHASES ? f->up : MOST_PHASES;
    f->weights = malloc((size_t)(phases * 2 * f->reach) * sizeof(float));
    if (!f->weights) return E_OUTOFMEMORY;
    for (int64_t p = 0; p < phases; p++) weigh(f, (double)p / (double)phases, f->weights + p * 2 * f->reach);
    return 0;
}

int32_t sm_file_open(const uint8_t *path, size_t len, struct sm_file_info *info, struct sm_file **out) {
    *out = NULL;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    wchar_t name[4096];
    int n = len ? MultiByteToWideChar(CP_UTF8, 0, (const char *)path, (int)len, name, 4095) : 0;
    if (!n) return SM_NO_ENTRY;
    name[n] = 0;
    for (wchar_t *c = name; *c; c++) if (*c == L'/') *c = L'\\';
    HANDLE h = CreateFileW(name, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return SM_NO_ENTRY;
    struct sm_file *f = calloc(1, sizeof *f);
    if (!f) { CloseHandle(h); return E_OUTOFMEMORY; }
    memset(info, 0, sizeof *info);
    f->aiff = h;
    int32_t e = 0;
    if (open_aiff(f, info)) {
        if (f->channels <= MOST_CHANNELS) plan_mix(f, 0);
    } else {
        CloseHandle(h);
        f->aiff = NULL;
        static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
        BOOL first;
        if (InitOnceBeginInitialize(&once, 0, &first, NULL) && first) { MFStartup(MF_VERSION, MFSTARTUP_LITE); InitOnceComplete(&once, 0, NULL); }
        if (!open_mp3(f, name, info, &e)) e = open_reader(f, name, info);
    }
    if (!e && (!f->channels || f->channels > MOST_CHANNELS || f->rate < 1000 || f->rate > 1000000)) e = NOT_SOUND;
    if (!e && f->rate != RATE) e = plan_resampler(f);
    if (e) { sm_file_close(f); return e; }
    f->length = (f->native_frames * RATE + f->rate - 1) / f->rate;
    info->frames = (uint64_t)f->length;
    info->rate = f->rate;
    info->channels = f->channels;
    *out = f;
    return 0;
}

void sm_file_close(struct sm_file *f) {
    if (!f) return;
    if (f->reader) IMFSourceReader_Release(f->reader);
    close_mp3(f->mp3);
    if (f->aiff) CloseHandle(f->aiff);
    free(f->buf);
    free(f->weights);
    free(f);
}

int64_t sm_file_read(struct sm_file *f, float *out, size_t samples) {
    int64_t want = (int64_t)(samples / 2), done = 0;
    while (done < want) {
        int64_t n = want - done < 4096 ? want - done : 4096, got = 0;
        if (f->rate == RATE) {
            int32_t e = reach(f, f->at + n - 1);
            if (e) return done ? done : -(int64_t)(e < 0 ? -(int64_t)e : e);
            int64_t there = f->first + (int64_t)f->have - f->at;
            got = there < n ? (there > 0 ? there : 0) : n;
            if (got) memcpy(out + 2 * done, f->buf + 2 * (f->at - f->first), (size_t)got * 8);
            f->at += got;
            forget(f, f->at);
        } else {
            int64_t last = (f->at + n - 1) * f->down / f->up + f->reach;
            int32_t e = reach(f, last);
            if (e) return done ? done : -(int64_t)(e < 0 ? -(int64_t)e : e);
            int64_t end = f->first + (int64_t)f->have, phases = f->up < MOST_PHASES ? f->up : MOST_PHASES;
            for (; got < n; got++) {
                int64_t t = (f->at + got) * f->down, at = t / f->up;
                if (at >= end) break;
                const float *w = f->weights + t % f->up * phases / f->up * 2 * f->reach;
                float l = 0, r = 0;
                int64_t from = at - f->reach + 1;
                for (int64_t i = 0; i < 2 * f->reach; i++) {
                    int64_t k = from + i - f->first;
                    if (k < 0 || from + i >= end) continue;
                    l += w[i] * f->buf[2 * k];
                    r += w[i] * f->buf[2 * k + 1];
                }
                out[2 * (done + got)] = l;
                out[2 * (done + got) + 1] = r;
            }
            f->at += got;
            forget(f, f->at * f->down / f->up - f->reach);
        }
        done += got;
        if (got < n) break;
    }
    return done;
}

int32_t sm_file_seek(struct sm_file *f, uint64_t to) {
    int64_t frame = to > (uint64_t)f->length ? f->length : (int64_t)to;
    int64_t need = f->rate == RATE ? frame : frame * f->down / f->up - f->reach;
    if (need < 0) need = 0;
    f->at = frame;
    // Near enough: it is there, or comes soon.
    if (need >= f->first && need <= f->first + (int64_t)f->have) return 0;
    return go_to(f, need);
}
