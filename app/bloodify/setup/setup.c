// MusiQ's installer, and with -DREMOVER its uninstaller. For the person who runs it only: no administrator is asked.
// The installer carries a cabinet with everything in out\MusiQ (build.ps1 packs it) and writes down in files.txt what it put
// where; the uninstaller takes away what stands there, and nothing else.
//
//   MusiQ-Setup.exe [/S [/NOSTART] [/NODESKTOP]] [/D=folder]     /S asks nothing; /D is last, or in quotes: "/D=folder"
//   MusiQ-Setup.exe /UPDATE [/D=folder]   MusiQ itself runs this: as /S, but the shortcuts stay as they are and MusiQ opens again
//   uninstall.exe [/S]
#define COBJMACROS
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <knownfolders.h>
#include <setupapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define ROOM 1024
#define KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\MusiQ"
#define WIDE2(x) L##x
#define WIDE(x) WIDE2(x)

static bool g_ru, g_quiet;
static wchar_t g_dir[ROOM];
#ifdef REMOVER
static bool g_data; // settings, sign-in and cache go too
#else
static bool g_start = true, g_desktop = true; // the shortcuts
static bool g_update;
#endif
static wchar_t g_why[600];

static const wchar_t *say(const wchar_t *en, const wchar_t *ru) { return g_ru ? ru : en; }
static bool fail(const wchar_t *what, DWORD error) {
    wchar_t text[300] = L"";
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, error, 0, text, 300, NULL);
    swprintf(g_why, 600, L"%ls\n%ls", what, text);
    return false;
}
static bool known(const KNOWNFOLDERID *id, wchar_t *out) {
    PWSTR p = NULL;
    bool ok = SUCCEEDED(SHGetKnownFolderPath(id, 0, NULL, &p)) && wcslen(p) < ROOM - 100;
    if (ok) wcscpy(out, p);
    CoTaskMemFree(p);
    return ok;
}
static bool join(wchar_t *out, const wchar_t *dir, const wchar_t *name) { return swprintf(out, ROOM, L"%ls\\%ls", dir, name) > 0; }

// ---- MusiQ itself, if it runs

static bool runs(void) {
    HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\MusiQ.Runs");
    if (m) CloseHandle(m);
    return m != NULL;
}
static BOOL CALLBACK end_it(HWND w, LPARAM pid) {
    DWORD p;
    GetWindowThreadProcessId(w, &p);
    // As its own menu does it: TRAY_QUIT in win/tray.h. The plain message might only hide the window.
    if (p == (DWORD)pid && !GetWindow(w, GW_OWNER)) PostMessageW(w, WM_CLOSE, 0x4d51, 0);
    return TRUE;
}
static bool close_musiq(void) {
    HWND tray = FindWindowW(L"MusiQ.Tray", NULL);
    DWORD pid = 0;
    if (tray) GetWindowThreadProcessId(tray, &pid);
    if (pid) EnumWindows(end_it, (LPARAM)pid);
    for (int i = 0; i < 60 && runs(); i++) Sleep(100);
    return !runs();
}

// ---- shortcuts

static bool link_path(const KNOWNFOLDERID *id, wchar_t *out) {
    wchar_t dir[ROOM];
    return known(id, dir) && join(out, dir, L"MusiQ.lnk");
}
#ifndef REMOVER
static bool make_link(const KNOWNFOLDERID *id, const wchar_t *exe) {
    wchar_t at[ROOM];
    IShellLinkW *l = NULL;
    IPersistFile *f = NULL;
    if (!link_path(id, at)) return false;
    HRESULT h = CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&l);
    if (SUCCEEDED(h)) {
        IShellLinkW_SetPath(l, exe);
        IShellLinkW_SetWorkingDirectory(l, g_dir);
        IShellLinkW_SetDescription(l, say(L"Spotify player and visualizer", L"Плеер Spotify с визуализатором"));
        h = IShellLinkW_QueryInterface(l, &IID_IPersistFile, (void **)&f);
    }
    if (SUCCEEDED(h)) h = IPersistFile_Save(f, at, TRUE);
    if (f) IPersistFile_Release(f);
    if (l) IShellLinkW_Release(l);
    if (SUCCEEDED(h)) SHChangeNotify(SHCNE_CREATE, SHCNF_PATHW, at, NULL);
    return SUCCEEDED(h);
}
#endif
#ifndef REMOVER
static bool has_link(const KNOWNFOLDERID *id) {
    wchar_t at[ROOM];
    return link_path(id, at) && PathFileExistsW(at);
}
#endif
// Only one that leads to this MusiQ: another of that name is somebody else's.
static void drop_link(const KNOWNFOLDERID *id, const wchar_t *exe) {
    wchar_t at[ROOM], to[MAX_PATH] = L"";
    IShellLinkW *l = NULL;
    IPersistFile *f = NULL;
    if (!link_path(id, at) || !PathFileExistsW(at)) return;
    if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&l))) return;
    if (SUCCEEDED(IShellLinkW_QueryInterface(l, &IID_IPersistFile, (void **)&f)) && SUCCEEDED(IPersistFile_Load(f, at, STGM_READ)))
        IShellLinkW_GetPath(l, to, MAX_PATH, NULL, SLGP_RAWPATH);
    if (f) IPersistFile_Release(f);
    IShellLinkW_Release(l);
    if (_wcsicmp(to, exe) == 0 && DeleteFileW(at)) SHChangeNotify(SHCNE_DELETE, SHCNF_PATHW, at, NULL);
}

