// xnode.exe: opens a program through the VPN that it has in OpenXNode. Shortcuts use it, and people can
// type it. It has no administrator rights, so the programs it opens don't get any either.
//
//   xnode <program> [/s] [/profile <file>] [-- what the program itself should get]
//   xnode /shortcut <program>      put a shortcut for it on the desktop
//   xnode /off [program]           switch off its VPN, or all of them
//   xnode /status                  what is on
//
// Exit codes: 0 done, 1 it didn't work, 2 the user cancelled, 3 wrong use.
#include "../native/engine.h"
#include <commdlg.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>

typedef struct { int32_t kind, x, y, w, h, amount; } Event;
enum { EV_CLOSE = 1, EV_DOWN = 3, EV_MOVE = 4, EV_TICK = 7, EV_LEAVE = 9, EV_DOUBLE = 11, EV_KEY = 12 };
uint32_t wn_open(const uint8_t *, size_t, int32_t, int32_t);
void wn_show(void);
void wn_hide(void);
double wn_now(void);
uint32_t wn_motion(void);
void wn_next(Event *, double);
uint32_t wn_begin(uint32_t);
void wn_end(void);
void wn_box(float, float, float, float, float, uint32_t, uint32_t, float);
void wn_dot(float, float, float, uint32_t);
void wn_wire(const float *, size_t, uint32_t, float, float, float);
uint32_t wn_icon(float, float, float, const uint8_t *, size_t);
void wn_text(float, float, float, float, const uint8_t *, size_t, float, int32_t, uint32_t, uint32_t);
void wn_cursor(uint32_t);

static wchar_t program[1024], title[100], file[1024], rest[4096], home[MAX_PATH]; // home: OpenXNode's folder
static char exe8[3072];
static int silent;
static volatile LONG stop; // the user pressed Cancel
static CRITICAL_SECTION told;
static wchar_t message[600] = L"Starting", profile[200];

static void say(const wchar_t *text, const wchar_t *through) {
    EnterCriticalSection(&told);
    swprintf(message, 600, L"%ls", text);
    if (through) swprintf(profile, 200, L"%ls", through);
    LeaveCriticalSection(&told);
}

// For startup.c: only an installed copy has the task.
int update_home(wchar_t out[MAX_PATH]) { wcscpy(out, home); return 1; }

// ---- talking to the app ----

// One question, one answer. Returns 0 while the app isn't there.
static int ask(const char *what, const wchar_t *path, const wchar_t *extra, char *out, DWORD cap) {
    char text[7000], a[3072] = "", b[3072] = "";
    wchar_t name[80];
    DWORD got = 0;
    pipe_name(name);
    if (path) WideCharToMultiByte(CP_UTF8, 0, path, -1, a, sizeof a, NULL, NULL);
    if (extra) WideCharToMultiByte(CP_UTF8, 0, extra, -1, b, sizeof b, NULL, NULL);
    int n = snprintf(text, sizeof text, "%s\n%s\n%s", what, a, b);
    if (!CallNamedPipeW(name, text, (DWORD)n, out, cap - 1, &got, 2000)) return 0;
    out[got] = 0;
    return 1;
}
static int is_there(void) { wchar_t name[80]; pipe_name(name); return WaitNamedPipeW(name, 1) || GetLastError() != ERROR_FILE_NOT_FOUND; }

// Opens OpenXNode in the tray if it isn't open. The first time, Windows asks for administrator; the app
// then adds a task, and this uses that from then on.
static int start_app(void) {
    if (is_there()) return 1;
#ifdef XN_TEST
    say(L"OpenXNode isn't open.", NULL);
    return 0;
#else
    wchar_t app[MAX_PATH + 20];
    int asked = 0;
    swprintf(app, MAX_PATH + 20, L"%ls\\OpenXNode.exe", home);
    if (GetFileAttributesW(app) == INVALID_FILE_ATTRIBUTES) { say(L"OpenXNode.exe isn't in its folder. Install OpenXNode again.", NULL); return 0; }
    for (int i = 0; i < 450 && !stop; i++) { // 90 seconds: it may be installing an update, or still closing
        if (is_there()) return 1;
        if (i % 20 == 0 && !asked && FAILED(startup_job(SHORTCUTS, 4, NULL))) {
            SHELLEXECUTEINFOW run = { .cbSize = sizeof run, .fMask = SEE_MASK_FLAG_NO_UI, .lpVerb = L"runas", .lpFile = app, .lpParameters = L"--tray --once", .nShow = SW_HIDE };
            if (!ShellExecuteExW(&run)) { say(L"OpenXNode needs your permission to set up a VPN. Try again and choose Yes.", NULL); return 0; }
            asked = 1;
        }
        Sleep(200);
    }
    if (!stop) say(L"OpenXNode didn't start.", NULL);
    return 0;
#endif
}

