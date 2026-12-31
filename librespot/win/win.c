// What librespot asks of Windows: HTTPS and WebSockets through WinHTTP, one secret kept with DPAPI, files that may go at any
// time. The same calls as mac/mac.m. A request is a handle that its owner must drop; each runs on a thread of its own.
#include <windows.h>
#include <winhttp.h>
#include <dpapi.h>
#include <shlobj.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define NOT_FOUND (-25300) // KEY_NOT_FOUND in mac.blood

static wchar_t *wide(const uint8_t *p, size_t n) {
    int k = n ? MultiByteToWideChar(CP_UTF8, 0, (const char *)p, (int)n, NULL, 0) : 0;
    wchar_t *w = calloc((size_t)k + 1, sizeof *w);
    if (w && k) MultiByteToWideChar(CP_UTF8, 0, (const char *)p, (int)n, w, k);
    return w;
}

static size_t give(const wchar_t *w, uint8_t *out, size_t cap) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL) - 1;
    if (n <= 0 || (size_t)n >= cap) return 0;
    char *s = malloc((size_t)n + 1);
    if (!s) return 0;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n + 1, NULL, NULL);
    memcpy(out, s, (size_t)n);
    free(s);
    return (size_t)n;
}

// ---- HTTPS

static _Atomic int64_t under_way;

static INIT_ONCE session_once = INIT_ONCE_STATIC_INIT;
static HINTERNET session;
static BOOL CALLBACK open_session(PINIT_ONCE o, void *p, void **c) {
    (void)o; (void)p; (void)c;
    session = WinHttpOpen(NULL, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, NULL, NULL, 0);
    if (!session) return TRUE;
    DWORD h2 = WINHTTP_PROTOCOL_FLAG_HTTP2;
    WinHttpSetOption(session, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &h2, sizeof h2);
    return TRUE;
}
static HINTERNET shared(void) { InitOnceExecuteOnce(&session_once, open_session, NULL, NULL); return session; }

typedef struct {
    wchar_t *host, *path;
    INTERNET_PORT port;
    bool secure;
} Address;

// http, https, ws and wss.
static bool read_address(const uint8_t *url, size_t n, Address *a) {
    memset(a, 0, sizeof *a);
    bool ws = n > 3 && !memcmp(url, "ws:", 3), wss = n > 4 && !memcmp(url, "wss:", 4);
    size_t skip = wss ? 3 : ws ? 2 : 0;
    char *plain = malloc(n + 8);
    if (!plain) return false;
    int len = snprintf(plain, n + 8, "%s%.*s", wss ? "https" : ws ? "http" : "", (int)(n - skip), (const char *)url + skip);
    wchar_t *w = wide((const uint8_t *)plain, (size_t)len);
    free(plain);
    if (!w) return false;
    URL_COMPONENTS c = { .dwStructSize = sizeof c, .dwSchemeLength = (DWORD)-1, .dwHostNameLength = (DWORD)-1, .dwUrlPathLength = (DWORD)-1, .dwExtraInfoLength = (DWORD)-1 };
    bool ok = WinHttpCrackUrl(w, 0, 0, &c) && c.dwHostNameLength;
    if (ok) {
        a->host = calloc(c.dwHostNameLength + 1, sizeof(wchar_t));
        // The path and what follows it lie side by side.
        size_t k = (size_t)c.dwUrlPathLength + c.dwExtraInfoLength;
        a->path = calloc(k + 2, sizeof(wchar_t));
        ok = a->host && a->path;
        if (ok) {
            wmemcpy(a->host, c.lpszHostName, c.dwHostNameLength);
            if (k) wmemcpy(a->path, c.dwUrlPathLength ? c.lpszUrlPath : c.lpszExtraInfo, k);
            else a->path[0] = L'/';
            a->port = c.nPort;
            a->secure = c.nScheme == INTERNET_SCHEME_HTTPS;
        }
    }
    free(w);
    if (!ok) { free(a->host); free(a->path); }
    return ok;
}

typedef struct {
    _Atomic int refs;
    CRITICAL_SECTION lock;
    CONDITION_VARIABLE news;
    Address to;
    wchar_t *method, *headers;
    uint8_t *body;
    size_t body_n;
    uint32_t timeout;
    HINTERNET connection, request; // under `lock`; whoever takes them out closes them
    bool dropped, done;
    int32_t status;
    wchar_t *answer; // the headers
    uint8_t *data;   // what came and was not taken yet, from `taken` on
    size_t have, taken, room;
    DWORD error;
} Request;

static void release(Request *q) {
    if (atomic_fetch_sub(&q->refs, 1) != 1) return;
    DeleteCriticalSection(&q->lock);
    free(q->to.host); free(q->to.path); free(q->method); free(q->headers); free(q->body); free(q->answer); free(q->data);
    free(q);
}

// Closing the handles is what ends a call that waits in another thread.
static void hang_up(CRITICAL_SECTION *lock, HINTERNET *request, HINTERNET *connection) {
    EnterCriticalSection(lock);
    HINTERNET r = *request, c = *connection;
    *request = *connection = NULL;
    LeaveCriticalSection(lock);
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
}