// ---- the list of what was put there

typedef struct { wchar_t **name; int n, room; } Names;
// A name out of a file or a cabinet never leads out of the folder.
static bool inside(const wchar_t *n) { return *n && *n != L'\\' && *n != L'/' && !wcschr(n, L':') && !wcsstr(n, L".."); }
static void put(Names *l, const wchar_t *n) {
    if (l->n == l->room) {
        wchar_t **more = realloc(l->name, sizeof *more * (size_t)(l->room = l->room * 2 + 32));
        if (!more) exit(3);
        l->name = more;
    }
    if ((l->name[l->n] = _wcsdup(n))) l->n++;
}
#ifndef REMOVER
static bool has(const Names *l, const wchar_t *n) {
    for (int i = 0; i < l->n; i++) if (_wcsicmp(l->name[i], n) == 0) return true;
    return false;
}
#endif
static Names read_list(void) {
    Names l = { 0 };
    wchar_t at[ROOM], line[ROOM];
    join(at, g_dir, L"files.txt");
    FILE *f = _wfopen(at, L"r, ccs=UTF-8");
    if (!f) return l;
    while (fgetws(line, ROOM, f)) {
        line[wcscspn(line, L"\r\n")] = 0;
        if (inside(line)) put(&l, line);
    }
    fclose(f);
    return l;
}
static void drop_file(const wchar_t *name) {
    wchar_t at[ROOM];
    if (!join(at, g_dir, name)) return;
    SetFileAttributesW(at, FILE_ATTRIBUTE_NORMAL);
    DeleteFileW(at);
}
// The folders that this left empty.
static void drop_folders(const Names *l) {
    for (int i = 0; i < l->n; i++) {
        wchar_t at[ROOM];
        if (!wcschr(l->name[i], L'\\') || !join(at, g_dir, l->name[i])) continue;
        for (wchar_t *cut; (cut = wcsrchr(at, L'\\')) && (size_t)(cut - at) > wcslen(g_dir);) { *cut = 0; if (!RemoveDirectoryW(at)) break; }
    }
}

#ifndef REMOVER
// ---- putting it there

static void set_text(HKEY k, const wchar_t *name, const wchar_t *text) { RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)text, (DWORD)((wcslen(text) + 1) * 2)); }
static void set_number(HKEY k, const wchar_t *name, DWORD n) { RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&n, 4); }