// ---- opening the program ----

// The app quits when nobody asks for anything. Choosing a file may take a while, so this keeps asking.
static DWORD WINAPI keep_awake(void *done) {
    char answer[8192];
    while (WaitForSingleObject(done, 2000) == WAIT_TIMEOUT) ask("status", NULL, NULL, answer, sizeof answer);
    return 0;
}
static int choose_profile(void) {
    wchar_t caption[200];
    swprintf(caption, 200, L"Choose the VPN profile for %ls (only this once)", title);
    OPENFILENAMEW o = { .lStructSize = sizeof o, .lpstrFile = file, .nMaxFile = 1024, .lpstrFilter = L"OpenVPN profiles (*.ovpn;*.conf)\0*.ovpn;*.conf\0All files\0*.*\0",
        .lpstrTitle = caption, .Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY };
    *file = 0;
    HANDLE done = CreateEventW(NULL, TRUE, FALSE, NULL), awake = CreateThread(NULL, 0, keep_awake, done, 0, NULL);
    int chosen = GetOpenFileNameW(&o);
    SetEvent(done);
    if (awake) { WaitForSingleObject(awake, 5000); CloseHandle(awake); }
    return chosen;
}
// Waits for the VPN and then opens the program, never before. 0: done, 1: no, 2: cancelled.
static int go(void) {
    char answer[8192];
    if (!start_app()) return stop ? 2 : 1;
    ULONG pid = 0;
    wchar_t name[80];
    pipe_name(name);
    HANDLE p = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (p != INVALID_HANDLE_VALUE) { if (GetNamedPipeServerProcessId(p, &pid)) AllowSetForegroundWindow(pid); CloseHandle(p); } // for its sign-in window
    int lost = 0, chosen = *file != 0;
    const char *what = "run";
    while (!stop) {
        if (!ask(what, program, !strcmp(what, "run") && *file ? file : NULL, answer, sizeof answer)) {
            if (!is_there() && !start_app()) return stop ? 2 : 1; // it closed in the meantime
            if (++lost > 20) { say(L"OpenXNode stopped answering.", NULL); return 1; }
            Sleep(250);
            continue;
        }
        lost = 0;
        if (!strcmp(answer, "profile")) {
            if (chosen) { say(L"This profile can't be read. Choose another file.", NULL); *file = 0; chosen = 0; return 1; }
            say(L"Choose its VPN profile", NULL);
            if (!choose_profile()) return 2;
            chosen = 1;
            what = "run";
            continue;
        }
        *file = 0; // it is on the canvas now
        what = "look";
        if (!strncmp(answer, "error\n", 6)) {
            wchar_t text[600];
            text[MultiByteToWideChar(CP_UTF8, 0, answer + 6, -1, text, 599) ? 599 : 0] = 0;
            say(text, NULL);
            return 1;
        }
        if (!strcmp(answer, "on")) break;
        if (!strncmp(answer, "wait\n", 5)) {
            wchar_t text[600], *through;
            text[MultiByteToWideChar(CP_UTF8, 0, answer + 5, -1, text, 599) ? 599 : 0] = 0;
            if ((through = wcschr(text, L'\n'))) *through++ = 0;
            say(text, through);
        }
        Sleep(200);
    }
    if (stop) { ask("cancel", program, NULL, answer, sizeof answer); return 2; }
    wchar_t folder[1024];
    wcscpy(folder, program);
    *wcsrchr(folder, L'\\') = 0;
    SHELLEXECUTEINFOW run = { .cbSize = sizeof run, .fMask = SEE_MASK_FLAG_NO_UI, .lpFile = program, .lpParameters = *rest ? rest : NULL, .lpDirectory = folder, .nShow = SW_SHOWNORMAL };
    if (!ShellExecuteExW(&run)) {
        wchar_t text[200];
        swprintf(text, 200, L"Windows couldn't open it (error %lu).", GetLastError());
        ask("cancel", program, NULL, answer, sizeof answer);
        say(text, NULL);
        return 1;
    }
    for (int i = 0; i < 8 && !ask("opened", program, NULL, answer, sizeof answer); i++) Sleep(250); // it keeps the VPN on
    return 0;
}

