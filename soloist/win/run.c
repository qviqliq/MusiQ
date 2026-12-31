// Runs a program without a window, with its words and lines through pipes. It lies in a job of its own that ends with us,
// however we end. And it tells whether a program bears Spotify's signature.
#include <windows.h>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

// `fd` is a place in here, and one more than it. All of it belongs to one thread, as `Soloist` does.
typedef struct { bool used; DWORD pid; HANDLE process, job, in, out; } Child;
#define MOST 16
static Child children[MOST];

static Child *at(int32_t fd) { return fd > 0 && fd <= MOST && children[fd - 1].used ? &children[fd - 1] : NULL; }

static wchar_t *wide(const char *s, size_t n) {
    int k = MultiByteToWideChar(CP_UTF8, 0, s, (int)n, NULL, 0);
    wchar_t *out = calloc((size_t)k + 1, sizeof *out);
    if (out && k) MultiByteToWideChar(CP_UTF8, 0, s, (int)n, out, k);
    return out;
}
static wchar_t *path_of(const char *s, size_t n) {
    wchar_t *p = wide(s, n);
    for (wchar_t *c = p; c && *c; c++) if (*c == L'/') *c = L'\\';
    return p;
}

// One argument, quoted as the C runtime of the other side reads it. Answers the end.
static wchar_t *quoted(wchar_t *to, const wchar_t *from) {
    *to++ = L'"';
    for (;;) {
        size_t back = 0;
        while (*from == L'\\') { back++; from++; }
        if (!*from || *from == L'"') for (size_t i = 0; i < back; i++) *to++ = L'\\';
        for (size_t i = 0; i < back; i++) *to++ = L'\\';
        if (!*from) break;
        if (*from == L'"') *to++ = L'\\';
        *to++ = *from++;
    }
    *to++ = L'"';
    return to;
}

static void shut(HANDLE *h) { if (*h) CloseHandle(*h); *h = NULL; }

// `words`: the program and its arguments, each ended by a 0. Answers the process, and its pipes in `fd`; -1 on failure.
int32_t so_start(const uint8_t *words, size_t n, int32_t *fd) {
    if (!n || words[n - 1]) return -1;
    int slot = 0;
    while (slot < MOST && children[slot].used) slot++;
    if (slot == MOST) return -1;
    const char *w = (const char *)words;
    wchar_t *program = path_of(w, strlen(w)), *line = calloc(2 * n + 4 * n + 8, sizeof *line), *end = line;
    bool ok = program && line;
    for (size_t i = 0; ok && i < n; i += strlen(w + i) + 1) {
        wchar_t *one = i ? wide(w + i, strlen(w + i)) : _wcsdup(program);
        if (!one) { ok = false; break; }
        if (i) *end++ = L' ';
        end = quoted(end, one);
        free(one);
    }
    Child c = { .used = true };
    HANDLE theirs[2] = { NULL, NULL }; // their end of the words and of the lines
    SECURITY_ATTRIBUTES pass = { sizeof pass, NULL, TRUE };
    ok = ok && CreatePipe(&theirs[0], &c.in, &pass, 0) && CreatePipe(&c.out, &theirs[1], &pass, 1 << 18)
        && SetHandleInformation(c.in, HANDLE_FLAG_INHERIT, 0) && SetHandleInformation(c.out, HANDLE_FLAG_INHERIT, 0);
    // A program that reads no more must not hold us up.
    DWORD nowait = PIPE_NOWAIT;
    if (ok) SetNamedPipeHandleState(c.in, &nowait, NULL, NULL);
    c.job = ok ? CreateJobObjectW(NULL, NULL) : NULL;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit = { .BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE };
    ok = ok && c.job && SetInformationJobObject(c.job, JobObjectExtendedLimitInformation, &limit, sizeof limit);
    // It inherits these two handles and no other of ours, and is in the job from its first moment.
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(NULL, 2, 0, &size);
    LPPROC_THREAD_ATTRIBUTE_LIST list = malloc(size);
    bool listed = list && InitializeProcThreadAttributeList(list, 2, 0, &size);
    ok = ok && listed && UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, theirs, sizeof theirs, NULL, NULL)
        && UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &c.job, sizeof c.job, NULL, NULL);
    STARTUPINFOEXW start = { .StartupInfo = { .cb = sizeof start, .dwFlags = STARTF_USESTDHANDLES, .hStdInput = theirs[0], .hStdOutput = theirs[1], .hStdError = theirs[1] }, .lpAttributeList = list };
    PROCESS_INFORMATION got = { 0 };
    // Not even if we were told to pass Ctrl+C by.
    SetConsoleCtrlHandler(NULL, FALSE);
    ok = ok && CreateProcessW(program, line, NULL, NULL, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, NULL, NULL, &start.StartupInfo, &got);
    if (listed) DeleteProcThreadAttributeList(list);
    free(list);
    free(program);
    free(line);
    shut(&theirs[0]);
    shut(&theirs[1]);
    if (!ok) { shut(&c.in); shut(&c.out); shut(&c.job); return -1; }
    CloseHandle(got.hThread);
    c.process = got.hProcess;
    c.pid = got.dwProcessId;
    children[slot] = c;
    *fd = slot + 1;
    return (int32_t)c.pid;
}