typedef struct { Names names; uint64_t bytes; DWORD error; } Taken;
static UINT CALLBACK take(PVOID ctx, UINT what, UINT_PTR a, UINT_PTR b) {
    Taken *t = ctx;
    if (what == SPFILENOTIFY_FILEINCABINET) {
        FILE_IN_CABINET_INFO_W *f = (void *)a;
        wchar_t dir[ROOM];
        if (!inside(f->NameInCabinet) || swprintf(f->FullTargetName, MAX_PATH, L"%ls\\%ls", g_dir, f->NameInCabinet) < 0) { t->error = ERROR_FILENAME_EXCED_RANGE; return FILEOP_ABORT; }
        wcscpy(dir, f->FullTargetName);
        *wcsrchr(dir, L'\\') = 0;
        SHCreateDirectoryExW(NULL, dir, NULL);
        SetFileAttributesW(f->FullTargetName, FILE_ATTRIBUTE_NORMAL);
        t->bytes += f->FileSize;
        put(&t->names, f->NameInCabinet);
        return FILEOP_DOIT;
    }
    if (what == SPFILENOTIFY_FILEEXTRACTED) {
        const FILEPATHS_W *p = (const void *)a;
        if (p->Win32Error) t->error = p->Win32Error;
        return p->Win32Error;
    }
    (void)b;
    return NO_ERROR;
}
static bool unpack(Taken *t) {
    wchar_t dir[ROOM], cab[MAX_PATH];
    HRSRC r = FindResourceW(NULL, MAKEINTRESOURCEW(10), RT_RCDATA);
    HGLOBAL g = r ? LoadResource(NULL, r) : NULL;
    if (!g || !GetTempPathW(ROOM, dir) || !GetTempFileNameW(dir, L"msq", 0, cab)) return fail(say(L"The installer can't be read.", L"Не удалось прочитать установщик."), GetLastError());
    HANDLE f = CreateFileW(cab, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, NULL);
    DWORD n = 0, size = SizeofResource(NULL, r);
    bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, LockResource(g), size, &n, NULL) && n == size;
    DWORD e = GetLastError();
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    if (ok && !SetupIterateCabinetW(cab, 0, take, t)) { ok = false; e = t->error ? t->error : GetLastError(); }
    DeleteFileW(cab);
    return ok ? true : fail(say(L"The files could not be written.", L"Не удалось записать файлы."), e);
}
static bool install(void) {
    int e = SHCreateDirectoryExW(NULL, g_dir, NULL);
    if (e != ERROR_SUCCESS && e != ERROR_ALREADY_EXISTS && e != ERROR_FILE_EXISTS) return fail(say(L"The folder can't be made.", L"Не удалось создать папку."), (DWORD)e);
    Names old = read_list();
    Taken t = { 0 };
    bool ok = unpack(&t);
    put(&t.names, L"files.txt");
    // What the version before had and this one has not. After a failure all of it stays written down, to be taken away.
    for (int i = 0; i < old.n; i++) if (!has(&t.names, old.name[i])) { if (ok) drop_file(old.name[i]); else put(&t.names, old.name[i]); }
    if (ok) drop_folders(&old);
    wchar_t at[ROOM], exe[ROOM], text[ROOM + 20];
    join(at, g_dir, L"files.txt");
    FILE *f = _wfopen(at, L"w, ccs=UTF-8");
    if (f) {
        for (int i = 0; i < t.names.n; i++) fwprintf(f, L"%ls\n", t.names.name[i]);
        if (fclose(f)) f = NULL;
    }
    if (!ok) return false;
    if (!f) return fail(say(L"The files could not be written.", L"Не удалось записать файлы."), ERROR_WRITE_FAULT);
    join(exe, g_dir, L"MusiQ.exe");
    HKEY k;
    LSTATUS s = RegCreateKeyExW(HKEY_CURRENT_USER, KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL);
    if (s) return fail(say(L"Windows did not take MusiQ into its list of apps.", L"Windows не добавила MusiQ в список программ."), (DWORD)s);
    set_text(k, L"DisplayName", L"MusiQ");
    set_text(k, L"DisplayVersion", WIDE(VERSION));
    set_text(k, L"DisplayIcon", exe);
    set_text(k, L"Publisher", L"MusiQ");
    set_text(k, L"InstallLocation", g_dir);
    swprintf(text, ROOM + 20, L"\"%ls\\uninstall.exe\"", g_dir);
    set_text(k, L"UninstallString", text);
    wcscat(text, L" /S");
    set_text(k, L"QuietUninstallString", text);
    set_number(k, L"EstimatedSize", (DWORD)(t.bytes / 1024));
    set_number(k, L"NoModify", 1);
    set_number(k, L"NoRepair", 1);
    RegCloseKey(k);
    bool links = true;
    if (g_start) links &= make_link(&FOLDERID_Programs, exe); else drop_link(&FOLDERID_Programs, exe);
    if (g_desktop) links &= make_link(&FOLDERID_Desktop, exe); else drop_link(&FOLDERID_Desktop, exe);
    if (!links) { swprintf(g_why, 600, L"%ls", say(L"MusiQ is installed, but a shortcut could not be made.", L"MusiQ установлен, но ярлык создать не удалось.")); return false; }
    return true;
}
static bool work(void) { return install(); }

// Never loose among somebody's files: a folder that holds other things gets one of ours inside.
static bool settle_dir(void) {
    size_t n = wcslen(g_dir);
    while (n > 3 && (g_dir[n - 1] == L'\\' || g_dir[n - 1] == L' ')) g_dir[--n] = 0;
    wchar_t full[ROOM], at[ROOM];
    if (n < 3 || g_dir[1] != L':' || g_dir[2] != L'\\' || !GetFullPathNameW(g_dir, ROOM, full, NULL) || wcslen(full) > 180) {
        swprintf(g_why, 600, L"%ls", say(L"Choose a folder on one of your drives, with a shorter path if it is very long.", L"Выберите папку на одном из дисков. Слишком длинный путь не подойдёт."));
        return false;
    }
    wcscpy(g_dir, full);
    join(at, g_dir, L"files.txt");
    if (PathIsDirectoryW(g_dir) && !PathIsDirectoryEmptyW(g_dir) && !PathFileExistsW(at)) PathAppendW(g_dir, L"MusiQ");
    return true;
}
static void first_dir(void) {
    DWORD n = sizeof g_dir;
    if (RegGetValueW(HKEY_CURRENT_USER, KEY, L"InstallLocation", RRF_RT_REG_SZ, NULL, g_dir, &n) == ERROR_SUCCESS && g_dir[0]) return;
    wchar_t base[ROOM];
    g_dir[0] = 0;
    if (known(&FOLDERID_LocalAppData, base)) join(g_dir, base, L"Programs\\MusiQ");
}
#else
// ---- taking it away