// Puts a new handle where `hang_up` finds it; false when it was dropped meanwhile.
static bool keep(CRITICAL_SECTION *lock, const bool *dropped, HINTERNET *where, HINTERNET h) {
    EnterCriticalSection(lock);
    bool ok = h && !*dropped;
    if (ok) *where = h;
    LeaveCriticalSection(lock);
    if (h && !ok) WinHttpCloseHandle(h);
    return ok;
}

static DWORD talk(Request *q) {
    if (!shared()) return ERROR_WINHTTP_CANNOT_CONNECT;
    HINTERNET c = WinHttpConnect(session, q->to.host, q->to.port, 0);
    if (!keep(&q->lock, &q->dropped, &q->connection, c)) return GetLastError() | (c ? ERROR_CANCELLED : 0);
    HINTERNET r = WinHttpOpenRequest(c, q->method, q->to.path, NULL, NULL, NULL, WINHTTP_FLAG_ESCAPE_DISABLE | (q->to.secure ? WINHTTP_FLAG_SECURE : 0));
    DWORD made = GetLastError();
    if (!r) return made;
    // A redirect is an answer like any other: the sign-in in the headers must not travel to another host.
    DWORD off = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    WinHttpSetOption(r, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off);
    // One who asks for the bytes as they are gets them so.
    if (!wcsstr(q->headers, L"Accept-Encoding: identity")) {
        DWORD all = WINHTTP_DECOMPRESSION_FLAG_ALL;
        WinHttpSetOption(r, WINHTTP_OPTION_DECOMPRESSION, &all, sizeof all);
    }
    int t = (int)q->timeout;
    WinHttpSetTimeouts(r, t, t, t, t);
    if (q->headers[0]) WinHttpAddRequestHeaders(r, q->headers, (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    if (!keep(&q->lock, &q->dropped, &q->request, r)) return ERROR_CANCELLED;
    if (!WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, q->body_n ? q->body : WINHTTP_NO_REQUEST_DATA, (DWORD)q->body_n, (DWORD)q->body_n, 0)) return GetLastError();
    if (!WinHttpReceiveResponse(r, NULL)) return GetLastError();
    DWORD status = 0, size = sizeof status;
    WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &size, NULL);
    size = 0;
    WinHttpQueryHeaders(r, WINHTTP_QUERY_RAW_HEADERS_CRLF, NULL, NULL, &size, NULL);
    wchar_t *answer = calloc(size + 2, 1);
    if (answer) WinHttpQueryHeaders(r, WINHTTP_QUERY_RAW_HEADERS_CRLF, NULL, answer, &size, NULL);
    EnterCriticalSection(&q->lock);
    q->status = (int32_t)status;
    q->answer = answer;
    WakeAllConditionVariable(&q->news);
    LeaveCriticalSection(&q->lock);
    // WinHTTP takes a line that broke halfway for the end. What was announced tells the difference; of an answer that came
    // packed, WinHTTP hands on no length.
    ULONGLONG announced = 0, came = 0;
    size = sizeof announced;
    bool sized = wcscmp(q->method, L"HEAD") && status != 204 && status != 304
        && WinHttpQueryHeaders(r, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER64, NULL, &announced, &size, NULL);
    uint8_t *piece = malloc(65536);
    if (!piece) return ERROR_OUTOFMEMORY;
    DWORD e = 0;
    for (;;) {
        // `QueryDataAvailable` first: a read would wait until the whole piece is full.
        DWORD n = 0;
        if (!WinHttpQueryDataAvailable(r, &n)) { e = GetLastError(); break; }
        if (!n) break;
        if (!WinHttpReadData(r, piece, n < 65536 ? n : 65536, &n)) { e = GetLastError(); break; }
        if (!n) break;
        came += n;
        EnterCriticalSection(&q->lock);
        if (q->have + n > q->room) {
            size_t room = (q->have + n) * 2;
            uint8_t *more = realloc(q->data, room);
            if (!more) { LeaveCriticalSection(&q->lock); e = ERROR_OUTOFMEMORY; break; }
            q->data = more;
            q->room = room;
        }
        memcpy(q->data + q->have, piece, n);
        q->have += n;
        WakeAllConditionVariable(&q->news);
        LeaveCriticalSection(&q->lock);
    }
    free(piece);
    return !e && sized && came < announced ? ERROR_WINHTTP_CONNECTION_ERROR : e;
}

static DWORD WINAPI run_request(void *p) {
    Request *q = p;
    DWORD e = talk(q);
    hang_up(&q->lock, &q->request, &q->connection);
    EnterCriticalSection(&q->lock);
    q->error = e;
    q->done = true;
    atomic_fetch_sub(&under_way, 1);
    WakeAllConditionVariable(&q->news);
    LeaveCriticalSection(&q->lock);
    release(q);
    return 0;
}

static bool begin(LPTHREAD_START_ROUTINE f, void *p, int priority) {
    HANDLE t = CreateThread(NULL, 256 << 10, f, p, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!t) return false;
    if (priority) SetThreadPriority(t, priority);
    CloseHandle(t);
    return true;
}

