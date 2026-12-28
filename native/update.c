// Updates from GitHub. A release holds OpenXNode-Setup.exe and latest.txt, which gives its version and
// SHA-256 (build-installer.ps1 writes it). Both are plain downloads: GitHub's API refuses busy addresses.
//
// Only a copy that Setup installed updates itself. Its folder can be written by administrators only, so
// nobody can swap the file between the check and the moment it runs.
#include "engine.h"
#include <bcrypt.h>
#include <shellapi.h>
#include <shlobj.h>
#include <winhttp.h>

#ifndef UPDATE_SITE // the native test uses a server of its own
#define UPDATE_SITE "https://github.com/sabbirdj/OpenXNode/releases"
#endif
#define SETUP_NAME "OpenXNode-Setup.exe"
#define MOST_BYTES (64u << 20)

enum { UP_IDLE, UP_CHECKING, UP_CURRENT, UP_FOUND, UP_DOWNLOADING, UP_READY, UP_FAILED };

static volatile LONG state, busy;
static SRWLOCK lock = SRWLOCK_INIT;
static char newest[40], sum[65], problem[200];

static int fail(const char *text) {
    AcquireSRWLockExclusive(&lock);
    snprintf(problem, sizeof problem, "%s", text);
    ReleaseSRWLockExclusive(&lock);
    InterlockedExchange(&state, UP_FAILED);
    return 0;
}

// ---- versions ----

// "1.2.3" to one number that can be compared; 0 for anything else.
uint64_t update_version(const char *s) {
    uint64_t v = 0;
    for (int part = 0; part < 3; part++) {
        size_t n = strspn(s, "0123456789");
        if (n < 1 || n > 4 || s[n] != (part < 2 ? '.' : 0)) return 0;
        v = v << 16 | (uint64_t)atoi(s);
        s += n + 1;
    }
    return v;
}
static uint64_t file_version(const wchar_t *path) {
    DWORD junk, n = GetFileVersionInfoSizeW(path, &junk);
    VS_FIXEDFILEINFO *v;
    UINT len;
    uint64_t out = 0;
    void *info = n ? malloc(n) : NULL;
    if (info && GetFileVersionInfoW(path, 0, n, info) && VerQueryValueW(info, L"\\", (void **)&v, &len))
        out = (uint64_t)HIWORD(v->dwFileVersionMS) << 32 | (uint64_t)LOWORD(v->dwFileVersionMS) << 16 | HIWORD(v->dwFileVersionLS);
    free(info);
    return out;
}
static uint64_t my_version(void) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    return file_version(exe);
}
// Reads latest.txt: "version=1.2.3" and "sha256=<64 hex digits>".
int update_read(const char *text, char version[40], char hash[65]) {
    const char *v = strstr(text, "version="), *h = strstr(text, "sha256=");
    if (!v || !h) return 0;
    size_t n = strspn(v += 8, "0123456789."), k = strspn(h += 7, "0123456789abcdef");
    if (n > 20 || k != 64) return 0;
    snprintf(version, 40, "%.*s", (int)n, v);
    snprintf(hash, 65, "%.64s", h);
    return update_version(version) != 0;
}

// ---- where things are ----

