// OpenXNode's installer. A copy of it, named Uninstall.exe, is the uninstaller.
//
//   OpenXNode-Setup.exe            asks, then installs or updates
//   OpenXNode-Setup.exe /S         the same without asking or showing anything; /nodesktop and /nopath
//                                  leave out the desktop shortcut and the entry in PATH
//   OpenXNode-Setup.exe /S /open   and then opens the app, in the tray with /tray; the app updates itself so
//   Uninstall.exe [/S]             removes OpenXNode (or: OpenXNode-Setup.exe /uninstall)
//
// Built by build-installer.ps1. With AT_TEST it installs into %AT_ROOT% for this user only and needs no
// administrator, so that the whole thing can be tried without changing the PC.
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <math.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdint.h>
#include <stdio.h>
#include <urlmon.h>
#include <wincred.h>
#include "version.h"

#define APP L"OpenXNode"
#define OPENVPN_URL L"https://swupdate.openvpn.org/community/releases/OpenVPN-2.7.10-I001-amd64.msi"
#define OPENVPN_SHA256 "77b20c83628280422ca04d8979ff61e5871592283231b258eec63afd1e8f3bc3"
#define UNINSTALL_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\OpenXNode"
#ifdef AT_TEST
#define ROOT_KEY HKEY_CURRENT_USER
#define PATH_KEY L"Software\\OpenXNodeTest"
#define WINDOW_CLASS L"OpenXNodeTest"
#else
#define ROOT_KEY HKEY_LOCAL_MACHINE
#define PATH_KEY L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment"
#define WINDOW_CLASS L"OpenXNode"
#endif

static const unsigned char app_exe[] = {
#embed "../dist/OpenXNode.exe"
};
static const unsigned char divert_dll[] = {
#embed "../dist/WinDivert.dll"
};
static const unsigned char divert_sys[] = {
#embed "../dist/WinDivert64.sys"
};
static const unsigned char divert_license[] = {
#embed "../dist/WinDivert-LICENSE.txt"
};
static const unsigned char xnode_exe[] = {
#embed "../dist/bin/xnode.exe"
};
// xnode.exe has a folder of its own, because that one can go on PATH: nobody wants "uninstall" there.
static const struct { const wchar_t *name; const unsigned char *data; DWORD size; } files[] = {
    { L"OpenXNode.exe", app_exe, sizeof app_exe },
    { L"bin\\xnode.exe", xnode_exe, sizeof xnode_exe },
    { L"WinDivert.dll", divert_dll, sizeof divert_dll },
    { L"WinDivert64.sys", divert_sys, sizeof divert_sys },
    { L"WinDivert-LICENSE.txt", divert_license, sizeof divert_license },
};
#define FILES (sizeof files / sizeof *files)

static wchar_t dir[MAX_PATH]; // where OpenXNode lives
static wchar_t problem[600];  // why it failed
static wchar_t remark[600];   // it worked, but
static int removing, removed, silent, forget_me, open_after, open_in_tray;
static int desktop_link = 1; // for an update: whether there is one now
static int on_path = 1;      // whether people can type "xnode" anywhere; for an update: whether they can now
static CRITICAL_SECTION told; // guards `doing`
static wchar_t doing[600] = L"Getting ready";
static volatile float progress; // 0 to 1

static int fail(const wchar_t *text) { swprintf(problem, 600, L"%ls", text); return 0; }
static void step(const wchar_t *text, float at) {
    EnterCriticalSection(&told);
    if (text) swprintf(doing, 600, L"%ls", text);
    LeaveCriticalSection(&told);
    progress = at;
}

// ---- places ----

static int folder(int id, const wchar_t *test_name, wchar_t *out) {
#ifdef AT_TEST
    wchar_t root[MAX_PATH];
    (void)id;
    if (!GetEnvironmentVariableW(L"AT_ROOT", root, MAX_PATH)) return 0;
    swprintf(out, MAX_PATH, L"%ls\\%ls", root, test_name);
    return SHCreateDirectoryExW(NULL, out, NULL) == 0 || GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES;
#else
    (void)test_name;
    return SHGetFolderPathW(NULL, id, NULL, 0, out) == S_OK;
#endif
}
static void in_dir(const wchar_t *name, wchar_t *out) { swprintf(out, MAX_PATH, L"%ls\\%ls", dir, name); }
static int exists(const wchar_t *path) { return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }
static int link_path(int on_desktop, wchar_t *out) {
    if (!folder(on_desktop ? CSIDL_DESKTOPDIRECTORY : CSIDL_COMMON_PROGRAMS, on_desktop ? L"Desktop" : L"StartMenu", out)) return 0;
    wcscat(out, L"\\OpenXNode.lnk");
    return 1;
}

// ---- programs ----

static int run_hidden(const wchar_t *system_exe, const wchar_t *args, DWORD ms, DWORD *code) {
    wchar_t sys[MAX_PATH], exe[MAX_PATH + 40], cmd[1400];
    GetSystemDirectoryW(sys, MAX_PATH);
    swprintf(exe, MAX_PATH + 40, L"%ls\\%ls", sys, system_exe);
    swprintf(cmd, 1400, L"\"%ls\" %ls", exe, args);
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, sys, &si, &pi)) return 0;
    if (ms) { WaitForSingleObject(pi.hProcess, ms); if (code) GetExitCodeProcess(pi.hProcess, code); }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
}