// ---- the window ----

#define WIDE 440.0f
#define TALL 176.0f
enum { BG = 0x111113, EDGE = 0x33333A, HOVER = 0x3A3A42, TEXT = 0xF0F0F2, MUTED = 0x9A9AA5, LIGHT = 0xECECEF, AMBER = 0xE0A23C };
static volatile LONG result; // of `go`, plus 1; 0 while it works

static DWORD WINAPI work(void *unused) {
    (void)unused;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    int r = go();
    CoUninitialize();
    InterlockedExchange(&result, r + 1);
    return 0;
}
static void words(float x, float y, float w, float h, const wchar_t *t, float size, int weight, uint32_t color, uint32_t style) {
    char s[1800];
    int n = WideCharToMultiByte(CP_UTF8, 0, t, -1, s, sizeof s, NULL, NULL);
    wn_text(x, y, w, h, (const uint8_t *)s, n > 0 ? (size_t)n - 1 : 0, size, weight, color, style);
}
static void button(float x, const wchar_t *label, int hot, int main) {
    uint32_t fill = main ? hot ? 0xFFFFFF : LIGHT : hot ? HOVER : 0x1F1F23;
    wn_box(x, 126, 120, 34, 9, fill, main ? fill : EDGE, 1);
    words(x + 4, 125, 112, 34, label, 13.5f, 600, main ? BG : TEXT, 1);
}
static int under(float x, float y, int failed) {
    if (y < 126 || y >= 160) return 0;
    if (x >= WIDE - 144 && x < WIDE - 24) return 1;
    return failed && x >= WIDE - 272 && x < WIDE - 152 ? 2 : 0;
}
static void draw(int failed, int hot, float phase) {
    wchar_t text[600], line[800], head[160];
    if (!wn_begin(BG)) return;
    EnterCriticalSection(&told);
    wcscpy(text, message);
    if (!failed && *profile) swprintf(line, 800, L"%ls\n%ls", profile, text); else wcscpy(line, text);
    LeaveCriticalSection(&told);
    swprintf(head, 160, failed ? L"%ls wasn't opened" : L"Opening %ls through its VPN", title);
    if (!wn_icon(24, 24, 48, (const uint8_t *)exe8, strlen(exe8))) {
        const wchar_t letter[] = { *title, 0 };
        wn_box(24, 24, 48, 48, 12, 0x6D5BD0, 0, 0);
        words(24, 23, 48, 48, letter, 25, 600, 0xFFFFFF, 1);
    }
    words(90, 18, WIDE - 110, 28, head, 16, 600, TEXT, 0);
    words(90, 47, WIDE - 114, 72, line, 13, 400, MUTED, 2);
    if (!failed) {
        const float wire[] = { 24, 143, 90, 149, 156, 151, 222, 149, WIDE - 164, 143 };
        wn_wire(wire, 10, 0x7A5A24, 4, 0, 0);
        wn_wire(wire, 10, 0xFFE2AE, 2.4f, 9, phase);
        for (int i = 0; i < 2; i++) { wn_dot(i ? WIDE - 164 : 24, 143, 5, AMBER); wn_dot(i ? WIDE - 164 : 24, 143, 2, BG); }
    }
    button(WIDE - 144, failed ? L"Close" : L"Cancel", hot == 1, 0);
    if (failed) button(WIDE - 272, L"Try again", hot == 2, 1);
    wn_end();
}
static void begin(void) {
    stop = 0;
    result = 0;
    say(L"Starting", NULL);
    HANDLE t = CreateThread(NULL, 0, work, NULL, 0, NULL);
    if (t) CloseHandle(t);
}
// Shows how it goes, or what went wrong. `failed`: start with that. Returns the exit code.
static int window(int failed) {
    char name[400];
    int n = snprintf(name, sizeof name, "%ls (VPN)", title), hot = 0;
    if (!wn_open((const uint8_t *)name, (size_t)max(n, 0), (int)WIDE, (int)TALL)) return 1;
    int motion = wn_motion() != 0;
    if (!failed) begin();
    draw(failed, 0, 0);
    wn_show();
    double from = wn_now();
    for (;;) {
        Event e;
        wn_next(&e, failed ? 250 : 33);
        for (int k = 0; e.kind != EV_TICK && k < 64; k++, wn_next(&e, 0)) {
            if (e.kind == EV_MOVE) { hot = under((float)e.x, (float)e.y, failed); wn_cursor(hot ? 1 : 0); }
            if (e.kind == EV_LEAVE) hot = 0;
            int what = e.kind == EV_DOWN || e.kind == EV_DOUBLE ? under((float)e.x, (float)e.y, failed) : 0;
            if (e.kind == EV_CLOSE || (e.kind == EV_KEY && e.amount == VK_ESCAPE)) what = 1;
            if (e.kind == EV_KEY && e.amount == VK_RETURN && failed) what = 2;
            if (what == 1) {
                wn_hide();
                if (failed) return 1;
                InterlockedExchange(&stop, 1); // the VPN goes off again
                for (int i = 0; i < 100 && !result; i++) Sleep(50);
                return 2;
            }
            if (what == 2) { failed = 0; hot = 0; begin(); }
        }
        if (!failed && result) {
            if (result != 2) { wn_hide(); return result - 1; }
            failed = 1;
            hot = 0;
        }
        draw(failed, hot, motion ? (float)(wn_now() - from) * 60 : 0);
    }
}