// Headers are lines of "Name: value". 0 when the address can not be read.
uint64_t bm_http_start(const uint8_t *method, size_t mn, const uint8_t *url, size_t un, const uint8_t *headers, size_t hn,
                       const uint8_t *body, size_t bn, uint32_t timeout_ms, int32_t gentle) {
    Address a;
    if (!read_address(url, un, &a)) return 0;
    Request *q = calloc(1, sizeof *q);
    if (!q) { free(a.host); free(a.path); return 0; }
    InitializeCriticalSection(&q->lock);
    InitializeConditionVariable(&q->news);
    q->to = a;
    q->refs = 2;
    q->timeout = timeout_ms;
    q->method = wide(method, mn);
    // WinHTTP wants the lines to end in CR LF.
    char *lines = malloc(hn * 2 + 1);
    size_t k = 0;
    if (lines) for (size_t i = 0; i < hn; i++) {
        if (headers[i] == '\n') lines[k++] = '\r';
        lines[k++] = (char)headers[i];
    }
    q->headers = lines ? wide((const uint8_t *)lines, k) : NULL;
    free(lines);
    if (bn && (q->body = malloc(bn))) memcpy(q->body, body, bn);
    q->body_n = bn;
    if (!q->method || !q->headers || (bn && !q->body)) { q->refs = 1; release(q); return 0; }
    atomic_fetch_add(&under_way, 1);
    if (!begin(run_request, q, gentle ? THREAD_PRIORITY_BELOW_NORMAL : 0)) {
        atomic_fetch_sub(&under_way, 1);
        q->refs = 1;
        release(q);
        return 0;
    }
    return (uint64_t)(uintptr_t)q;
}

int64_t bm_http_under_way(void) { return atomic_load(&under_way); }

static Request *of(uint64_t h) { return (Request *)(uintptr_t)h; }

// 0 running, 1 done, 2 failed. Bytes may still wait to be taken after the end.
int32_t bm_http_state(uint64_t h) {
    Request *q = of(h);
    EnterCriticalSection(&q->lock);
    int32_t s = !q->done ? 0 : q->error ? 2 : 1;
    LeaveCriticalSection(&q->lock);
    return s;
}

// The status, 0 before the answer began.
int32_t bm_http_status(uint64_t h) {
    Request *q = of(h);
    EnterCriticalSection(&q->lock);
    int32_t s = q->status;
    LeaveCriticalSection(&q->lock);
    return s;
}

size_t bm_http_header(uint64_t h, const uint8_t *name, size_t nn, uint8_t *out, size_t cap) {
    Request *q = of(h);
    wchar_t *want = wide(name, nn);
    size_t n = 0, k = want ? wcslen(want) : 0;
    EnterCriticalSection(&q->lock);
    for (const wchar_t *l = k ? q->answer : NULL; l; l = wcsstr(l, L"\r\n"), l = l ? l + 2 : NULL) {
        if (_wcsnicmp(l, want, k) || l[k] != L':') continue;
        const wchar_t *v = l + k + 1, *end = wcsstr(v, L"\r\n");
        while (*v == L' ') v++;
        size_t len = end ? (size_t)(end - v) : wcslen(v);
        wchar_t *one = calloc(len + 1, sizeof *one);
        if (one) { wmemcpy(one, v, len); n = give(one, out, cap); free(one); }
        break;
    }
    LeaveCriticalSection(&q->lock);
    free(want);
    return n;
}

// The code and what Windows says to it; never the address, which may hold a pass.
size_t bm_http_why(uint64_t h, uint8_t *out, size_t cap) {
    Request *q = of(h);
    EnterCriticalSection(&q->lock);
    DWORD e = q->error;
    LeaveCriticalSection(&q->lock);
    if (!e) return 0;
    wchar_t text[300] = L"", all[340];
    FormatMessageW(FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, GetModuleHandleW(L"winhttp.dll"), e, 0, text, 300, NULL);
    for (size_t n = wcslen(text); n && (text[n - 1] == L'\n' || text[n - 1] == L'\r' || text[n - 1] == L' '); ) text[--n] = 0;
    swprintf(all, 340, L"%ls (WinHTTP %lu)", text[0] ? text : L"no connection", e);
    return give(all, out, cap);
}

// Hands over what has come, at most `cap` bytes.
size_t bm_http_take(uint64_t h, uint8_t *out, size_t cap) {
    Request *q = of(h);
    EnterCriticalSection(&q->lock);
    size_t n = q->have - q->taken;
    if (n > cap) n = cap;
    if (n) memcpy(out, q->data + q->taken, n);
    q->taken += n;
    if (q->taken == q->have) q->taken = q->have = 0;
    LeaveCriticalSection(&q->lock);
    return n;
}

// Waits until there is something to take or the end came, at most `ms`.
void bm_http_wait(uint64_t h, uint32_t ms) {
    Request *q = of(h);
    ULONGLONG until = GetTickCount64() + ms;
    EnterCriticalSection(&q->lock);
    while (!q->done && q->have == q->taken) {
        ULONGLONG now = GetTickCount64();
        if (now >= until || !SleepConditionVariableCS(&q->news, &q->lock, (DWORD)(until - now))) break;
    }
    LeaveCriticalSection(&q->lock);
}