static HWND app_window(void) { return FindWindowW(WINDOW_CLASS, NULL); }
// Closes OpenXNode the normal way, so that it can disconnect its VPNs and remove their adapters.
static int close_app(void) {
    HWND w = app_window();
    if (!w) return 1;
    step(L"Closing OpenXNode and disconnecting its VPNs", 0.25f);
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid);
    PostMessageW(w, RegisterWindowMessageW(L"OpenXNode.quit"), 0, 0); // WM_CLOSE alone may only hide it in the tray
    PostMessageW(w, WM_CLOSE, 0, 0);
    if (!p) { Sleep(5000); return !app_window(); }
    int gone = WaitForSingleObject(p, 75000) == WAIT_OBJECT_0;
    CloseHandle(p);
    return gone;
}

// ---- files ----

static int same_as(const wchar_t *path, const unsigned char *data, DWORD size) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER n;
    DWORD got = 0;
    unsigned char *old = GetFileSizeEx(h, &n) && n.QuadPart == size ? malloc(size) : NULL;
    int same = old && ReadFile(h, old, size, &got, NULL) && got == size && !memcmp(old, data, size);
    free(old);
    CloseHandle(h);
    return same;
}
// Writes beside the old file and then swaps, so that a failure never leaves half a file.
static int put_file(const wchar_t *name, const unsigned char *data, DWORD size) {
    wchar_t path[MAX_PATH], fresh[MAX_PATH + 8], text[700];
    DWORD put = 0;
    in_dir(name, path);
    if (same_as(path, data, size)) return 1;
    swprintf(fresh, MAX_PATH + 8, L"%ls.new", path);
    HANDLE h = CreateFileW(fresh, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    int ok = h != INVALID_HANDLE_VALUE && WriteFile(h, data, size, &put, NULL) && put == size;
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    for (int i = 0; ok && i < 20; i++) { // antivirus or a driver on its way out may hold it for a moment
        if (MoveFileExW(fresh, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return 1;
        Sleep(300);
    }
    DWORD e = GetLastError();
    DeleteFileW(fresh);
    swprintf(text, 700, L"Couldn't write %ls (error %lu). Antivirus may be blocking it, or another program is using it.", path, e);
    return fail(text);
}
static int remove_file(const wchar_t *path) {
    for (int i = 0; i < 10; i++) {
        if (DeleteFileW(path) || !exists(path)) return 1;
        Sleep(300);
    }
    return MoveFileExW(path, NULL, MOVEFILE_DELAY_UNTIL_REBOOT); // still in use: Windows removes it at the next start
}

static int make_link(const wchar_t *at) {
    IShellLinkW *link;
    IPersistFile *file;
    wchar_t exe[MAX_PATH];
    int ok = 0;
    in_dir(L"OpenXNode.exe", exe);
    if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&link))) return 0;
    IShellLinkW_SetPath(link, exe);
    IShellLinkW_SetWorkingDirectory(link, dir);
    IShellLinkW_SetDescription(link, L"Choose which apps use which VPN");
    if (SUCCEEDED(IShellLinkW_QueryInterface(link, &IID_IPersistFile, (void **)&file))) {
        ok = SUCCEEDED(IPersistFile_Save(file, at, TRUE));
        IPersistFile_Release(file);
    }
    IShellLinkW_Release(link);
    return ok;
}

// ---- PATH ----

// Finds our folder in a PATH. Returns where it starts, with its length, or NULL.
static wchar_t *find_in(wchar_t *all, const wchar_t *ours, size_t *len) {
    for (wchar_t *at = all;; at++) {
        size_t n = wcscspn(at, L";"), k = n;
        if (k && at[k - 1] == L'\\') k--;
        if (k == wcslen(ours) && !_wcsnicmp(at, ours, k)) { *len = n; return at; }
        at += n;
        if (!*at) return NULL;
    }
}
// Adds xnode.exe's folder to PATH, or takes it out, and leaves everything else there exactly as it is.
// want -1: only look. Returns whether it is there afterwards, or -1 if PATH can't be read or written.
static int set_path(int want) {
    HKEY k;
    DWORD type = 0, size = 0;
    size_t len;
    int now = -1;
    wchar_t ours[MAX_PATH], *all = NULL, *at;
    in_dir(L"bin", ours);
    if (RegOpenKeyExW(ROOT_KEY, PATH_KEY, 0, want < 0 ? KEY_READ : KEY_READ | KEY_WRITE, &k)) return -1;
    if (!RegQueryValueExW(k, L"Path", NULL, &type, NULL, &size) && (type == REG_SZ || type == REG_EXPAND_SZ) && (all = calloc(1, size + sizeof ours + 8))
        && !RegQueryValueExW(k, L"Path", NULL, &type, (BYTE *)all, &size)) {
        at = find_in(all, ours, &len);
        now = at != NULL;
        if (want >= 0 && want != now) {
            size_t n = wcslen(all);
            if (want) swprintf(all + n, MAX_PATH + 2, L"%ls%ls", n && all[n - 1] != L';' ? L";" : L"", ours);
            else {
                if (at[len] == L';') len++; else if (at > all) { at--; len++; }
                memmove(at, at + len, (wcslen(at + len) + 1) * sizeof *at);
            }
            if (RegSetValueExW(k, L"Path", 0, type, (const BYTE *)all, (DWORD)(wcslen(all) + 1) * 2)) now = -1;
            else {
                now = want;
                SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"Environment", SMTO_ABORTIFHUNG, 1000, NULL); // for programs opened from now on
            }
        }
    }
    free(all);
    RegCloseKey(k);
    return now;
}

// ---- OpenVPN ----