static void drop_tree(const wchar_t *dir) {
    wchar_t at[ROOM];
    WIN32_FIND_DATAW d;
    if (swprintf(at, ROOM, L"%ls\\*", dir) < 0) return;
    HANDLE h = FindFirstFileW(at, &d);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(d.cFileName, L".") || !wcscmp(d.cFileName, L"..") || !join(at, dir, d.cFileName)) continue;
        if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) { SetFileAttributesW(at, FILE_ATTRIBUTE_NORMAL); DeleteFileW(at); }
        // Where a folder only points elsewhere, what is there stays.
        else if (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) RemoveDirectoryW(at);
        else drop_tree(at);
    } while (FindNextFileW(h, &d));
    FindClose(h);
    RemoveDirectoryW(dir);
}
static bool work(void) {
    wchar_t exe[ROOM], base[ROOM], data[ROOM];
    Names l = read_list();
    if (!l.n) { swprintf(g_why, 600, L"%ls", say(L"The list of MusiQ's files is not there, so nothing was removed.", L"Не найден список файлов MusiQ, поэтому ничего не удалено.")); return false; }
    join(exe, g_dir, L"MusiQ.exe");
    // The program that began this one may still be closing.
    for (int i = 0; i < 30; i++) {
        drop_file(L"uninstall.exe");
        join(data, g_dir, L"uninstall.exe");
        if (!PathFileExistsW(data)) break;
        Sleep(100);
    }
    drop_link(&FOLDERID_Programs, exe);
    drop_link(&FOLDERID_Desktop, exe);
    for (int i = 0; i < l.n; i++) if (_wcsicmp(l.name[i], L"files.txt")) drop_file(l.name[i]);
    if (PathFileExistsW(exe)) return fail(say(L"MusiQ.exe could not be removed.", L"Не удалось удалить MusiQ.exe."), ERROR_ACCESS_DENIED);
    drop_file(L"files.txt");
    drop_folders(&l);
    RemoveDirectoryW(g_dir);
    RegDeleteKeyW(HKEY_CURRENT_USER, KEY);
    // MusiQ writes this itself, when it is to start with Windows.
    RegDeleteKeyValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"MusiQ");
    RegDeleteKeyValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run", L"MusiQ");
    if (g_data && known(&FOLDERID_LocalAppData, base) && join(data, base, L"MusiQ")) drop_tree(data);
    return true;
}
// A program can't remove itself: a copy among the temporary files does it. Answers whether this is not the copy yet.
static bool hand_over(int argc, wchar_t **argv) {
    wchar_t me[ROOM], dir[ROOM], to[ROOM], line[ROOM * 2 + 40];
    for (int i = 1; i < argc; i++) if (!wcsncmp(argv[i], L"/FROM=", 6)) { wcsncpy(g_dir, argv[i] + 6, ROOM - 1); return false; }
    GetModuleFileNameW(NULL, me, ROOM);
    wcscpy(dir, me);
    *wcsrchr(dir, L'\\') = 0;
    if (!GetTempPathW(ROOM, to) || wcslen(to) > ROOM - 60) return true;
    swprintf(to + wcslen(to), 60, L"MusiQ-uninstall-%lu.exe", GetCurrentProcessId());
    if (!CopyFileW(me, to, FALSE)) return true;
    swprintf(line, ROOM * 2 + 40, L"\"%ls\" %ls\"/FROM=%ls\"", to, g_quiet ? L"/S " : L"", dir);
    STARTUPINFOW s = { .cb = sizeof s };
    PROCESS_INFORMATION p;
    if (CreateProcessW(to, line, NULL, NULL, FALSE, 0, NULL, NULL, &s, &p)) { AllowSetForegroundWindow(p.dwProcessId); CloseHandle(p.hThread); CloseHandle(p.hProcess); }
    return true;
}
#endif

// ---- the window

enum { DIR = 100, BROWSE, ONE, TWO, GO, CANCEL, DONE = WM_APP };
enum { ASK, BUSY, GOOD, BAD };
#define INK(rgb) RGB((rgb) >> 16, ((rgb) >> 8) & 255, (rgb) & 255)
#define BACK INK(0x100b0c)
#define FIELD INK(0x1f1819)
#define EDGE INK(0x6e6264)
#define PALE INK(0xf6f1f2)
#define DIM INK(0xb3a8aa)
#define RED INK(0xd3142f)

static HWND g_w, g_dir_box, g_browse, g_one, g_two, g_go, g_cancel;
static HFONT g_title, g_font, g_small, g_signs;
static HBRUSH g_back, g_field;
static HICON g_icon;
static int g_stage, g_dpi = 96;
static int px(int x) { return MulDiv(x, g_dpi, 96); }