// ---- the command line ----

// Prints to the terminal that this was typed in, or to a file or pipe. Returns 0 if there is neither.
static int print(const char *text) {
    DWORD put, kind;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE || !GetFileType(out)) {
        if (!AttachConsole(ATTACH_PARENT_PROCESS)) return 0;
        out = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (GetConsoleMode(out, &kind)) WriteFile(out, "\r\n", 2, &put, NULL);
    }
    return WriteFile(out, text, (DWORD)strlen(text), &put, NULL);
}
// The same, or a box if this came from a shortcut.
static void tell(const char *text) {
    if (!print(text)) MessageBoxA(NULL, text, "OpenXNode", MB_ICONINFORMATION | MB_SETFOREGROUND);
}
static const char usage[] =
    "xnode opens a program through its own VPN, set up in OpenXNode.\r\n\r\n"
    "  xnode <program> [/s]             open it, once its VPN is connected\r\n"
    "        /s                         show nothing, unless something goes wrong\r\n"
    "        /profile <file.ovpn>       the VPN to use the first time, instead of asking\r\n"
    "        -- <anything>              pass this on to the program\r\n"
    "  xnode /shortcut <program>        put a shortcut for it on the desktop\r\n"
    "  xnode /off [program]             switch off its VPN, or all of them\r\n"
    "  xnode /status                    show what is on\r\n\r\n"
    "The first time, it asks for the .ovpn file and remembers it. The VPN goes off when the program closes.\r\n\r\n"
    "  xnode opera /s\r\n"
    "  xnode \"C:\\Program Files\\Mozilla Firefox\\firefox.exe\" -- -private-window\r\n";

static int is(const wchar_t *arg, const wchar_t *name) { return (*arg == L'/' || *arg == L'-') && !_wcsicmp(arg + 1 + (arg[0] == L'-' && arg[1] == L'-'), name); }