void bm_http_drop(uint64_t h) {
    Request *q = of(h);
    EnterCriticalSection(&q->lock);
    q->dropped = true;
    LeaveCriticalSection(&q->lock);
    hang_up(&q->lock, &q->request, &q->connection);
    release(q);
}

// ---- a WebSocket: whole text messages in, whole text messages out

typedef struct Message { struct Message *next; size_t n; uint8_t bytes[]; } Message;
typedef struct {
    _Atomic int refs;
    CRITICAL_SECTION lock, sending;
    Address to;
    HINTERNET connection, request, socket; // `request` holds the socket once it is one
    bool dropped, done, open;
    Message *in, **in_end, *out, **out_end; // `out` waits until the line is open
    ULONGLONG heard; // the last sign of life
} Line;

#define MOST_MESSAGE (16u << 20)

static void push(Message ***end, const uint8_t *p, size_t n) {
    Message *m = malloc(sizeof *m + n);
    if (!m) return;
    m->next = NULL;
    m->n = n;
    memcpy(m->bytes, p, n);
    **end = m;
    *end = &m->next;
}
static void forget(Message *m) { while (m) { Message *next = m->next; free(m); m = next; } }

static void release_line(Line *q) {
    if (atomic_fetch_sub(&q->refs, 1) != 1) return;
    DeleteCriticalSection(&q->lock);
    DeleteCriticalSection(&q->sending);
    free(q->to.host); free(q->to.path);
    forget(q->in); forget(q->out);
    free(q);
}

// Sends what waits, in order. One at a time: WinHTTP takes no second message while one is on its way.
static void send_all(Line *q) {
    EnterCriticalSection(&q->sending);
    for (;;) {
        EnterCriticalSection(&q->lock);
        Message *m = q->open && !q->done ? q->out : NULL;
        HINTERNET s = q->request;
        if (m) { q->out = m->next; if (!q->out) q->out_end = &q->out; }
        LeaveCriticalSection(&q->lock);
        if (!m) break;
        DWORD e = s ? WinHttpWebSocketSend(s, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, m->bytes, (DWORD)m->n) : ERROR_CANCELLED;
        free(m);
        if (e) { EnterCriticalSection(&q->lock); q->done = true; LeaveCriticalSection(&q->lock); break; }
    }
    LeaveCriticalSection(&q->sending);
}

static bool open_line(Line *q) {
    if (!shared()) return false;
    HINTERNET c = WinHttpConnect(session, q->to.host, q->to.port, 0);
    if (!keep(&q->lock, &q->dropped, &q->connection, c)) return false;
    HINTERNET r = WinHttpOpenRequest(c, L"GET", q->to.path, NULL, NULL, NULL, WINHTTP_FLAG_ESCAPE_DISABLE | (q->to.secure ? WINHTTP_FLAG_SECURE : 0));
    if (!r) return false;
    DWORD off = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    WinHttpSetOption(r, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off);
    if (!keep(&q->lock, &q->dropped, &q->request, r)) return false;
    if (!WinHttpSetOption(r, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, NULL, 0)) return false;
    if (!WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, NULL, 0, 0, 0) || !WinHttpReceiveResponse(r, NULL)) return false;
    WinHttpSetTimeouts(r, 0, 0, 0, 0);
    HINTERNET s = WinHttpWebSocketCompleteUpgrade(r, 0);
    if (!s) return false;
    // It waits for as long as it takes; `bm_ws_ping` tells when the other side is gone.
    DWORD ever = INFINITE;
    WinHttpSetOption(s, WINHTTP_OPTION_RECEIVE_TIMEOUT, &ever, sizeof ever);
    EnterCriticalSection(&q->lock);
    HINTERNET old = q->request;
    q->request = q->dropped ? NULL : s;
    bool ok = !q->dropped;
    q->open = ok;
    q->heard = GetTickCount64();
    LeaveCriticalSection(&q->lock);
    if (old) WinHttpCloseHandle(old);
    if (!ok) WinHttpCloseHandle(s);
    return ok;
}

static DWORD WINAPI run_line(void *p) {
    Line *q = p;
    if (open_line(q)) {
        send_all(q);
        size_t have = 0, room = 65536;
        uint8_t *buffer = malloc(room);
        while (buffer) {
            if (have + 32768 > room) {
                uint8_t *more = room < MOST_MESSAGE ? realloc(buffer, room * 2) : NULL;
                if (!more) break;
                buffer = more;
                room *= 2;
            }
            EnterCriticalSection(&q->lock);
            HINTERNET s = q->request;
            LeaveCriticalSection(&q->lock);
            DWORD n = 0;
            WINHTTP_WEB_SOCKET_BUFFER_TYPE kind;
            if (!s || WinHttpWebSocketReceive(s, buffer + have, (DWORD)(room - have), &n, &kind) || kind == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) break;
            have += n;
            if (kind == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE || kind == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE) continue;
            // The answer to our own question for a sign of life is for nobody else.
            bool pong = have < 64 && have > 6 && memchr(buffer, 'p', have) && strstr((buffer[have] = 0, (char *)buffer), "\"pong\"");
            EnterCriticalSection(&q->lock);
            q->heard = GetTickCount64();
            if (!pong) push(&q->in_end, buffer, have);
            LeaveCriticalSection(&q->lock);
            have = 0;
        }
        free(buffer);
    }
    EnterCriticalSection(&q->lock);
    q->done = true;
    LeaveCriticalSection(&q->lock);
    hang_up(&q->lock, &q->request, &q->connection);
    release_line(q);
    return 0;
}