#ifndef AT_TEST
static int openvpn_exe(wchar_t *out) {
    wchar_t pf[MAX_PATH];
    if (SHGetFolderPathW(NULL, CSIDL_PROGRAM_FILES, NULL, 0, pf)) return 0;
    swprintf(out, MAX_PATH, L"%ls\\OpenVPN\\bin\\openvpn.exe", pf);
    return exists(out);
}
static int tap_driver(void) {
    wchar_t sys[MAX_PATH], look[MAX_PATH + 60], file[2 * MAX_PATH + 60];
    WIN32_FIND_DATAW f;
    int found = 0;
    GetSystemDirectoryW(sys, MAX_PATH);
    swprintf(look, MAX_PATH + 60, L"%ls\\DriverStore\\FileRepository\\oemvista.inf_amd64_*", sys);
    HANDLE h = FindFirstFileW(look, &f);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        swprintf(file, 2 * MAX_PATH + 60, L"%ls\\DriverStore\\FileRepository\\%ls\\tap0901.sys", sys, f.cFileName);
        found = exists(file);
    } while (!found && FindNextFileW(h, &f));
    FindClose(h);
    return found;
}
#endif
// 0: ready. 1: missing. 2: an older version is there.
static int openvpn_needed(void) {
#ifdef AT_TEST
    return GetEnvironmentVariableW(L"AT_VPN", NULL, 0) ? 1 : 0;
#else
    wchar_t exe[MAX_PATH], tool[MAX_PATH];
    if (!openvpn_exe(exe)) return 1;
    DWORD junk, n = GetFileVersionInfoSizeW(exe, &junk);
    void *info = malloc(n + 1);
    VS_FIXEDFILEINFO *v = NULL;
    UINT len;
    int new_enough = info && n && GetFileVersionInfoW(exe, 0, n, info) && VerQueryValueW(info, L"\\", (void **)&v, &len) && v->dwFileVersionMS >= MAKELONG(7, 2);
    free(info);
    wcscpy(tool, exe);
    wcscpy(wcsrchr(tool, L'\\') + 1, L"tapctl.exe");
    return new_enough && exists(tool) && tap_driver() ? 0 : 2;
#endif
}

static int sha256_is(const wchar_t *path, const char *want) {
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    unsigned char buf[65536], sum[32];
    char hex[65] = "";
    DWORD got;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    if (!BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) && !BCryptCreateHash(alg, &hash, NULL, 0, NULL, 0, 0)) {
        while (ReadFile(h, buf, sizeof buf, &got, NULL) && got) BCryptHashData(hash, buf, got, 0);
        if (!BCryptFinishHash(hash, sum, 32, 0)) for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", sum[i]);
    }
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(h);
    return !strcmp(hex, want);
}
// OpenXNode is still installed if this fails: `remark` then says what to do.
static void add_openvpn(int needed) {
#ifdef AT_TEST
    (void)needed;
    (void)sha256_is;
    wcscpy(remark, L"OpenVPN could not be downloaded.\n\nOpenXNode needs OpenVPN 2.7. You can get it from openvpn.net/community.");
#else
    wchar_t msi[MAX_PATH], args[900];
    DWORD code = 1;
    // Only administrators can write in this folder, so nobody can swap the file after it is checked.
    in_dir(L"openvpn.msi", msi);
    step(L"Downloading OpenVPN from openvpn.net", 0.7f);
    if (URLDownloadToFileW(NULL, OPENVPN_URL, msi, 0, NULL) != S_OK) wcscpy(remark, L"OpenVPN could not be downloaded.");
    else if (!sha256_is(msi, OPENVPN_SHA256)) wcscpy(remark, L"The OpenVPN download was not the expected file, so it was not used.");
    else {
        step(L"Installing OpenVPN", 0.85f);
        // A new install gets only what OpenXNode needs. An older one is updated with the parts it already has.
        swprintf(args, 900, L"/i \"%ls\" /qn /norestart%ls", msi, needed == 1 ? L" ADDLOCAL=OpenVPN,Drivers,Drivers.TAPWindows6" : L"");
        if (!run_hidden(L"msiexec.exe", args, 600000, &code) || (code && code != 3010)) swprintf(remark, 600, L"OpenVPN could not be installed (error %lu).", code);
        else if (code == 3010) wcscpy(remark, L"Restart Windows once, to finish installing OpenVPN.");
    }
    DeleteFileW(msi);
    if (*remark && code != 3010) wcscat(remark, L"\n\nOpenXNode needs OpenVPN 2.7. You can get it from openvpn.net/community.");
#endif
}

// ---- installing ----

static void set_text(HKEY k, const wchar_t *name, const wchar_t *value) { RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)value, (DWORD)(wcslen(value) + 1) * 2); }
static void set_number(HKEY k, const wchar_t *name, DWORD v) { RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&v, sizeof v); }

