// What the app and xnode.exe share: the name of the pipe between them, and making desktop shortcuts.
#define COBJMACROS
#include "engine.h"
#include <objbase.h>
#include <shlobj.h>

// Each signed-in user has an app of their own.
void pipe_name(wchar_t out[80]) {
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    swprintf(out, 80, L"\\\\.\\pipe\\OpenXNode.%lu", session);
}

// "C:\Opera\opera.exe" to "Opera".
void app_title(const wchar_t *exe, wchar_t *out, size_t cap) {
    const wchar_t *slash = wcsrchr(exe, L'\\');
    swprintf(out, cap, L"%.*ls", (int)cap - 1, slash ? slash + 1 : exe);
    wchar_t *dot = wcsrchr(out, L'.');
    if (dot) *dot = 0;
    CharUpperBuffW(out, 1);
}

typedef struct { const wchar_t *xnode, *exe; int ok; } Job;
static DWORD WINAPI make(void *arg) {
    Job *j = arg;
    wchar_t at[MAX_PATH], name[120], args[1100], text[200];
    IShellLinkW *link;
    IPersistFile *file;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (!SHGetFolderPathW(NULL, CSIDL_DESKTOPDIRECTORY, NULL, 0, at) && SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&link))) {
        app_title(j->exe, name, 100);
        size_t n = wcslen(at);
        swprintf(at + n, MAX_PATH - n, L"\\%ls (VPN).lnk", name);
        swprintf(args, 1100, L"\"%.1000ls\" /s", j->exe);
        swprintf(text, 200, L"Opens %ls through its VPN", name);
        IShellLinkW_SetPath(link, j->xnode);
        IShellLinkW_SetArguments(link, args);
        IShellLinkW_SetDescription(link, text);
        IShellLinkW_SetIconLocation(link, j->exe, 0);
        if (SUCCEEDED(IShellLinkW_QueryInterface(link, &IID_IPersistFile, (void **)&file))) {
            j->ok = SUCCEEDED(IPersistFile_Save(file, at, TRUE));
            IPersistFile_Release(file);
        }
        IShellLinkW_Release(link);
    }
    CoUninitialize();
    return 0;
}
// Puts "Opera (VPN)" on the desktop. Returns 0 if it couldn't.
int make_shortcut(const wchar_t *xnode, const wchar_t *exe) {
    Job j = { xnode, exe, 0 };
    if (GetFileAttributesW(xnode) == INVALID_FILE_ATTRIBUTES) return 0;
    HANDLE t = CreateThread(NULL, 0, make, &j, 0, NULL); // a thread of its own, for its COM setup
    if (t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
    return j.ok;
}
