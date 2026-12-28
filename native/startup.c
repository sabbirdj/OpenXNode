// Starting the app without an administrator prompt, with scheduled tasks. One is "Start with Windows":
// Windows doesn't start programs that need administrator from its usual startup list. The other one never
// starts by itself: xnode.exe runs it when a shortcut needs the app.
//
// Only for a copy that Setup installed: from any other folder, another program could replace the file and
// be started as administrator.
#define COBJMACROS
#include "engine.h"
#include <sddl.h>
#include <taskschd.h>

static const wchar_t *const names[] = { L"OpenXNode", L"OpenXNode shortcuts" };

typedef struct { int which, want; HRESULT got; int found; } Job; // want: 0 remove, 1 add, 2 look, 3 only check the task's text, 4 run it

int user_sid(wchar_t out[200]) {
    BYTE room[300];
    DWORD n;
    HANDLE t;
    wchar_t *s = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return 0;
    if (GetTokenInformation(t, TokenUser, room, sizeof room, &n) && ConvertSidToStringSidW(((TOKEN_USER *)room)->User.Sid, &s)) {
        swprintf(out, 200, L"%ls", s);
        LocalFree(s);
    }
    CloseHandle(t);
    return s != NULL;
}
static HRESULT add(ITaskFolder *root, int which, int only_check) {
    wchar_t sid[200], home[MAX_PATH], start[300] = L"", rights[300], *xml = malloc(4000 * sizeof *xml);
    HRESULT r = E_FAIL;
    if (xml && user_sid(sid) && (update_home(home) || only_check)) {
        if (which == STARTUP) swprintf(start, 300, L"<Triggers><LogonTrigger><UserId>%ls</UserId></LogonTrigger></Triggers>", sid);
        // The user may run it without being an administrator at that moment, but not change it.
        swprintf(rights, 300, L"D:P(A;;FA;;;BA)(A;;FA;;;SY)(A;;GRGX;;;%ls)", sid);
        // Windows' defaults would skip it on battery, end it after 3 days and give it a low priority.
        swprintf(xml, 4000, L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">"
            L"<RegistrationInfo><Description>%ls</Description></RegistrationInfo>%ls"
            L"<Principals><Principal id=\"me\"><UserId>%ls</UserId><LogonType>InteractiveToken</LogonType><RunLevel>HighestAvailable</RunLevel></Principal></Principals>"
            L"<Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
            L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries><ExecutionTimeLimit>PT0S</ExecutionTimeLimit><Priority>5</Priority></Settings>"
            L"<Actions Context=\"me\"><Exec><Command>\"%ls\\OpenXNode.exe\"</Command><Arguments>%ls</Arguments></Exec></Actions></Task>",
            which == STARTUP ? L"Opens OpenXNode in the tray. Turn it off in OpenXNode's settings." : L"Lets shortcuts open apps through their VPN without an administrator prompt.",
            start, sid, home, which == STARTUP ? L"--tray" : L"--tray --once");
        BSTR text = SysAllocString(xml), name = SysAllocString(names[which]);
        IRegisteredTask *task = NULL;
        VARIANT none = { .vt = VT_EMPTY }, who = { .vt = VT_BSTR, .bstrVal = SysAllocString(rights) };
        r = ITaskFolder_RegisterTask(root, name, text, only_check ? TASK_VALIDATE_ONLY : TASK_CREATE_OR_UPDATE, none, none, TASK_LOGON_INTERACTIVE_TOKEN, who, &task);
        if (task) IRegisteredTask_Release(task);
        SysFreeString(who.bstrVal);
        SysFreeString(name);
        SysFreeString(text);
    }
    free(xml);
    return r;
}
static DWORD WINAPI work(void *arg) {
    Job *j = arg;
    ITaskService *service = NULL;
    ITaskFolder *root = NULL;
    IRegisteredTask *task = NULL;
    VARIANT none = { .vt = VT_EMPTY };
    BSTR top = SysAllocString(L"\\"), name = SysAllocString(names[j->which]);
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    j->got = CoCreateInstance(&CLSID_TaskScheduler, NULL, CLSCTX_INPROC_SERVER, &IID_ITaskService, (void **)&service);
    if (SUCCEEDED(j->got)) j->got = ITaskService_Connect(service, none, none, none, none);
    if (SUCCEEDED(j->got)) j->got = ITaskService_GetFolder(service, top, &root);
    if (SUCCEEDED(j->got)) {
        if (j->want == 0) j->got = ITaskFolder_DeleteTask(root, name, 0);
        if (j->want == 1 || j->want == 3) j->got = add(root, j->which, j->want == 3);
        VARIANT_BOOL on = VARIANT_FALSE;
        if (SUCCEEDED(ITaskFolder_GetTask(root, name, &task)) && SUCCEEDED(IRegisteredTask_get_Enabled(task, &on))) j->found = on != VARIANT_FALSE;
        if (j->want == 4) {
            IRunningTask *run = NULL;
            j->got = task ? IRegisteredTask_Run(task, none, &run) : E_FAIL;
            if (run) IRunningTask_Release(run);
        }
    }
    if (task) IRegisteredTask_Release(task);
    if (root) ITaskFolder_Release(root);
    if (service) ITaskService_Release(service);
    CoUninitialize();
    SysFreeString(top);
    SysFreeString(name);
    return 0;
}
HRESULT startup_job(int which, int want, int *found) {
    Job j = { which, want, E_FAIL, 0 };
    HANDLE t = CreateThread(NULL, 0, work, &j, 0, NULL); // a thread of its own, for its COM setup
    if (t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
    if (found) *found = j.found;
    return j.got;
}

// ---- called from Blood ----

// 0: off. 1: on. 2: not possible, because Setup did not install this copy.
uint32_t at_startup(void) {
    wchar_t home[MAX_PATH];
    int on = 0;
    if (!update_home(home)) return 2;
    startup_job(STARTUP, 2, &on);
    return on != 0;
}
// Returns what it is afterwards, as at_startup does.
uint32_t at_set_startup(uint32_t on) {
    wchar_t home[MAX_PATH];
    int now = 0;
    if (!update_home(home)) return 2;
    startup_job(STARTUP, on != 0, &now);
    return now != 0;
}