static int is_file(const wchar_t *p) { DWORD a = GetFileAttributesW(p); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); }
// Finds "opera", "opera.exe" or a path, the way Windows' Run box does.
static int find_program(const wchar_t *given) {
    wchar_t name[1024], key[1200];
    const wchar_t *dot = wcsrchr(given, L'.'), *slash = wcsrchr(given, L'\\');
    if (wcslen(given) > 1000) return 0;
    swprintf(name, 1024, L"%ls%ls", given, dot && (!slash || dot > slash) && !_wcsicmp(dot, L".exe") ? L"" : L".exe");
    if (GetFullPathNameW(name, 1024, program, NULL) && is_file(program)) return 1;
    if (wcspbrk(name, L"\\/:")) return 0;
    swprintf(key, 1200, L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\%ls", name);
    HKEY roots[] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
    for (int i = 0; i < 2; i++) {
        DWORD size = sizeof program - 2;
        if (RegGetValueW(roots[i], key, NULL, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, NULL, program, &size)) continue;
        PathUnquoteSpacesW(program);
        if (is_file(program)) return 1;
    }
    return SearchPathW(NULL, name, NULL, 1024, program, NULL) && is_file(program);
}
// Adds one argument the way that programs take it apart again.
static void pass_on(const wchar_t *a) {
    size_t n = wcslen(rest), cap = sizeof rest / sizeof *rest;
    if (n + wcslen(a) * 2 + 4 >= cap) return;
    wchar_t *to = rest + n;
    if (n) *to++ = L' ';
    int quote = !*a || wcspbrk(a, L" \t\"");
    if (quote) *to++ = L'"';
    for (int slashes = 0;; a++) {
        if (*a == L'\\') { slashes++; *to++ = *a; continue; }
        if ((*a == L'"' || !*a) && quote) while (slashes > 0) { *to++ = L'\\'; slashes--; }
        if (!*a) break;
        if (*a == L'"') *to++ = L'\\';
        *to++ = *a;
        slashes = 0;
    }
    if (quote) *to++ = L'"';
    *to = 0;
}

int WINAPI wWinMain(HINSTANCE me, HINSTANCE unused, PWSTR line, int show) {
    (void)me; (void)unused; (void)line; (void)show;
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    InitializeCriticalSection(&told);
    GetModuleFileNameW(NULL, home, MAX_PATH); // ...\OpenXNode\bin\xnode.exe
    wchar_t self[MAX_PATH], *cut;
    wcscpy(self, home);
    for (int i = 0; i < 2; i++) if ((cut = wcsrchr(home, L'\\'))) *cut = 0;

    int count, off = 0, status = 0, link = 0, wrong = 0;
    wchar_t **arg = CommandLineToArgvW(GetCommandLineW(), &count), *given = NULL;
    for (int i = 1; arg && i < count; i++) {
        if (!wcscmp(arg[i], L"--")) { while (++i < count) pass_on(arg[i]); break; }
        if (is(arg[i], L"s") || is(arg[i], L"silent")) silent = 1;
        else if (is(arg[i], L"off")) off = 1;
        else if (is(arg[i], L"status")) status = 1;
        else if (is(arg[i], L"shortcut")) link = 1;
        else if (is(arg[i], L"profile") && i + 1 < count) { if (!GetFullPathNameW(arg[++i], 1024, file, NULL) || !is_file(file)) { tell("That VPN profile doesn't exist.\r\n"); return 3; } }
        else if (!given && *arg[i] != L'/' && *arg[i] != L'-') given = arg[i];
        else wrong = 1;
    }
    if (wrong || off + status + link > 1 || (!given && !off && !status)) { tell(usage); return 3; }
    if (given && !find_program(given)) {
        char text[3200];
        snprintf(text, sizeof text, "There is no program \"%.1000ls\".\r\n", given);
        tell(text);
        return 3;
    }
    char answer[8192];
    if (status || off) {
        if (!is_there() || !ask(off ? "off" : "status", given ? program : NULL, NULL, answer, sizeof answer)) { print("OpenXNode isn't open, so every VPN of it is off.\r\n"); return 0; }
        int bad = !strncmp(answer, "error\n", 6);
        print(bad ? answer + 6 : off ? "Switched off." : answer);
        if (bad || off) print("\r\n");
        return bad;
    }
    if (link) {
        int ok = make_shortcut(self, program);
        print(ok ? "The shortcut is on your desktop.\r\n" : "The shortcut couldn't be made.\r\n");
        return !ok;
    }

    app_title(program, title, 100);
    WideCharToMultiByte(CP_UTF8, 0, program, -1, exe8, sizeof exe8, NULL, NULL);
    // A second click while the first one is still connecting changes nothing.
    wchar_t lock[80];
    uint32_t h = 2166136261u;
    for (const wchar_t *p = program; *p; p++) h = (h ^ towlower(*p)) * 16777619u;
    swprintf(lock, 80, L"Local\\OpenXNode.open.%08x", h);
    CreateMutexW(NULL, FALSE, lock);
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    if (!silent) return window(0);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    int r = go();
    CoUninitialize();
    return r == 1 ? window(1) : r;
}