static int install(void) {
    wchar_t me[MAX_PATH], path[MAX_PATH], text[MAX_PATH + 40];
    int vpn = openvpn_needed();
    if (!close_app()) return fail(L"OpenXNode is still closing. Wait a moment, then run Setup again.");
    step(L"Copying files", 0.5f);
    int made = SHCreateDirectoryExW(NULL, dir, NULL);
    if (made && made != ERROR_ALREADY_EXISTS && made != ERROR_FILE_EXISTS) return fail(L"Couldn't create the OpenXNode folder.");
    in_dir(L"bin", path);
    CreateDirectoryW(path, NULL);
    DWORD size = 0;
    for (size_t i = 0; i < FILES; i++) {
        if (!put_file(files[i].name, files[i].data, files[i].size)) return 0;
        size += files[i].size;
    }
    GetModuleFileNameW(NULL, me, MAX_PATH);
    in_dir(L"Uninstall.exe", path);
    if (_wcsicmp(me, path) && !CopyFileW(me, path, FALSE)) return fail(L"Couldn't write the uninstaller.");
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &a)) size += a.nFileSizeLow;

    if (vpn) add_openvpn(vpn);

    step(L"Adding shortcuts", 0.95f);
    if (!link_path(0, path) || !make_link(path)) return fail(L"Couldn't add OpenXNode to the Start menu.");
    if (link_path(1, path)) { if (desktop_link) make_link(path); else if (exists(path)) DeleteFileW(path); }

    if (set_path(on_path) != on_path && on_path) wcscpy(remark, L"Everything is installed, but xnode couldn't be added to PATH.");

    HKEY k;
    if (RegCreateKeyExW(ROOT_KEY, UNINSTALL_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL)) return fail(L"Couldn't add OpenXNode to Installed apps.");
    set_text(k, L"DisplayName", APP);
    set_text(k, L"DisplayVersion", VERSION);
    set_text(k, L"Publisher", APP);
    set_text(k, L"InstallLocation", dir);
    in_dir(L"OpenXNode.exe", path);
    set_text(k, L"DisplayIcon", path);
    in_dir(L"Uninstall.exe", path);
    swprintf(text, MAX_PATH + 40, L"\"%ls\"", path);
    set_text(k, L"UninstallString", text);
    wcscat(text, L" /S");
    set_text(k, L"QuietUninstallString", text);
    set_number(k, L"EstimatedSize", size / 1024);
    set_number(k, L"NoModify", 1);
    set_number(k, L"NoRepair", 1);
    RegCloseKey(k);
    return 1;
}

// ---- uninstalling ----

// The driver keeps its file open while it runs. Stop it only if it is the copy in our folder.
static void stop_driver(void) {
#ifndef AT_TEST
    SC_HANDLE m = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT), s = m ? OpenServiceW(m, L"WinDivert", SERVICE_QUERY_CONFIG | SERVICE_STOP) : NULL;
    union { QUERY_SERVICE_CONFIGW c; BYTE room[8192]; } q;
    DWORD n;
    SERVICE_STATUS st;
    if (s && QueryServiceConfigW(s, &q.c, sizeof q, &n) && q.c.lpBinaryPathName) {
        CharLowerW(q.c.lpBinaryPathName);
        wchar_t ours[MAX_PATH];
        wcscpy(ours, dir);
        CharLowerW(ours);
        if (wcsstr(q.c.lpBinaryPathName, ours)) ControlService(s, SERVICE_CONTROL_STOP, &st);
    }
    if (s) CloseServiceHandle(s);
    if (m) CloseServiceHandle(m);
#endif
}
static void forget_settings(void) {
    wchar_t at[MAX_PATH], path[MAX_PATH + 40];
    if (folder(CSIDL_APPDATA, L"AppData", at)) {
        static const wchar_t *names[] = { L"settings.txt", L"settings.txt.old", L"options.txt" };
        for (int i = 0; i < 3; i++) { swprintf(path, MAX_PATH + 40, L"%ls\\OpenXNode\\%ls", at, names[i]); DeleteFileW(path); }
        swprintf(path, MAX_PATH + 40, L"%ls\\OpenXNode", at);
        RemoveDirectoryW(path);
    }
#ifndef AT_TEST
    CREDENTIALW **all;
    DWORD n;
    if (CredEnumerateW(L"OpenXNode/*", 0, &n, &all)) {
        for (DWORD i = 0; i < n; i++) CredDeleteW(all[i]->TargetName, all[i]->Type, 0);
        CredFree(all);
    }
#endif
}

// The desktop shortcuts that open apps through a VPN: those that lead to our xnode.exe.
static void remove_app_links(void) {
    wchar_t at[MAX_PATH], look[MAX_PATH + 20], path[2 * MAX_PATH], to[MAX_PATH], ours[MAX_PATH];
    WIN32_FIND_DATAW f;
    if (!folder(CSIDL_DESKTOPDIRECTORY, L"Desktop", at)) return;
    in_dir(L"bin\\xnode.exe", ours);
    swprintf(look, MAX_PATH + 20, L"%ls\\* (VPN).lnk", at);
    HANDLE h = FindFirstFileW(look, &f);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        IShellLinkW *link;
        IPersistFile *file;
        swprintf(path, 2 * MAX_PATH, L"%ls\\%ls", at, f.cFileName);
        *to = 0;
        if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&link))) break;
        if (SUCCEEDED(IShellLinkW_QueryInterface(link, &IID_IPersistFile, (void **)&file))) {
            if (SUCCEEDED(IPersistFile_Load(file, path, STGM_READ))) IShellLinkW_GetPath(link, to, MAX_PATH, NULL, 0);
            IPersistFile_Release(file);
        }
        IShellLinkW_Release(link);
        if (!_wcsicmp(to, ours)) DeleteFileW(path);
    } while (FindNextFileW(h, &f));
    FindClose(h);
}

