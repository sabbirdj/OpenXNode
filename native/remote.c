// Requests from xnode.exe. It has no administrator rights, so it asks this app over a pipe: one message
// there, one back. Only the user who runs the app, and administrators, can connect. All they can do is
// what they can do on the canvas: switch VPNs on and off, and add an app with its profile.
#include "engine.h"
#include <sddl.h>
#include <shlobj.h>
#include <tlhelp32.h>

#define LINES 4
#define MOST 8192

enum { FREE, ASKED, TAKEN };
static struct { volatile LONG state; char text[MOST]; size_t n; HANDLE answered; } calls[LINES];
static SECURITY_ATTRIBUTES access;

static DWORD WINAPI line_main(void *arg) {
    int i = (int)(intptr_t)arg;
    wchar_t name[80];
    pipe_name(name);
    for (;;) {
        // The first one refuses to share the name with a pipe that another program made.
        HANDLE p = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | (i ? 0 : FILE_FLAG_FIRST_PIPE_INSTANCE), PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES, MOST, MOST, 0, &access);
        if (p == INVALID_HANDLE_VALUE) { if (!i) return 0; Sleep(1000); continue; }
        if (!i) for (static int once; !once; once = 1) // the others join it
            for (int k = 1; k < LINES; k++) { HANDLE t = CreateThread(NULL, 0, line_main, (void *)(intptr_t)k, 0, NULL); if (t) CloseHandle(t); }
        for (; ConnectNamedPipe(p, NULL) || GetLastError() == ERROR_PIPE_CONNECTED; DisconnectNamedPipe(p)) {
            DWORD got = 0, put;
            if (!ReadFile(p, calls[i].text, MOST, &got, NULL) || !got) continue;
            calls[i].n = got;
            InterlockedExchange(&calls[i].state, ASKED);
            if (WaitForSingleObject(calls[i].answered, 10000) != WAIT_OBJECT_0) {
                if (InterlockedCompareExchange(&calls[i].state, FREE, ASKED) == ASKED) continue; // the app is busy; xnode.exe asks again
                WaitForSingleObject(calls[i].answered, INFINITE);
            }
            WriteFile(p, calls[i].text, (DWORD)calls[i].n, &put, NULL);
            FlushFileBuffers(p);
            InterlockedExchange(&calls[i].state, FREE);
        }
        CloseHandle(p);
    }
}
void remote_start(void) {
    wchar_t sid[200], text[400];
    if (!user_sid(sid)) return;
    // "ME": programs without administrator rights may write to it.
    swprintf(text, 400, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;%ls)S:(ML;;NW;;;ME)", sid);
    access.nLength = sizeof access;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(text, SDDL_REVISION_1, &access.lpSecurityDescriptor, NULL)) return;
    for (int i = 0; i < LINES; i++) calls[i].answered = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE t = CreateThread(NULL, 0, line_main, NULL, 0, NULL);
    if (t) CloseHandle(t);
}

// ---- called from Blood ----

// The next request, with its number on a line above it. 0 bytes: none.
uint64_t at_ask(uint8_t *out, size_t cap) {
    for (int i = 0; i < LINES; i++) {
        if (InterlockedCompareExchange(&calls[i].state, TAKEN, ASKED) != ASKED) continue;
        int n = snprintf((char *)out, cap, "%d\n%.*s", i, (int)calls[i].n, calls[i].text);
        return n > 0 && (size_t)n < cap ? (uint64_t)n : 0;
    }
    return 0;
}
void at_answer(uint64_t i, const uint8_t *text, size_t n) {
    if (i >= LINES || calls[i].state != TAKEN) return;
    calls[i].n = min(n, MOST);
    memcpy(calls[i].text, text, calls[i].n);
    SetEvent(calls[i].answered);
}

// Whether a program is open.
uint32_t at_is_open(const uint8_t *path, size_t n) {
    wchar_t want[1024], got[1024];
    PROCESSENTRY32W e = { .dwSize = sizeof e };
    uint32_t open = 0;
    want[n && n < 1000 ? MultiByteToWideChar(CP_UTF8, 0, (const char *)path, (int)n, want, 1023) : 0] = 0;
    const wchar_t *base = wcsrchr(want, L'\\');
    HANDLE snap = base ? CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) : INVALID_HANDLE_VALUE;
    if (snap == INVALID_HANDLE_VALUE) return 0;
    for (BOOL more = Process32FirstW(snap, &e); more && !open; more = Process32NextW(snap, &e)) {
        if (_wcsicmp(e.szExeFile, base + 1)) continue;
        DWORD cap = 1024;
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID);
        if (h && QueryFullProcessImageNameW(h, 0, got, &cap) && match_same_app(want, got)) open = 1;
        if (h) CloseHandle(h);
    }
    CloseHandle(snap);
    return open;
}

// A desktop shortcut that opens a program through its VPN. Returns 0 if it couldn't be made.
uint32_t at_shortcut(const uint8_t *path, size_t n) {
    wchar_t exe[1024], xnode[MAX_PATH + 20], home[MAX_PATH];
    exe[n && n < 1000 ? MultiByteToWideChar(CP_UTF8, 0, (const char *)path, (int)n, exe, 1023) : 0] = 0;
    GetModuleFileNameW(NULL, xnode, MAX_PATH);
    wcscpy(wcsrchr(xnode, L'\\') + 1, L"bin\\xnode.exe");
    if (update_home(home)) startup_job(SHORTCUTS, 1, NULL); // so that it won't ask for administrator
    return (uint32_t)make_shortcut(xnode, exe);
}