static Line *line_of(uint64_t h) { return (Line *)(uintptr_t)h; }

uint64_t bm_ws_start(const uint8_t *url, size_t un) {
    Address a;
    if (!read_address(url, un, &a)) return 0;
    Line *q = calloc(1, sizeof *q);
    if (!q) { free(a.host); free(a.path); return 0; }
    InitializeCriticalSection(&q->lock);
    InitializeCriticalSection(&q->sending);
    q->to = a;
    q->refs = 2;
    q->in_end = &q->in;
    q->out_end = &q->out;
    q->heard = GetTickCount64();
    if (!begin(run_line, q, 0)) { q->refs = 1; release_line(q); return 0; }
    return (uint64_t)(uintptr_t)q;
}

// The size of the next message, -1 when none waits, -2 when none can come any more.
int64_t bm_ws_size(uint64_t h) {
    Line *q = line_of(h);
    EnterCriticalSection(&q->lock);
    int64_t n = q->in ? (int64_t)q->in->n : q->done ? -2 : -1;
    LeaveCriticalSection(&q->lock);
    return n;
}

size_t bm_ws_take(uint64_t h, uint8_t *out, size_t cap) {
    Line *q = line_of(h);
    EnterCriticalSection(&q->lock);
    Message *m = q->in;
    if (m) { q->in = m->next; if (!q->in) q->in_end = &q->in; }
    LeaveCriticalSection(&q->lock);
    if (!m) return 0;
    size_t n = m->n < cap ? m->n : cap;
    memcpy(out, m->bytes, n);
    free(m);
    return n;
}

void bm_ws_send(uint64_t h, const uint8_t *p, size_t n) {
    Line *q = line_of(h);
    EnterCriticalSection(&q->lock);
    push(&q->out_end, p, n);
    LeaveCriticalSection(&q->lock);
    send_all(q);
}

// Asks for a sign of life, and tells how many milliseconds ago the last one was. WinHTTP has no call for the protocol's own
// ping, so it is the one of Spotify's dealer, which answers a message like this with a pong.
int64_t bm_ws_ping(uint64_t h, int32_t send) {
    static const char ask[] = "{\"type\":\"ping\"}";
    if (send) bm_ws_send(h, (const uint8_t *)ask, sizeof ask - 1);
    Line *q = line_of(h);
    EnterCriticalSection(&q->lock);
    int64_t ms = (int64_t)(GetTickCount64() - q->heard);
    LeaveCriticalSection(&q->lock);
    return ms;
}

void bm_ws_drop(uint64_t h) {
    Line *q = line_of(h);
    EnterCriticalSection(&q->lock);
    q->dropped = true;
    LeaveCriticalSection(&q->lock);
    hang_up(&q->lock, &q->request, &q->connection);
    release_line(q);
}

// ---- one secret, in a file that only this person's account on this PC can open (DPAPI)

static bool make_folder(const wchar_t *folder) {
    int e = SHCreateDirectoryExW(NULL, folder, NULL);
    return e == ERROR_SUCCESS || e == ERROR_ALREADY_EXISTS || e == ERROR_FILE_EXISTS;
}

// %LOCALAPPDATA%\MusiQ\keys\SERVICE.ACCOUNT, with nothing but letters, digits, '-' and '_' in it.
static wchar_t *key_path(const uint8_t *s, size_t sn, const uint8_t *a, size_t an, bool make) {
    PWSTR base = NULL;
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0, NULL, &base))) return NULL;
    size_t room = wcslen(base) + sn + an + 40;
    wchar_t *out = calloc(room, sizeof *out);
    if (out) {
        swprintf(out, room, L"%ls\\MusiQ\\keys", base);
        if (make && !make_folder(out)) { free(out); out = NULL; }
    }
    CoTaskMemFree(base);
    if (!out) return NULL;
    size_t n = wcslen(out);
    out[n++] = L'\\';
    for (size_t i = 0; i < sn + an + 1; i++) {
        uint8_t c = i < sn ? s[i] : i == sn ? '.' : a[i - sn - 1];
        out[n++] = i == sn || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' ? (wchar_t)c : L'_';
    }
    return out;
}

static bool write_whole(const wchar_t *path, const void *p, size_t n) {
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD k = 0;
    bool ok = WriteFile(f, p, (DWORD)n, &k, NULL) && k == n && FlushFileBuffers(f);
    CloseHandle(f);
    return ok;
}