static int uninstall(void) {
    wchar_t path[MAX_PATH];
    if (!close_app()) return fail(L"OpenXNode is still closing. Wait a moment, then try again.");
    step(L"Removing files", 0.8f);
    stop_driver();
    remove_app_links();
    set_path(0);
    for (size_t i = 0; i < FILES; i++) {
        in_dir(files[i].name, path);
        if (!remove_file(path)) return fail(L"Some files couldn't be removed. Restart Windows, then try again.");
    }
    in_dir(L"bin", path);
    RemoveDirectoryW(path);
    in_dir(L"Update.exe", path); // a downloaded update that was not installed
    remove_file(path);
    in_dir(L"Update.exe.part", path);
    remove_file(path);
    for (int i = 0; i < 2; i++) if (link_path(i, path)) DeleteFileW(path);
#ifndef AT_TEST
    run_hidden(L"schtasks.exe", L"/Delete /F /TN OpenXNode", 10000, NULL); // "Start with Windows"
    run_hidden(L"schtasks.exe", L"/Delete /F /TN \"OpenXNode shortcuts\"", 10000, NULL);
    run_hidden(L"netsh.exe", L"advfirewall firewall delete rule name=\"OpenXNode relay\"", 10000, NULL); // only there after a crash
#endif
    if (forget_me) forget_settings();
    RegDeleteTreeW(ROOT_KEY, UNINSTALL_KEY);
    removed = 1;
    return 1;
}
// Even if the update failed: the old version still works, and says so.
static void open_app(void) {
    wchar_t exe[MAX_PATH];
    const wchar_t *args = open_in_tray ? L"--updated --tray" : L"--updated";
    in_dir(L"OpenXNode.exe", exe);
#ifdef AT_TEST
    wchar_t at[MAX_PATH];
    folder(0, L"AppData", at);
    wcscat(at, L"\\opened.txt");
    FILE *f = _wfopen(at, L"w"); // the real app would ask for administrator
    if (f) { fprintf(f, "%ls %ls", exe, args); fclose(f); }
#else
    ShellExecuteW(NULL, L"open", exe, args, dir, SW_SHOWNORMAL);
#endif
}
// A program can't delete itself, so as it exits it leaves that to a hidden command, which waits 2 seconds first.
// `rd` only removes an empty folder.
static void remove_self(void) {
    wchar_t path[MAX_PATH], args[1300];
    in_dir(L"Uninstall.exe", path);
    swprintf(args, 1300, L"/d /c ping -n 3 127.0.0.1 >nul & del /f /q \"%ls\" & rd \"%ls\"", path, dir);
    run_hidden(L"cmd.exe", args, 0, NULL);
}

// ---- the window, drawn with the app's own drawing code (native/window.c) ----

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
void wn_view(float, float, float);
void wn_box(float, float, float, float, float, uint32_t, uint32_t, float);
void wn_dot(float, float, float, uint32_t);
void wn_wire(const float *, size_t, uint32_t, float, float, float);
uint32_t wn_icon(float, float, float, const uint8_t *, size_t);
void wn_text(float, float, float, float, const uint8_t *, size_t, float, int32_t, uint32_t, uint32_t);
uint32_t wn_card(uint64_t, const uint8_t *, size_t, float, float, uint32_t);
void wn_card_end(void);
void wn_put(uint64_t, float, float, float, float, uint32_t, float);
void wn_cursor(uint32_t);

#define WIDE 520.0f
#define TALL 476.0f
#define CARD_Y 176.0f // the words and buttons start here
enum { BG = 0x111113, NODE = 0x1A1A1E, EDGE = 0x33333A, HOVER = 0x3A3A42, TEXT = 0xF0F0F2, MUTED = 0x9A9AA5, FAINT = 0x62626D, WIRE = 0x6A6A76, LIGHT = 0xECECEF, GREEN = 0x3FB56D, AMBER = 0xE0A23C, RED = 0xE5595B };
enum { ASKING, WORKING, DONE };

static struct {
    int page, shown;    // the page wanted, and the one on screen; they differ while it fades
    float alpha, bar, glow[4], phase, color[3];
    int hover;          // 0 nothing, 1 main button, 2 second button, 3 checkbox
    int update, vpn, open;
    volatile LONG done; // the work has ended: 1 well, 2 badly
} ui = { .alpha = 0 };

// The wire between the two tiles: 14 points that hang and swing, as on the canvas (src/rope.blood).
#define PTS 14
static float px[PTS], py[PTS], ox[PTS], oy[PTS];
static const float X1 = 194, X2 = 326, Y = 84;
static int awake = 1;
static void hang(float by) { awake = 1; for (int i = 1; i < PTS - 1; i++) oy[i] -= by; }
static float swing(void) {
    static float speed = 1;
    float link = 172.0f / (PTS - 1), fastest = 0, drag = speed < 0.35f ? 0.9f : 0.98f; // nearly still: stop, don't tremble
    for (int i = 0; i < PTS; i++) {
        float vx = (px[i] - ox[i]) * drag, vy = (py[i] - oy[i]) * drag;
        ox[i] = px[i]; oy[i] = py[i];
        px[i] += vx; py[i] += vy + 0.1f;
    }
    for (int k = 0; k < 14; k++) {
        px[0] = X1; py[0] = Y; px[PTS - 1] = X2; py[PTS - 1] = Y;
        for (int i = 0; i < PTS - 1; i++) {
            float dx = px[i + 1] - px[i], dy = py[i + 1] - py[i], d = sqrtf(dx * dx + dy * dy), pull = d > 0.001f ? (d - link) / d * 0.5f : 0;
            px[i] += dx * pull; py[i] += dy * pull; px[i + 1] -= dx * pull; py[i + 1] -= dy * pull;
        }
    }
    px[0] = X1; py[0] = Y; px[PTS - 1] = X2; py[PTS - 1] = Y;
    for (int i = 0; i < PTS; i++) fastest = max(fastest, fabsf(px[i] - ox[i]) + fabsf(py[i] - oy[i]));
    return speed = fastest;
}