// How many bytes came: 0 for none now.
size_t so_read(int32_t fd, uint8_t *out, size_t cap) {
    Child *c = at(fd);
    DWORD there = 0, n = 0;
    if (!c || !PeekNamedPipe(c->out, NULL, 0, NULL, &there, NULL) || !there) return 0;
    if (there > cap) there = (DWORD)cap;
    return ReadFile(c->out, out, there, &n, NULL) ? n : 0;
}
int32_t so_write(int32_t fd, const uint8_t *p, size_t n) {
    Child *c = at(fd);
    DWORD k = 0;
    return c && WriteFile(c->in, p, (DWORD)n, &k, NULL) && k == n;
}
// Whatever still runs of it ends here.
void so_close(int32_t fd) {
    Child *c = at(fd);
    if (!c) return;
    shut(&c->in); shut(&c->out); shut(&c->job); shut(&c->process);
    *c = (Child){ 0 };
}

// -1 while it runs, else its exit code, or 256 and more for one that Windows ended.
int32_t so_ended(int32_t pid) {
    for (int i = 0; i < MOST; i++) if (children[i].used && children[i].pid == (DWORD)pid) {
        DWORD code = 0;
        if (WaitForSingleObject(children[i].process, 0) == WAIT_TIMEOUT) return -1;
        if (!GetExitCodeProcess(children[i].process, &code)) return 255;
        return code < 256 ? (int32_t)code : 256 + (int32_t)(code & 0xffff);
    }
    return 255;
}

static BOOL WINAPI not_us(DWORD what) { return what == CTRL_C_EVENT; }

// 15 asks it to end, as Ctrl+C does; that goes through its console, which we can only borrow when we have none ourselves.
// Everything else, and a 15 that could not be said, ends it.
void so_kill(int32_t pid, int32_t sig) {
    if (pid <= 1) return;
    if (sig == 15 && AttachConsole((DWORD)pid)) {
        // Everybody on that console hears it, so for this moment we too.
        SetConsoleCtrlHandler(not_us, TRUE);
        BOOL said = GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0);
        Sleep(20);
        FreeConsole();
        SetConsoleCtrlHandler(not_us, FALSE);
        if (said) return;
    }
    HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, (DWORD)pid);
    if (p) { TerminateProcess(p, 256 + 9); CloseHandle(p); }
}

static bool same_file(const wchar_t *a, const wchar_t *b) {
    BY_HANDLE_FILE_INFORMATION i[2];
    const wchar_t *p[2] = { a, b };
    for (int k = 0; k < 2; k++) {
        HANDLE f = CreateFileW(p[k], 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
        if (f == INVALID_HANDLE_VALUE) return false;
        BOOL ok = GetFileInformationByHandle(f, &i[k]);
        CloseHandle(f);
        if (!ok) return false;
    }
    return i[0].dwVolumeSerialNumber == i[1].dwVolumeSerialNumber && i[0].nFileIndexHigh == i[1].nFileIndexHigh && i[0].nFileIndexLow == i[1].nFileIndexLow;
}

// Whether that process runs the program at `path`.
int32_t so_runs(int32_t pid, const uint8_t *path, size_t n) {
    HANDLE p = pid > 1 ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, (DWORD)pid) : NULL;
    if (!p) return 0;
    wchar_t its[2048];
    DWORD k = 2048;
    bool yes = WaitForSingleObject(p, 0) == WAIT_TIMEOUT && QueryFullProcessImageNameW(p, 0, its, &k);
    CloseHandle(p);
    wchar_t *ours = path_of((const char *)path, n);
    yes = yes && ours && same_file(its, ours);
    free(ours);
    return yes;
}

static bool named(PCCERT_CONTEXT c, const char *what, const wchar_t *want) {
    wchar_t is[200];
    DWORD n = CertGetNameStringW(c, CERT_NAME_ATTR_TYPE, 0, (void *)(uintptr_t)what, is, 200);
    return n > 1 && !wcscmp(is, want);
}

// Whether Windows trusts the signature of the program, and it is that of Spotify AB in Sweden.
int32_t so_signed(const uint8_t *path, size_t n) {
    wchar_t *p = path_of((const char *)path, n);
    if (!p) return 0;
    WINTRUST_FILE_INFO file = { .cbStruct = sizeof file, .pcwszFilePath = p };
    WINTRUST_DATA d = { .cbStruct = sizeof d, .dwUIChoice = WTD_UI_NONE, .fdwRevocationChecks = WTD_REVOKE_NONE, .dwUnionChoice = WTD_CHOICE_FILE, .pFile = &file, .dwStateAction = WTD_STATEACTION_VERIFY };
    GUID how = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    bool yes = WinVerifyTrust(INVALID_HANDLE_VALUE, &how, &d) == ERROR_SUCCESS;
    if (yes) {
        CRYPT_PROVIDER_DATA *data = WTHelperProvDataFromStateData(d.hWVTStateData);
        CRYPT_PROVIDER_SGNR *who = data ? WTHelperGetProvSignerFromChain(data, 0, FALSE, 0) : NULL;
        CRYPT_PROVIDER_CERT *cert = who ? WTHelperGetProvCertFromChain(who, 0) : NULL;
        yes = cert && cert->pCert && named(cert->pCert, szOID_ORGANIZATION_NAME, L"Spotify AB") && named(cert->pCert, szOID_COMMON_NAME, L"Spotify AB") && named(cert->pCert, szOID_COUNTRY_NAME, L"SE");
    }
    d.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(INVALID_HANDLE_VALUE, &how, &d);
    free(p);
    return yes;
}