int32_t bm_key_set(const uint8_t *s, size_t sn, const uint8_t *a, size_t an, const uint8_t *d, size_t dn, int32_t quiet) {
    (void)quiet;
    wchar_t *path = key_path(s, sn, a, an, true);
    if (!path) return ERROR_PATH_NOT_FOUND;
    DATA_BLOB in = { (DWORD)dn, (BYTE *)(uintptr_t)d }, out = { 0 };
    int32_t e = 0;
    if (!CryptProtectData(&in, L"MusiQ", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) e = (int32_t)GetLastError();
    if (!e) {
        size_t room = wcslen(path) + 8;
        wchar_t *half = calloc(room, sizeof *half);
        // The old one stays until the new one is whole.
        if (half) swprintf(half, room, L"%ls.new", path);
        if (!half || !write_whole(half, out.pbData, out.cbData) || !MoveFileExW(half, path, MOVEFILE_REPLACE_EXISTING)) e = GetLastError() ? (int32_t)GetLastError() : ERROR_WRITE_FAULT;
        free(half);
        LocalFree(out.pbData);
    }
    free(path);
    return e;
}

int32_t bm_key_get(const uint8_t *s, size_t sn, const uint8_t *a, size_t an, uint8_t *out, size_t cap, uint64_t *n, int32_t quiet) {
    (void)quiet;
    wchar_t *path = key_path(s, sn, a, an, false);
    if (!path) return NOT_FOUND;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    DWORD e = f == INVALID_HANDLE_VALUE ? GetLastError() : 0;
    free(path);
    if (e) return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? NOT_FOUND : (int32_t)e;
    BYTE sealed[65536];
    DWORD k = 0;
    BOOL ok = ReadFile(f, sealed, sizeof sealed, &k, NULL);
    e = ok ? 0 : GetLastError();
    CloseHandle(f);
    if (e) return (int32_t)e;
    DATA_BLOB in = { k, sealed }, open = { 0 };
    // Sealed for another account or PC: it is of no use here, and the person signs in again.
    if (!CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &open)) return NOT_FOUND;
    if (open.cbData > cap) e = ERROR_INSUFFICIENT_BUFFER;
    else { memcpy(out, open.pbData, open.cbData); *n = open.cbData; }
    SecureZeroMemory(open.pbData, open.cbData);
    LocalFree(open.pbData);
    return (int32_t)e;
}

int32_t bm_key_delete(const uint8_t *s, size_t sn, const uint8_t *a, size_t an, int32_t quiet) {
    (void)quiet;
    wchar_t *path = key_path(s, sn, a, an, false);
    if (!path) return NOT_FOUND;
    DWORD e = DeleteFileW(path) ? 0 : GetLastError();
    free(path);
    return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? NOT_FOUND : (int32_t)e;
}

// Spotify is told the system that this client's id belongs to, as librespot does everywhere.
size_t bm_os_version(uint8_t *out, size_t cap) {
    static const char v[] = "15.5";
    if (cap < sizeof v - 1) return 0;
    memcpy(out, v, sizeof v - 1);
    return sizeof v - 1;
}

// ---- files that may go at any time

typedef struct {
    _Atomic int refs;
    HANDLE f;
    wchar_t *folder, *name;
    uint64_t most;
    uint64_t own;            // what it takes up itself
    _Atomic int64_t waiting; // bytes on their way to the disk
    _Atomic bool refused;    // full, or not to be written
} File;

static void release_file(File *f) {
    if (atomic_fetch_sub(&f->refs, 1) != 1) return;
    if (f->f != INVALID_HANDLE_VALUE) CloseHandle(f->f);
    free(f->folder); free(f->name);
    free(f);
}

// One quiet thread does all writing, making room and removing, in the order it was asked for.
typedef struct Job {
    struct Job *next;
    void (*run)(struct Job *);
    File *file;
    wchar_t *folder, *name;
    uint64_t at, mark_at;
    HANDLE done;
    size_t n, mn;
    uint8_t bytes[]; // the data, then the mark
} Job;
static SRWLOCK jobs_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE jobs_news = CONDITION_VARIABLE_INIT;
static Job *jobs, **jobs_end = &jobs;
static bool jobs_run;

static DWORD WINAPI work(void *p) {
    (void)p;
    for (;;) {
        AcquireSRWLockExclusive(&jobs_lock);
        while (!jobs) SleepConditionVariableSRW(&jobs_news, &jobs_lock, INFINITE, 0);
        Job *j = jobs;
        jobs = j->next;
        if (!jobs) jobs_end = &jobs;
        ReleaseSRWLockExclusive(&jobs_lock);
        j->run(j);
        if (j->file) release_file(j->file);
        free(j->folder); free(j->name);
        if (j->done) SetEvent(j->done);
        free(j);
    }
}
static void later(Job *j) {
    AcquireSRWLockExclusive(&jobs_lock);
    if (!jobs_run) jobs_run = begin(work, NULL, THREAD_PRIORITY_BELOW_NORMAL);
    *jobs_end = j;
    jobs_end = &j->next;
    ReleaseSRWLockExclusive(&jobs_lock);
    WakeConditionVariable(&jobs_news);
}
static Job *new_job(void (*run)(Job *), size_t bytes) {
    Job *j = calloc(1, sizeof *j + bytes);
    if (j) j->run = run;
    return j;
}

// Only these are ours: 40 digits and an ending.
static bool is_ours(const wchar_t *n) {
    return n && wcslen(n) == 45 && wcsspn(n, L"0123456789abcdef") == 40 && (!wcscmp(n + 40, L".song") || !wcscmp(n + 40, L".fact") || !wcscmp(n + 40, L".temp"));
}