static uint32_t mix(uint32_t a, uint32_t b, float t) {
    uint32_t out = 0;
    for (int s = 0; s <= 16; s += 8) { float p = (float)(a >> s & 255), q = (float)(b >> s & 255); out |= (uint32_t)(p + (q - p) * t + 0.5f) << s; }
    return out;
}
static void words(float x, float y, float w, float h, const wchar_t *t, float size, int weight, uint32_t color, uint32_t style) {
    char s[1800];
    int n = WideCharToMultiByte(CP_UTF8, 0, t, -1, s, sizeof s, NULL, NULL);
    wn_text(x, y, w, h, (const uint8_t *)s, n > 0 ? (size_t)n - 1 : 0, size, weight, color, style);
}
static void tile(float x, uint32_t edge) { wn_box(x, Y - 32, 64, 64, 16, NODE, edge, 1); }

static const wchar_t *main_label(void) {
    if (ui.shown == ASKING) return removing ? L"Remove" : ui.update ? L"Update" : L"Install";
    return !removing && ui.done == 1 ? L"Open OpenXNode" : L"Close";
}
static int has_second(void) { return ui.shown == ASKING || (ui.shown == DONE && !removing && ui.done == 1); }
static float buttons_y(void) { return 228; }
static float tick_y(int i) { return removing ? 164 : 146 + (float)i * 34; }

// Inside the card, whose top left corner is at 0, CARD_Y.
static int under(float x, float y) {
    y -= CARD_Y;
    if (ui.shown == WORKING || ui.page != ui.shown) return 0;
    if (y >= buttons_y() && y < buttons_y() + 40) {
        if (!has_second()) return x >= 160 && x < 360 ? 1 : 0;
        if (x >= 264 && x < 424) return 1;
        if (x >= 96 && x < 256) return 2;
    }
    if (ui.shown == ASKING && x >= 96 && x < 424) for (int i = 0; i < 2 - removing; i++) if (y >= tick_y(i) && y < tick_y(i) + 32) return 3 + i;
    return 0;
}

static void body(wchar_t *out) {
    wchar_t now[600];
    EnterCriticalSection(&told);
    wcscpy(now, doing);
    LeaveCriticalSection(&told);
    if (ui.shown == WORKING) { wcscpy(out, now); return; }
    if (ui.shown == DONE) {
        wcscpy(out, ui.done == 2 ? problem : removing ? L"OpenVPN is still installed. If nothing else uses it, you can remove it in Settings, under Installed apps."
            : *remark ? remark : L"You'll find it in the Start menu.");
        return;
    }
    swprintf(out, 1200, L"%ls%ls%ls", removing ? L"This removes the app and its shortcuts." : L"Choose which apps use which VPN.\nEverything else stays on your normal internet.",
        ui.vpn == 1 ? L"\n\nOpenVPN 2.7 (6 MB) will be added from openvpn.net." :
        ui.vpn == 2 ? L"\n\nOpenVPN will be updated to 2.7 (6 MB) from openvpn.net." : L"",
        ui.open ? L"\n\nOpenXNode is open. It will be closed, and its VPNs will disconnect." : L"");
}
static const wchar_t *title(void) {
    static wchar_t t[80];
    if (ui.shown == ASKING) swprintf(t, 80, removing ? L"Remove OpenXNode?" : ui.update ? L"Update OpenXNode to %ls" : L"Install OpenXNode", VERSION);
    else if (ui.shown == WORKING) wcscpy(t, removing ? L"Removing OpenXNode" : ui.update ? L"Updating OpenXNode" : L"Installing OpenXNode");
    else wcscpy(t, ui.done == 2 ? (removing ? L"OpenXNode couldn't be removed" : L"OpenXNode couldn't be installed") : removing ? L"OpenXNode is removed" : *remark ? L"One more thing to do" : L"OpenXNode is ready");
    return t;
}