// The app's folder, if Setup put it there.
int update_home(wchar_t out[MAX_PATH]) {
#ifdef UPDATE_HOME
    wcscpy(out, UPDATE_HOME);
    return 1;
#else
    wchar_t exe[MAX_PATH], want[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (SHGetFolderPathW(NULL, CSIDL_PROGRAM_FILES, NULL, 0, out)) return 0;
    wcscat(out, L"\\OpenXNode");
    swprintf(want, MAX_PATH, L"%ls\\OpenXNode.exe", out);
    return !_wcsicmp(exe, want);
#endif
}
static int waiting_path(wchar_t out[MAX_PATH]) {
    if (!update_home(out)) return 0;
    wcscat(out, L"\\Update.exe");
    return 1;
}
// A checked Setup, newer than this program, that has not been run yet.
static int is_waiting(wchar_t path[MAX_PATH]) { return waiting_path(path) && file_version(path) > my_version(); }

// ---- downloading ----

// Gets a file into `buf`, or into `file` with its SHA-256 in `hash`. Returns its size, or 0.
static DWORD fetch(const char *address, char *buf, DWORD cap, HANDLE file, char hash[65]) {
    wchar_t url[400], host[200], path[400];
    URL_COMPONENTS u = { .dwStructSize = sizeof u, .lpszHostName = host, .dwHostNameLength = 200, .lpszUrlPath = path, .dwUrlPathLength = 400 };
    HINTERNET net = NULL, con = NULL, req = NULL;
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE h = NULL;
    static char chunk[65536]; // one worker at a time
    DWORD total = 0, got = 0, put, code = 0, size = sizeof code;
    swprintf(url, 400, L"%hs", address);
    int ok = WinHttpCrackUrl(url, 0, 0, &u)
        && (net = WinHttpOpen(L"OpenXNode", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, NULL, NULL, 0))
        && WinHttpSetTimeouts(net, 15000, 15000, 15000, 30000)
        && (con = WinHttpConnect(net, host, u.nPort, 0))
        && (req = WinHttpOpenRequest(con, L"GET", path, NULL, NULL, NULL, (u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) | WINHTTP_FLAG_REFRESH))
        && WinHttpSendRequest(req, NULL, 0, NULL, 0, 0, 0) && WinHttpReceiveResponse(req, NULL)
        && WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &code, &size, NULL) && code == 200;
    if (ok && hash) ok = !BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) && !BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0);
    while (ok && (ok = WinHttpReadData(req, chunk, sizeof chunk, &got)) && got) {
        if (total + got > cap) { ok = 0; break; }
        if (buf) memcpy(buf + total, chunk, got);
        else ok = WriteFile(file, chunk, got, &put, NULL) && put == got && !BCryptHashData(h, (PUCHAR)chunk, got, 0);
        total += got;
    }
    if (ok && hash) {
        UCHAR raw[32];
        ok = !BCryptFinishHash(h, raw, 32, 0);
        for (int i = 0; ok && i < 32; i++) sprintf(hash + i * 2, "%02x", raw[i]);
    }
    if (h) BCryptDestroyHash(h);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    if (net) WinHttpCloseHandle(net);
    return ok ? total : 0;
}