static wchar_t *joined(const wchar_t *folder, const wchar_t *name) {
    size_t n = wcslen(folder) + wcslen(name) + 2;
    wchar_t *p = calloc(n, sizeof *p);
    if (p) swprintf(p, n, L"%ls\\%ls", folder, name);
    return p;
}

typedef struct { wchar_t name[46]; uint64_t size, used; } Kept;
static int older(const void *a, const void *b) {
    const Kept *x = a, *y = b;
    return x->used < y->used ? -1 : x->used > y->used;
}

// What the folder takes up. With `most`, the files used longest ago are removed until it is below that, but not `spare`,
// which will take up `own` bytes.
static uint64_t look(const wchar_t *folder, uint64_t most, const wchar_t *spare, uint64_t own) {
    wchar_t *all_of = joined(folder, L"*");
    if (!all_of) return 0;
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileExW(all_of, FindExInfoBasic, &d, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(all_of);
    if (h == INVALID_HANDLE_VALUE) return 0;
    Kept *all = NULL;
    size_t n = 0, room = 0;
    uint64_t sum = 0;
    do {
        if (d.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT) || !is_ours(d.cFileName)) continue;
        if (n == room) {
            Kept *more = realloc(all, (room = room * 2 + 64) * sizeof *all);
            if (!more) break;
            all = more;
        }
        wcscpy_s(all[n].name, 46, d.cFileName);
        all[n].size = spare && !wcscmp(spare, d.cFileName) ? own : (uint64_t)d.nFileSizeHigh << 32 | d.nFileSizeLow;
        all[n].used = (uint64_t)d.ftLastWriteTime.dwHighDateTime << 32 | d.ftLastWriteTime.dwLowDateTime;
        sum += all[n++].size;
    } while (FindNextFileW(h, &d));
    FindClose(h);
    if (sum > most) {
        qsort(all, n, sizeof *all, older);
        for (size_t i = 0; i < n && sum > most; i++) {
            if (spare && !wcscmp(spare, all[i].name)) continue;
            wchar_t *p = joined(folder, all[i].name);
            if (p && DeleteFileW(p)) sum -= all[i].size;
            free(p);
        }
    }
    free(all);
    return sum;
}

static void used_now(HANDLE f) {
    FILETIME t;
    GetSystemTimeAsFileTime(&t);
    SetFileTime(f, NULL, NULL, &t);
}
static uint64_t size_of(HANDLE f) {
    LARGE_INTEGER n;
    return GetFileSizeEx(f, &n) ? (uint64_t)n.QuadPart : 0;
}

#define SHARE_ALL (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE)

// Opens or makes a file; 0 when that can not be. `afresh` puts a new one in its place.
uint64_t bm_disk_open(const uint8_t *folder, size_t fn, const uint8_t *name, size_t nn, uint64_t most, int32_t afresh) {
    File *f = calloc(1, sizeof *f);
    if (!f) return 0;
    f->refs = 1;
    f->f = INVALID_HANDLE_VALUE;
    f->folder = wide(folder, fn);
    f->name = wide(name, nn);
    f->most = most;
    if (f->folder) for (wchar_t *c = f->folder; *c; c++) if (*c == L'/') *c = L'\\';
    if (f->folder && f->folder[0] && is_ours(f->name) && make_folder(f->folder)) {
        wchar_t *path = joined(f->folder, f->name);
        if (path && afresh) DeleteFileW(path);
        if (path) f->f = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, SHARE_ALL, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        free(path);
    }
    if (f->f == INVALID_HANDLE_VALUE) { release_file(f); return 0; }
    used_now(f->f);
    f->own = size_of(f->f);
    return (uint64_t)(uintptr_t)f;
}

static File *file_of(uint64_t h) { return (File *)(uintptr_t)h; }

uint64_t bm_disk_length(uint64_t h) { return size_of(file_of(h)->f); }

// 1 when all of `out` was filled.
int32_t bm_disk_get(uint64_t h, uint64_t at, uint8_t *out, size_t n) {
    size_t got = 0;
    while (got < n) {
        OVERLAPPED o = { .Offset = (DWORD)(at + got), .OffsetHigh = (DWORD)((at + got) >> 32) };
        DWORD k = 0;
        if (!ReadFile(file_of(h)->f, out + got, (DWORD)(n - got), &k, &o) || !k) return 0;
        got += k;
    }
    return 1;
}

static bool put_all(HANDLE f, const uint8_t *p, size_t n, uint64_t at) {
    size_t done = 0;
    while (done < n) {
        OVERLAPPED o = { .Offset = (DWORD)(at + done), .OffsetHigh = (DWORD)((at + done) >> 32) };
        DWORD k = 0;
        if (!WriteFile(f, p + done, (DWORD)(n - done), &k, &o) || !k) return false;
        done += k;
    }
    return true;
}