static void button(float x, float w, const wchar_t *label, float glow, int main) {
    uint32_t fill = main ? mix(LIGHT, 0xFFFFFF, glow) : mix(0x1F1F23, HOVER, glow);
    wn_box(x, buttons_y(), w, 40, 10, fill, main ? fill : EDGE, 1);
    words(x + 6, buttons_y() - 1, w - 12, 40, label, 14, 600, main ? BG : TEXT, 1);
}
static void draw(void) {
    wchar_t text[1300];
    if (!wn_begin(BG)) return;
    uint32_t color = (uint32_t)ui.color[0] << 16 | (uint32_t)ui.color[1] << 8 | (uint32_t)ui.color[2], edge = mix(EDGE, color, color == WIRE ? 0 : 0.5f);

    float xy[PTS * 2];
    for (int i = 0; i < PTS; i++) { xy[i * 2] = px[i]; xy[i * 2 + 1] = py[i]; }
    wn_wire(xy, PTS * 2, mix(color, 0, 0.55f), 6, 0, 0);
    wn_wire(xy, PTS * 2, color, 3, 0, 0);
    if (ui.page == WORKING) wn_wire(xy, PTS * 2, 0xFFE2AE, 3, 9, ui.phase * 60);
    if (ui.page == DONE && ui.done == 1 && !removing && !*remark)
        for (int k = 0; k < 3; k++) {
            float t = fmodf(ui.phase * 0.35f + (float)k / 3, 1) * (PTS - 1);
            int i = min((int)t, PTS - 2);
            float x = px[i] + (px[i + 1] - px[i]) * (t - (float)i), y = py[i] + (py[i + 1] - py[i]) * (t - (float)i);
            wn_dot(x, y, 6, 0x5046E08A);
            wn_dot(x, y, 3, 0xDDFFE9);
        }
    // The app's logo on one side, taken from this program's own icon, and the VPN on the other.
    static char me[MAX_PATH * 3];
    if (!*me) { wchar_t exe[MAX_PATH]; GetModuleFileNameW(NULL, exe, MAX_PATH); WideCharToMultiByte(CP_UTF8, 0, exe, -1, me, sizeof me, NULL, NULL); }
    if (!wn_icon(X1 - 66, Y - 34, 68, (const uint8_t *)me, strlen(me))) tile(X1 - 64, edge);
    tile(X2, edge);
    const float arch[] = { X2 + 24, Y - 2, X2 + 24, Y - 10, X2 + 27, Y - 15, X2 + 32, Y - 17, X2 + 37, Y - 15, X2 + 40, Y - 10, X2 + 40, Y - 2 };
    wn_wire(arch, 14, TEXT, 3, 0, 0);
    wn_box(X2 + 19, Y - 3, 26, 20, 5, TEXT, 0, 0);
    wn_dot(X2 + 32, Y + 6, 3, NODE);
    for (int i = 0; i < 2; i++) { float x = i ? X2 : X1; wn_dot(x, Y, 7.5f, BG); wn_dot(x, Y, 5.6f, color); wn_dot(x, Y, 2.3f, BG); }

    body(text);
    char look[4200];
    int ticks[] = { removing ? forget_me : desktop_link, on_path };
    int n = snprintf(look, sizeof look, "%d %d %d %d %d %d %d %d %d|%ls", ui.shown, (int)ui.done, ticks[0], ticks[1], (int)(ui.glow[0] * 12), (int)(ui.glow[1] * 12), (int)(ui.glow[2] * 12), (int)(ui.glow[3] * 12), (int)(ui.bar * 640), text);
    if (n < 0) n = (int)strlen(look);
    if (wn_card(1, (const uint8_t *)look, (size_t)min(n, 4199), WIDE, TALL - CARD_Y, BG)) {
        words(20, 0, WIDE - 40, 36, title(), 23, 600, TEXT, 1);
        words(44, 44, WIDE - 88, 100, text, 13.5f, 400, MUTED, 3);
        if (ui.shown == ASKING) {
            const wchar_t *what[] = { removing ? L"Also delete my canvas and saved VPN sign-ins" : L"Put a shortcut on the desktop", L"Add xnode to PATH, to use it in any terminal" };
            for (int i = 0; i < 2 - removing; i++) {
                float left = 118, y = tick_y(i), glow = ui.glow[2 + i];
                wn_box(left, y + 7, 18, 18, 5, ticks[i] ? mix(LIGHT, 0xFFFFFF, glow) : mix(NODE, HOVER, glow), ticks[i] ? LIGHT : FAINT, 1);
                const float mark[] = { left + 5, y + 16.5f, left + 8, y + 19.5f, left + 13.5f, y + 12.5f };
                if (ticks[i]) wn_wire(mark, 6, BG, 2, 0, 0);
                words(left + 28, y + 2, 300, 28, what[i], 13, 400, mix(MUTED, TEXT, glow), 0);
            }
        }
        if (ui.shown == WORKING) {
            wn_box(110, 96, 300, 6, 3, 0x26262B, 0, 0);
            wn_box(110, 96, max(6, 300 * ui.bar), 6, 3, AMBER, 0, 0);
        } else if (has_second()) {
            button(264, 160, main_label(), ui.glow[0], 1);
            button(96, 160, ui.shown == ASKING ? L"Cancel" : L"Close", ui.glow[1], 0);
        } else button(160, 200, main_label(), ui.glow[0], 1);
        wn_card_end();
    }
    wn_put(1, 0, CARD_Y + (1 - ui.alpha) * (ui.page == ui.shown ? 10.0f : -6.0f), 0, ui.alpha, 0, 0);
    wn_end();
}

static DWORD WINAPI work(void *unused) {
    (void)unused;
    ULONGLONG began = GetTickCount64();
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    int ok = removing ? uninstall() : install();
    CoUninitialize();
    step(NULL, 1);
    if (GetTickCount64() - began < 1500) Sleep((DWORD)(1500 - (GetTickCount64() - began))); // long enough to see what happened
    InterlockedExchange(&ui.done, ok ? 1 : 2);
    return 0;
}

// Returns 1 when the window should close.
static int press(int what) {
    if (ui.page != ui.shown) return 0;
    if (what == 3) { if (removing) forget_me = !forget_me; else desktop_link = !desktop_link; return 0; }
    if (what == 4) { on_path = !on_path; return 0; }
    if (what == 2) return 1;
    if (what != 1) return 0;
    if (ui.shown == ASKING) {
        ui.page = WORKING;
        hang(2.5f);
        HANDLE t = CreateThread(NULL, 0, work, NULL, 0, NULL);
        if (t) CloseHandle(t);
        return 0;
    }
    if (!removing && ui.done == 1) {
        wchar_t exe[MAX_PATH];
        in_dir(L"OpenXNode.exe", exe);
        ShellExecuteW(NULL, L"open", exe, NULL, dir, SW_SHOWNORMAL);
    }
    return 1;
}

