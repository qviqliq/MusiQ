// What the pretended Soloist takes from a Mac, on Windows. Sockets are all it reads and writes by number.
#define _CRT_SECURE_NO_WARNINGS
#define _CRT_NONSTDC_NO_WARNINGS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef long long ssize_t;
#define F_OK 0
#define SIGPIPE SIGTERM
#define SIGHUP SIGTERM
#define SIGKILL 9
#define LOCK_EX 0
#define LOCK_NB 0
#define flock(f, how) 0
#define mkdir(p, mode) _mkdir(p)
#define write(s, p, n) send(s, (const char *)(p), (int)(n), 0)
#define read(s, p, n) recv(s, (char *)(p), (int)(n), 0)
#define close(s) closesocket(s)
#define raise(n) TerminateProcess(GetCurrentProcess(), 256 + (n))
#define strcasestr find_word
#define gettimeofday(t, z) clock_of(t)
#define CC_SHA1(p, n, out) BCryptHash(BCRYPT_SHA1_ALG_HANDLE, NULL, 0, (PUCHAR)(p), (ULONG)(n), out, 20)

static char *find_word(char *in, const char *word) {
    for (; *in; in++) if (!_strnicmp(in, word, strlen(word))) return in;
    return NULL;
}
static void clock_of(struct timeval *t) {
    struct timespec s;
    timespec_get(&s, TIME_UTC);
    t->tv_sec = (long)s.tv_sec;
    t->tv_usec = s.tv_nsec / 1000;
}