// Four times as large and then made small: GDI has no smooth edges of its own.
static void round_rect(HDC to, RECT r, int radius, COLORREF fill, COLORREF edge, int wide, COLORREF behind) {
    int w = r.right - r.left, h = r.bottom - r.top, k = 4;
    HDC d = CreateCompatibleDC(to);
    HBITMAP b = CreateCompatibleBitmap(to, w * k, h * k), was = SelectObject(d, b);
    HBRUSH back = CreateSolidBrush(behind), f = CreateSolidBrush(fill);
    HPEN p = wide ? CreatePen(PS_INSIDEFRAME, wide * k, edge) : CreatePen(PS_SOLID, 1, fill);
    RECT all = { 0, 0, w * k, h * k };
    FillRect(d, &all, back);
    HGDIOBJ fw = SelectObject(d, f), pw = SelectObject(d, p);
    RoundRect(d, 0, 0, w * k, h * k, radius * 2 * k, radius * 2 * k);
    SetStretchBltMode(to, HALFTONE);
    SetBrushOrgEx(to, 0, 0, NULL);
    StretchBlt(to, r.left, r.top, w, h, d, 0, 0, w * k, h * k, SRCCOPY);
    SelectObject(d, fw); SelectObject(d, pw); SelectObject(d, was);
    DeleteObject(b); DeleteObject(back); DeleteObject(f); DeleteObject(p); DeleteDC(d);
}
static void write(HDC d, HFONT f, COLORREF c, RECT r, const wchar_t *t, UINT how) {
    HGDIOBJ was = SelectObject(d, f);
    SetTextColor(d, c);
    SetBkMode(d, TRANSPARENT);
    DrawTextW(d, t, -1, &r, how | DT_NOPREFIX);
    SelectObject(d, was);
}
// The controls are Windows' own, so that the keyboard and a screen reader know them; only their look is ours.
static LRESULT draw_button(const NMCUSTOMDRAW *n) {
    if (n->dwDrawStage != CDDS_PREPAINT) return CDRF_DODEFAULT;
    HWND b = n->hdr.hwndFrom;
    RECT r = n->rc;
    wchar_t t[200];
    GetWindowTextW(b, t, 200);
    bool hot = n->uItemState & CDIS_HOT, down = n->uItemState & CDIS_SELECTED, off = n->uItemState & CDIS_DISABLED;
    bool ring = (n->uItemState & CDIS_FOCUS) && !(SendMessageW(b, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    HBRUSH back = g_back;
    FillRect(n->hdc, &r, back);
    if (b == g_one || b == g_two) {
        bool on = SendMessageW(b, BM_GETCHECK, 0, 0) == BST_CHECKED;
        int s = px(20), y = (r.bottom - s) / 2;
        RECT box = { px(3), y, px(3) + s, y + s };
        round_rect(n->hdc, box, px(5), on ? RED : FIELD, on ? RED : hot ? PALE : EDGE, max(1, px(1)), BACK);
        if (on) write(n->hdc, g_signs, PALE, box, L"\xE73E", DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        RECT words = { px(3) + s + px(11), 0, r.right - px(3), r.bottom };
        write(n->hdc, g_font, PALE, words, t, DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (ring) { HBRUSH w = CreateSolidBrush(PALE); FrameRect(n->hdc, &r, w); DeleteObject(w); }
        return CDRF_SKIPDEFAULT;
    }
    COLORREF fill = b == g_go ? (down ? INK(0xa80f25) : hot ? INK(0xe2203c) : RED) : (down ? INK(0x2a2122) : hot ? INK(0x3b3031) : INK(0x2f2627));
    if (off) fill = FIELD;
    round_rect(n->hdc, r, (r.bottom - r.top) / 2, fill, PALE, ring ? px(2) : 0, BACK);
    write(n->hdc, g_font, off ? DIM : PALE, r, t, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    return CDRF_SKIPDEFAULT;
}
static void paint(HWND w) {
    PAINTSTRUCT p;
    HDC to = BeginPaint(w, &p);
    RECT all;
    GetClientRect(w, &all);
    HDC d = CreateCompatibleDC(to);
    HBITMAP b = CreateCompatibleBitmap(to, all.right, all.bottom), was = SelectObject(d, b);
    FillRect(d, &all, g_back);
    int m = px(32), right = all.right - m;
    DrawIconEx(d, m, px(28), g_icon, px(64), px(64), 0, NULL, DI_NORMAL);
#ifdef REMOVER
    const wchar_t *head[] = { say(L"Remove MusiQ?", L"Удалить MusiQ?"), say(L"Removing…", L"Удаляю…"), say(L"MusiQ is removed", L"MusiQ удалён"), say(L"It didn't work", L"Не получилось") };
    const wchar_t *under[] = { g_dir, L"", L"", L"" };
#else
    const wchar_t *head[] = { say(L"Install MusiQ", L"Установка MusiQ"), say(L"Installing…", L"Устанавливаю…"), say(L"MusiQ is installed", L"MusiQ установлен"), say(L"It didn't work", L"Не получилось") };
    const wchar_t *under[] = { say(L"A Spotify player with visualizers, for Windows", L"Плеер Spotify с визуализатором для Windows"), L"", g_dir, L"" };
#endif
    bool alone = !*under[g_stage];
    RECT r = { m + px(82), px(28), right, px(28) + px(alone ? 64 : 40) };
    write(d, g_title, PALE, r, head[g_stage], DT_SINGLELINE | DT_VCENTER);
    r = (RECT){ m + px(82), px(68), right, px(92) };
    write(d, g_small, DIM, r, under[g_stage], DT_SINGLELINE | DT_VCENTER | DT_PATH_ELLIPSIS);
#ifndef REMOVER
    if (g_stage == ASK) {
        r = (RECT){ m, px(116), right, px(138) };
        write(d, g_small, DIM, r, say(L"Folder", L"Папка"), DT_SINGLELINE | DT_VCENTER);
        r = (RECT){ m, px(142), right - px(122), px(180) };
        round_rect(d, r, px(8), FIELD, GetFocus() == g_dir_box ? PALE : EDGE, max(1, px(1)), BACK);
        r = (RECT){ m, px(284), right, px(306) };
        write(d, g_small, DIM, r, say(L"About 9 MB. No administrator rights are needed.", L"Около 9 МБ. Права администратора не нужны."), DT_SINGLELINE | DT_VCENTER);
    }
#endif
    if (g_stage == BAD) {
        r = (RECT){ m, px(122), right, px(300) };
        write(d, g_font, PALE, r, g_why, DT_WORDBREAK);
    }
    BitBlt(to, 0, 0, all.right, all.bottom, d, 0, 0, SRCCOPY);
    SelectObject(d, was);
    DeleteObject(b);
    DeleteDC(d);
    EndPaint(w, &p);
}

static HFONT font(int size, int weight, const wchar_t *name) { return CreateFontW(-px(size), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, name); }
static void lay_out(void) {
    RECT c;
    GetClientRect(g_w, &c);
    int m = px(32), right = c.right - m, foot = c.bottom - px(28) - px(40);
    HFONT old[] = { g_title, g_font, g_small, g_signs };
    g_title = font(25, 600, L"Segoe UI Semibold");
    g_font = font(15, 400, L"Segoe UI");
    g_small = font(13, 400, L"Segoe UI");
    g_signs = font(13, 400, L"Segoe MDL2 Assets");
    for (int i = 0; i < 4; i++) if (old[i]) DeleteObject(old[i]);
    HWND all[] = { g_dir_box, g_browse, g_one, g_two, g_go, g_cancel };
    for (int i = 0; i < 6; i++) if (all[i]) SendMessageW(all[i], WM_SETFONT, (WPARAM)(i ? g_font : g_small), TRUE);
#ifdef REMOVER
    MoveWindow(g_one, m - px(3), px(126), right - m + px(6), px(32), TRUE);
#else
    MoveWindow(g_dir_box, m + px(12), px(152), right - px(122) - m - px(24), px(20), TRUE);
    MoveWindow(g_browse, right - px(112), px(142), px(112), px(38), TRUE);
    MoveWindow(g_one, m - px(3), g_stage == GOOD ? px(126) : px(198), right - m + px(6), px(32), TRUE);
    MoveWindow(g_two, m - px(3), px(236), right - m + px(6), px(32), TRUE);
#endif
    MoveWindow(g_cancel, right - px(284), foot, px(130), px(40), TRUE);
    MoveWindow(g_go, right - px(142), foot, px(142), px(40), TRUE);
    InvalidateRect(g_w, NULL, TRUE);
}
static void to_stage(int stage) {
    g_stage = stage;
    bool ask = stage == ASK;
    if (g_dir_box) ShowWindow(g_dir_box, ask ? SW_SHOW : SW_HIDE), ShowWindow(g_browse, ask ? SW_SHOW : SW_HIDE), ShowWindow(g_two, ask ? SW_SHOW : SW_HIDE);
    bool one = ask;
#ifndef REMOVER
    if (stage == GOOD) {
        one = true;
        SetWindowTextW(g_one, say(L"Open MusiQ now", L"Открыть MusiQ сейчас"));
        SendMessageW(g_one, BM_SETCHECK, BST_CHECKED, 0);
    }
#endif
    ShowWindow(g_one, one ? SW_SHOW : SW_HIDE);
    ShowWindow(g_cancel, ask ? SW_SHOW : SW_HIDE);
    EnableWindow(g_go, stage != BUSY);
    if (stage >= GOOD) { SetWindowTextW(g_go, say(L"Done", L"Готово")); SetFocus(g_go); }
    lay_out();
}
static DWORD WINAPI worker(void *x) {
    (void)x;
    bool com = SUCCEEDED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED));
    bool ok = !runs() || close_musiq();
    if (!ok) swprintf(g_why, 600, L"%ls", say(L"MusiQ is still running. Close it and try again.", L"MusiQ ещё работает. Закройте его и попробуйте снова."));
    ok = ok && work();
    if (com) CoUninitialize();
    PostMessageW(g_w, DONE, ok, 0);
    return ok;
}
#ifndef REMOVER
static void open_musiq(void) {
    // Not with ShellExecute, which may still be at it when this program ends.
    wchar_t exe[ROOM], run[ROOM + 2];
    PROCESS_INFORMATION p;
    STARTUPINFOW how = { .cb = sizeof how };
    join(exe, g_dir, L"MusiQ.exe");
    swprintf(run, ROOM + 2, L"\"%ls\"", exe);
    if (CreateProcessW(NULL, run, NULL, NULL, FALSE, 0, NULL, g_dir, &how, &p)) { CloseHandle(p.hThread); CloseHandle(p.hProcess); }
}
// Nobody sees the installer at work here, so what goes wrong is said, and the MusiQ that was closed comes back.
static int update(void) {
    bool ok = !runs() || close_musiq();
    if (!ok) swprintf(g_why, 600, L"%ls", say(L"MusiQ is still running. Close it and try again.", L"MusiQ ещё работает. Закройте его и попробуйте снова."));
    bool closed = ok;
    ok = ok && work();
    if (!ok) MessageBoxW(NULL, g_why, L"MusiQ", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
    if (closed) open_musiq();
    return ok ? 0 : 1;
}
#endif
static void go(void) {
    if (g_stage == BUSY) return;
    if (g_stage >= GOOD) {
#ifndef REMOVER
        if (g_stage == GOOD && SendMessageW(g_one, BM_GETCHECK, 0, 0) == BST_CHECKED) open_musiq();
#endif
        DestroyWindow(g_w);
        return;
    }
#ifdef REMOVER
    g_data = SendMessageW(g_one, BM_GETCHECK, 0, 0) == BST_CHECKED;
#else
    GetWindowTextW(g_dir_box, g_dir, ROOM - 20);
    if (!settle_dir()) { MessageBoxW(g_w, g_why, L"MusiQ", MB_OK | MB_ICONWARNING); SetFocus(g_dir_box); return; }
    g_start = SendMessageW(g_one, BM_GETCHECK, 0, 0) == BST_CHECKED;
    g_desktop = SendMessageW(g_two, BM_GETCHECK, 0, 0) == BST_CHECKED;
#endif
    if (runs() && MessageBoxW(g_w, say(L"MusiQ is running. Close it and go on?", L"MusiQ сейчас работает. Закрыть его и продолжить?"), L"MusiQ", MB_OKCANCEL | MB_ICONQUESTION) != IDOK) return;
    to_stage(BUSY);
    HANDLE t = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    if (t) CloseHandle(t); else to_stage(BAD);
}
#ifndef REMOVER
static void browse(void) {
    IFileOpenDialog *d = NULL;
    IShellItem *i = NULL;
    PWSTR p = NULL;
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&d))) return;
    IFileOpenDialog_SetOptions(d, FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    if (SUCCEEDED(IFileOpenDialog_Show(d, g_w)) && SUCCEEDED(IFileOpenDialog_GetResult(d, &i)) && SUCCEEDED(IShellItem_GetDisplayName(i, SIGDN_FILESYSPATH, &p)) && wcslen(p) < ROOM - 20) {
        wchar_t at[ROOM];
        wcscpy(at, p);
        if (_wcsicmp(PathFindFileNameW(at), L"MusiQ")) PathAppendW(at, L"MusiQ");
        SetWindowTextW(g_dir_box, at);
    }
    CoTaskMemFree(p);
    if (i) IShellItem_Release(i);
    IFileOpenDialog_Release(d);
}
#endif
static HWND button(const wchar_t *t, int id, DWORD how) {
    return CreateWindowExW(0, L"BUTTON", t, WS_CHILD | WS_VISIBLE | WS_TABSTOP | how, 0, 0, 0, 0, g_w, (HMENU)(INT_PTR)id, NULL, NULL);
}
static LRESULT CALLBACK heard(HWND w, UINT m, WPARAM a, LPARAM b) {
    switch (m) {
    case WM_CREATE:
        g_w = w;
#ifdef REMOVER
        g_one = button(say(L"Also remove settings, the Spotify sign-in and the cache", L"Удалить также настройки, вход в Spotify и кэш"), ONE, BS_AUTOCHECKBOX);
#else
        // The label is painted, so the field is named by a hidden one before it.
        CreateWindowExW(0, L"STATIC", say(L"Folder", L"Папка"), WS_CHILD, 0, 0, 0, 0, w, NULL, NULL, NULL);
        g_dir_box = CreateWindowExW(0, L"EDIT", g_dir, WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 0, 0, w, (HMENU)DIR, NULL, NULL);
        SendMessageW(g_dir_box, EM_LIMITTEXT, 200, 0);
        g_browse = button(say(L"Change…", L"Изменить…"), BROWSE, BS_PUSHBUTTON);
        g_one = button(say(L"Shortcut in the Start menu", L"Ярлык в меню «Пуск»"), ONE, BS_AUTOCHECKBOX);
        g_two = button(say(L"Shortcut on the desktop", L"Ярлык на рабочем столе"), TWO, BS_AUTOCHECKBOX);
        SendMessageW(g_one, BM_SETCHECK, BST_CHECKED, 0);
        SendMessageW(g_two, BM_SETCHECK, BST_CHECKED, 0);
#endif
        g_cancel = button(say(L"Cancel", L"Отмена"), CANCEL, BS_PUSHBUTTON);
#ifdef REMOVER
        g_go = button(say(L"Remove", L"Удалить"), GO, BS_DEFPUSHBUTTON);
#else
        g_go = button(say(L"Install", L"Установить"), GO, BS_DEFPUSHBUTTON);
#endif
        return 0;
    case WM_SIZE: lay_out(); return 0;
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)b;
        g_dpi = HIWORD(a);
        SetWindowPos(w, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        lay_out();
        return 0;
    }
    case WM_PAINT: paint(w); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_CTLCOLOREDIT: SetTextColor((HDC)a, PALE); SetBkColor((HDC)a, FIELD); return (LRESULT)g_field;
    case WM_CTLCOLORBTN: case WM_CTLCOLORSTATIC: return (LRESULT)g_back;
    case WM_NOTIFY: if (((NMHDR *)b)->code == (UINT)NM_CUSTOMDRAW) return draw_button((const NMCUSTOMDRAW *)b); break;
    case WM_COMMAND:
        if (LOWORD(a) == DIR && (HIWORD(a) == EN_SETFOCUS || HIWORD(a) == EN_KILLFOCUS)) InvalidateRect(w, NULL, FALSE);
        if (HIWORD(a) != BN_CLICKED) return 0;
        if (LOWORD(a) == GO || LOWORD(a) == IDOK) go();
#ifndef REMOVER
        if (LOWORD(a) == BROWSE) browse();
#endif
        if (LOWORD(a) == CANCEL || LOWORD(a) == IDCANCEL) SendMessageW(w, WM_CLOSE, 0, 0);
        return 0;
    case DONE: to_stage(a ? GOOD : BAD); return 0;
    case WM_CLOSE: if (g_stage != BUSY) DestroyWindow(w); return 0; // half done is worse than either
    case WM_DESTROY: PostQuitMessage(g_stage == GOOD ? 0 : 1); return 0;
    }
    return DefWindowProcW(w, m, a, b);
}

int WINAPI wWinMain(HINSTANCE self, HINSTANCE before, PWSTR line, int show) {
    (void)before; (void)show;
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    g_ru = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN;
    int argc;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; i++) if (!_wcsicmp(argv[i], L"/S")) g_quiet = true;
#ifdef REMOVER
    (void)line;
    if (!argv || hand_over(argc, argv)) return 0;
    SetCurrentDirectoryW(L"C:\\"); // not in the folder that has to go
#else
    first_dir();
    for (int i = 1; argv && i < argc; i++) {
        if (!_wcsicmp(argv[i], L"/NOSTART")) g_start = false;
        if (!_wcsicmp(argv[i], L"/NODESKTOP")) g_desktop = false;
        if (!_wcsicmp(argv[i], L"/UPDATE")) {
            g_update = g_quiet = true;
            g_start = has_link(&FOLDERID_Programs);
            g_desktop = has_link(&FOLDERID_Desktop);
        }
    }
    // In quotes as one argument, or bare to the end of the line, as other installers take it.
    const wchar_t *d = wcsstr(line, L"/D=");
    if (d && d > line && d[-1] == L'"') for (int i = 1; argv && i < argc; i++) if (!wcsncmp(argv[i], L"/D=", 3)) d = argv[i];
    if (d) { wcsncpy(g_dir, d + 3, ROOM - 20); g_dir[ROOM - 20] = 0; }
#endif
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (g_quiet) {
#ifndef REMOVER
        if (!settle_dir()) return 2;
        if (g_update) return update();
#endif
        if (runs() && !close_musiq()) return 2;
        return work() ? 0 : 1;
    }
    INITCOMMONCONTROLSEX ic = { sizeof ic, ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&ic);
    g_back = CreateSolidBrush(BACK);
    g_field = CreateSolidBrush(FIELD);
    g_dpi = (int)GetDpiForSystem();
    g_icon = LoadImageW(self, MAKEINTRESOURCEW(1), IMAGE_ICON, px(64), px(64), 0);
    WNDCLASSEXW c = { .cbSize = sizeof c, .lpfnWndProc = heard, .hInstance = self, .hCursor = LoadCursorW(NULL, IDC_ARROW), .lpszClassName = L"MusiQ.Setup",
        .hIcon = LoadIconW(self, MAKEINTRESOURCEW(1)), .hIconSm = LoadImageW(self, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0) };
    RegisterClassExW(&c);
#ifdef REMOVER
    int high = 260;
#else
    int high = 396;
#endif
    DWORD how = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r = { 0, 0, px(540), px(high) }, area;
    AdjustWindowRectExForDpi(&r, how, FALSE, 0, (UINT)g_dpi);
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    int ww = r.right - r.left, hh = r.bottom - r.top;
    HWND w = CreateWindowExW(0, c.lpszClassName, L"MusiQ", how, (area.left + area.right - ww) / 2, (area.top + area.bottom - hh) / 2, ww, hh, NULL, NULL, self, NULL);
    if (!w) return 3;
    BOOL dark = TRUE;
    DwmSetWindowAttribute(w, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    COLORREF bar = BACK;
    DwmSetWindowAttribute(w, DWMWA_CAPTION_COLOR, &bar, sizeof bar);
    to_stage(ASK);
    ShowWindow(w, SW_SHOWNORMAL);
    SetForegroundWindow(w);
    SetFocus(g_go);
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) if (!IsDialogMessageW(w, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
    return (int)m.wParam;
}