static int ask(void) {
    wchar_t exe[MAX_PATH];
    in_dir(L"OpenXNode.exe", exe);
    ui.update = exists(exe);
    ui.vpn = removing ? 0 : openvpn_needed();
    ui.open = app_window() != NULL;
    wchar_t tool[MAX_PATH];
    in_dir(L"bin\\xnode.exe", tool);
    if (ui.update && !exists(tool)) on_path = 1; // new since the installed version, so offer it
    const char *name = removing ? "Remove OpenXNode" : "OpenXNode Setup";
    if (!wn_open((const uint8_t *)name, strlen(name), (int)WIDE, (int)TALL)) return 1;
    int motion = wn_motion() != 0;
    for (int i = 0; i < PTS; i++) { px[i] = ox[i] = X1 + (X2 - X1) * (float)i / (PTS - 1); py[i] = oy[i] = Y; }
    if (!motion) for (int i = 0; i < 2000; i++) swing();
    ui.color[0] = WIRE >> 16; ui.color[1] = WIRE >> 8 & 255; ui.color[2] = WIRE & 255;
    draw();
    wn_show();
    double last = wn_now(), left = 0;
    int moving = 1;
    for (;;) {
        Event e;
        wn_next(&e, moving ? max(0, 16.6 - (wn_now() - last) * 1000) : 200);
        for (int k = 0; e.kind != EV_TICK && k < 64; k++, wn_next(&e, 0)) {
            moving = 1;
            if (e.kind == EV_CLOSE && ui.page != WORKING) { wn_hide(); return ui.done == 2; } // no leaving halfway
            if (e.kind == EV_MOVE) { ui.hover = under((float)e.x, (float)e.y); wn_cursor(ui.hover ? 1 : 0); }
            if (e.kind == EV_LEAVE) ui.hover = 0;
            int what = e.kind == EV_DOWN || e.kind == EV_DOUBLE ? under((float)e.x, (float)e.y) : 0;
            if (e.kind == EV_KEY && ui.page != WORKING) what = e.amount == VK_RETURN ? 1 : e.amount == VK_SPACE && ui.shown == ASKING ? 3 : e.amount == VK_ESCAPE ? 2 : 0;
            if (what && press(what)) { wn_hide(); return ui.done == 2; }
        }
        double now = wn_now();
        float dt = (float)min(now - last, 0.05), quick = motion ? 1 - expf(-14 * dt) : 1;
        last = now;
        int still = 1;
        if (ui.done && ui.page == WORKING) { ui.page = DONE; hang(3); }
        // The old words fade out, then the new ones fade in.
        float to = ui.page == ui.shown ? 1.0f : 0.0f;
        if (!motion) ui.alpha = to;
        else if (ui.alpha < to) ui.alpha = min(to, ui.alpha + dt * 6);
        else if (ui.alpha > to) ui.alpha = max(to, ui.alpha - dt * 9);
        if (ui.page != ui.shown && ui.alpha <= 0) { ui.shown = ui.page; ui.hover = 0; }
        if (ui.alpha < 1) still = 0;
        for (int i = 0; i < 4; i++) {
            float want = ui.hover == i + 1 ? 1.0f : 0.0f;
            if (fabsf(want - ui.glow[i]) > 0.01f) { ui.glow[i] += (want - ui.glow[i]) * quick; still = 0; } else ui.glow[i] = want;
        }
        uint32_t want = ui.page == ASKING ? WIRE : ui.page == WORKING ? AMBER : ui.done == 2 ? RED : removing ? WIRE : *remark ? AMBER : GREEN;
        for (int i = 0; i < 3; i++) {
            float c = (float)(want >> (16 - i * 8) & 255);
            if (fabsf(c - ui.color[i]) > 0.6f) { ui.color[i] += (c - ui.color[i]) * (motion ? 1 - expf(-6 * dt) : 1); still = 0; } else ui.color[i] = c;
        }
        if (ui.page == WORKING) { ui.bar += (progress - ui.bar) * (motion ? 1 - expf(-3.5f * dt) : 1); still = 0; }
        if (motion) {
            if (awake) {
                for (left += dt; left >= 1 / 120.0; left -= 1 / 120.0) awake = swing() > 0.03f;
                still = 0;
            }
            ui.phase += dt;
            if (ui.page == DONE && ui.done == 1 && !removing) still = 0;
        }
        int was = moving;
        moving = !still;
        if (moving || was) draw();
    }
}

int WINAPI wWinMain(HINSTANCE me, HINSTANCE unused, PWSTR line, int show) {
    (void)me;
    (void)unused;
    (void)show;
    (void)line;
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32); // never load a DLL that sits beside a downloaded Setup
    int count;
    wchar_t self[MAX_PATH], **arg = CommandLineToArgvW(GetCommandLineW(), &count);
    GetModuleFileNameW(NULL, self, MAX_PATH);
    const wchar_t *name = wcsrchr(self, L'\\');
    removing = name && !_wcsicmp(name, L"\\Uninstall.exe");
    for (int i = 1; arg && i < count; i++) {
        if (!_wcsicmp(arg[i], L"/S")) silent = 1;
        if (!_wcsicmp(arg[i], L"/uninstall")) removing = 1;
        if (!_wcsicmp(arg[i], L"/nodesktop")) desktop_link = 0;
        if (!_wcsicmp(arg[i], L"/nopath")) on_path = 0;
        if (!_wcsicmp(arg[i], L"/forget")) forget_me = 1;
        if (!_wcsicmp(arg[i], L"/open")) open_after = 1;
        if (!_wcsicmp(arg[i], L"/tray")) open_in_tray = 1;
    }
    if (!folder(CSIDL_PROGRAM_FILES, L"Programs", dir)) return 1;
    wcscat(dir, L"\\OpenXNode");
    wchar_t app[MAX_PATH], link[MAX_PATH];
    in_dir(L"OpenXNode.exe", app);
    if (exists(app) && link_path(1, link)) desktop_link = desktop_link && exists(link);
    if (exists(app)) on_path = on_path && set_path(-1) == 1;
    CreateMutexW(NULL, FALSE, L"Local\\OpenXNode.setup");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 1;
    int code;
    InitializeCriticalSection(&told);
    if (!silent) code = ask();
    else {
        CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
        code = (removing ? uninstall() : install()) ? 0 : 1;
        if (open_after && !removing) open_app();
    }
    if (removed) remove_self();
    return code;
}