static int check(void) {
    char text[1025] = "", version[40], hash[65];
    InterlockedExchange(&state, UP_CHECKING);
    if (!fetch(UPDATE_SITE "/latest/download/latest.txt", text, sizeof text - 1, NULL, NULL)) return fail("Couldn't reach GitHub, or there is no release yet.");
    if (!update_read(text, version, hash)) return fail("The newest release has no usable version file.");
    if (update_version(version) <= my_version()) { InterlockedExchange(&state, UP_CURRENT); return 0; }
    AcquireSRWLockExclusive(&lock);
    strcpy(newest, version);
    strcpy(sum, hash);
    ReleaseSRWLockExclusive(&lock);
    InterlockedExchange(&state, UP_FOUND);
    return 1;
}
static int download(void) {
    char url[300], hash[65] = "";
    wchar_t path[MAX_PATH], part[MAX_PATH + 8];
    if (!waiting_path(path)) return 0; // not installed: the user gets it from the web page
    if (file_version(path) == update_version(newest)) { InterlockedExchange(&state, UP_READY); return 1; }
    InterlockedExchange(&state, UP_DOWNLOADING);
    swprintf(part, MAX_PATH + 8, L"%ls.part", path);
    HANDLE f = CreateFileW(part, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return fail("Couldn't write the update to disk.");
    snprintf(url, sizeof url, UPDATE_SITE "/download/v%s/" SETUP_NAME, newest);
    DWORD got = fetch(url, NULL, MOST_BYTES, f, hash);
    CloseHandle(f);
    const char *bad = !got ? "The update didn't finish downloading."
        : strcmp(hash, sum) || file_version(part) != update_version(newest) ? "The update was not the expected file, so it was not used."
        : !MoveFileExW(part, path, MOVEFILE_REPLACE_EXISTING) ? "Couldn't write the update to disk." : NULL;
    if (bad) { DeleteFileW(part); return fail(bad); }
    InterlockedExchange(&state, UP_READY);
    return 1;
}
static DWORD WINAPI work(void *arg) {
    int what = (int)(intptr_t)arg;
    if (what == 2 ? *newest != 0 : check()) if (what) download();
    InterlockedExchange(&busy, 0);
    return 0;
}

// ---- called from Blood ----

// 0: look for a new version. 1: and download it. 2: download the one that was found.
void at_update(uint32_t what) {
    if (state == UP_READY || InterlockedExchange(&busy, 1)) return;
    HANDLE t = CreateThread(NULL, 0, work, (void *)(intptr_t)what, 0, NULL);
    if (t) CloseHandle(t); else busy = 0;
}
uint32_t at_update_state(void) { return (uint32_t)state; }
// The new version, or what went wrong.
uint64_t at_update_text(uint8_t *out, size_t cap) {
    AcquireSRWLockShared(&lock);
    const char *s = state == UP_FAILED ? problem : newest;
    size_t n = min(strlen(s), cap);
    memcpy(out, s, n);
    ReleaseSRWLockShared(&lock);
    return n;
}
uint64_t at_version(uint8_t *out, size_t cap) {
    char t[40];
    uint64_t v = my_version();
    size_t n = (size_t)snprintf(t, sizeof t, "%d.%d.%d", (int)(v >> 32), (int)(v >> 16 & 65535), (int)(v & 65535));
    if (n > cap) return 0;
    memcpy(out, t, n);
    return n;
}
// Installs a waiting update; this program must exit right after. Returns 0 if there is none.
// 0: only install. 1: and open the app again. 2: and open it in the tray.
uint32_t at_update_run(uint32_t then) {
    wchar_t path[MAX_PATH], cmd[MAX_PATH + 40], sys[MAX_PATH];
    if (!is_waiting(path)) return 0;
    GetSystemDirectoryW(sys, MAX_PATH);
    swprintf(cmd, MAX_PATH + 40, L"\"%ls\" /S%ls", path, then == 2 ? L" /open /tray" : then ? L" /open" : L"");
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(path, cmd, NULL, NULL, FALSE, 0, NULL, sys, &si, &pi)) return 0;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
}
// The release page. Explorer opens it, so that the browser doesn't run as administrator.
void at_update_page(void) {
    wchar_t win[MAX_PATH], exe[MAX_PATH + 20], page[300];
    GetWindowsDirectoryW(win, MAX_PATH);
    swprintf(exe, MAX_PATH + 20, L"%ls\\explorer.exe", win);
    swprintf(page, 300, L"\"%hs/latest\"", UPDATE_SITE);
    ShellExecuteW(NULL, L"open", exe, page, NULL, SW_SHOWNORMAL);
}

// 0: not just updated. 1: updated. 2: the update didn't go in.
static uint32_t result;
uint32_t at_updated(void) { return result; }
// Before the window opens: whether Setup has just run, and the update it leaves behind.
void update_boot(int just_ran) {
    wchar_t path[MAX_PATH];
    if (just_ran) result = is_waiting(path) ? 2 : 1;
}
// Setup may still be on its way out, so this tries for a while. Not for the window's thread.
void update_clean(void) {
    wchar_t path[MAX_PATH];
    if (!waiting_path(path) || (!result && is_waiting(path))) return;
    for (int i = 0; i < 20 && !DeleteFileW(path) && GetLastError() != ERROR_FILE_NOT_FOUND; i++) Sleep(500);
}