static void put_job(Job *j) {
    // Another program may fill the folder too, so it is counted anew every four megabytes.
    static uint64_t used, since;
    static wchar_t *where;
    File *f = j->file;
    uint64_t margin = min(f->most / 8, 8u << 20);
    // It ends after this piece at the least.
    uint64_t own = max(f->own, (j->at + j->n + 16383) / 16384 * 16384), more = own - f->own;
    if (!f->refused && (!where || wcscmp(where, f->folder) || since >= (4 << 20) || used + more > f->most - margin)) {
        uint64_t all = look(f->folder, f->most - margin, f->name, own);
        used = all > more ? all - more : 0;
        since = 0;
        free(where);
        where = _wcsdup(f->folder);
        ULARGE_INTEGER room;
        FILE_STANDARD_INFO here;
        bool low = !GetFileInformationByHandleEx(f->f, FileStandardInfo, &here, sizeof here) || here.DeletePending || !here.NumberOfLinks || // removed meanwhile
                   !GetDiskFreeSpaceExW(f->folder, &room, NULL, NULL) || room.QuadPart < 500000000;
        if (low || used + more > f->most - margin) f->refused = true;
    }
    if (!f->refused) {
        if (put_all(f->f, j->bytes, j->n, j->at) && put_all(f->f, j->bytes + j->n, j->mn, j->mark_at)) {
            used += more;
            f->own = own;
            since += j->n;
        } else f->refused = true;
    }
    f->waiting -= (int64_t)j->n;
}

// Writes `data`, and after it `mark`, which says that the data is there. 0 when it takes no more just now.
int32_t bm_disk_put(uint64_t h, uint64_t at, const uint8_t *data, size_t n, uint64_t mark_at, const uint8_t *mark, size_t mn) {
    File *f = file_of(h);
    if (f->refused || f->waiting > (1 << 20)) return 0;
    Job *j = new_job(put_job, n + mn);
    if (!j) return 0;
    if (n) memcpy(j->bytes, data, n);
    if (mn) memcpy(j->bytes + n, mark, mn);
    j->n = n; j->mn = mn; j->at = at; j->mark_at = mark_at;
    j->file = f;
    atomic_fetch_add(&f->refs, 1);
    f->waiting += (int64_t)n;
    later(j);
    return 1;
}

// 0 nothing is on its way, 1 something is, 2 it takes no more.
int32_t bm_disk_state(uint64_t h) { return file_of(h)->waiting ? 1 : file_of(h)->refused ? 2 : 0; }

// What is on its way still gets there.
void bm_disk_close(uint64_t h) { release_file(file_of(h)); }

static wchar_t *folder_of(const uint8_t *p, size_t n) {
    wchar_t *w = wide(p, n);
    if (w) for (wchar_t *c = w; *c; c++) if (*c == L'/') *c = L'\\';
    return w;
}

// A small file as a whole: 0 bytes when it is not there or larger than `cap`.
size_t bm_disk_note(const uint8_t *folder, size_t fn, const uint8_t *name, size_t nn, uint8_t *out, size_t cap) {
    wchar_t *d = folder_of(folder, fn), *n = wide(name, nn);
    wchar_t *path = d && d[0] && is_ours(n) ? joined(d, n) : NULL;
    free(d); free(n);
    if (!path) return 0;
    HANDLE f = CreateFileW(path, GENERIC_READ | FILE_WRITE_ATTRIBUTES, SHARE_ALL, NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    free(path);
    if (f == INVALID_HANDLE_VALUE) return 0;
    uint64_t size = size_of(f);
    DWORD k = 0;
    if (size > cap || !ReadFile(f, out, (DWORD)size, &k, NULL) || k != size) k = 0;
    used_now(f);
    CloseHandle(f);
    return k;
}

static void note_job(Job *j) {
    if (!make_folder(j->folder)) return;
    wchar_t half_name[48];
    swprintf(half_name, 48, L"%040lx.temp", GetCurrentProcessId());
    wchar_t *half = joined(j->folder, half_name), *to = joined(j->folder, j->name);
    if (half && to && (!write_whole(half, j->bytes, j->n) || !MoveFileExW(half, to, MOVEFILE_REPLACE_EXISTING))) DeleteFileW(half);
    free(half); free(to);
}

// Writes it later, and puts it in the old one's place only when it is whole.
void bm_disk_note_put(const uint8_t *folder, size_t fn, const uint8_t *name, size_t nn, const uint8_t *data, size_t n) {
    Job *j = new_job(note_job, n);
    if (!j) return;
    j->folder = folder_of(folder, fn);
    j->name = wide(name, nn);
    if (!j->folder || !j->folder[0] || !is_ours(j->name)) { free(j->folder); free(j->name); free(j); return; }
    if (n) memcpy(j->bytes, data, n);
    j->n = n;
    later(j);
}

uint64_t bm_disk_size(const uint8_t *folder, size_t fn) {
    wchar_t *d = folder_of(folder, fn);
    uint64_t n = d && d[0] ? look(d, UINT64_MAX, NULL, 0) : 0;
    free(d);
    return n;
}

static void clear_job(Job *j) { look(j->folder, 0, NULL, 0); }

// Removes every song; open files stay readable until they are closed.
void bm_disk_clear(const uint8_t *folder, size_t fn) {
    Job *j = new_job(clear_job, 0);
    if (!j) return;
    j->folder = folder_of(folder, fn);
    HANDLE done = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!j->folder || !j->folder[0] || !done) { free(j->folder); free(j); if (done) CloseHandle(done); return; }
    j->done = done;
    later(j);
    WaitForSingleObject(done, INFINITE);
    CloseHandle(done);
}
