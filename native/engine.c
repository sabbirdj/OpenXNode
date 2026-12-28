// What the window calls: start and stop VPNs, pick files, list apps, keep settings.
// Each running line of the canvas has a session with its own thread, OpenVPN process and network
// adapter. The window polls at_state and at_message.
#include "engine.h"
#include <commdlg.h>
#include <dwmapi.h>
#include <netioapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincred.h>

typedef struct {
    uint64_t id; // the canvas line
    int slot;
    volatile LONG state;
    char message[512];
    HANDLE thread, stop;
    char *config;
    size_t len;
    wchar_t *dir, *name; // the profile's folder and file name
    wchar_t adapter[32];
    DWORD ifindex;
    UINT32 addr;
    HANDLE log;
    char problem[400]; // the last one OpenVPN has printed
    char *queue[8];    // commands for OpenVPN, sent one at a time
    int queued, waiting;
    wchar_t cred[300];
    int cred_retry, cred_pending;
} Session;

static Session sessions[MAX_VPNS];
static SRWLOCK lock = SRWLOCK_INIT;     // messages, addresses and picked paths
static SRWLOCK adapters = SRWLOCK_INIT; // Windows sets up one network device at a time
static HANDLE vpn_job;

static void say(Session *s, int st, const char *text) {
    AcquireSRWLockExclusive(&lock);
    snprintf(s->message, sizeof s->message, "%s", text);
    ReleaseSRWLockExclusive(&lock);
    InterlockedExchange(&s->state, st);
}
static int stopping(Session *s, DWORD ms) { return WaitForSingleObject(s->stop, ms) == WAIT_OBJECT_0; }

static wchar_t *wide(const uint8_t *s, size_t n) {
    int w = n ? MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)n, NULL, 0) : 0;
    wchar_t *out = calloc((size_t)w + 1, sizeof *out);
    if (out && w) MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)n, out, w);
    return out;
}
static size_t narrow(const wchar_t *s, uint8_t *out, size_t cap) {
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
    if (n <= 1 || (size_t)n > cap) return 0;
    return (size_t)WideCharToMultiByte(CP_UTF8, 0, s, -1, (char *)out, n, NULL, NULL) - 1;
}

// ---- running programs ----

// Starts a hidden program that inherits only `in` and `out`.
static HANDLE spawn(const wchar_t *exe, wchar_t *cmd, HANDLE in, HANDLE out, DWORD *pid) {
    SIZE_T n = 0;
    HANDLE proc = NULL, pass[2] = { out, in };
    InitializeProcThreadAttributeList(NULL, 1, 0, &n);
    STARTUPINFOEXW si = { .StartupInfo = { .cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdInput = in, .hStdOutput = out, .hStdError = out } };
    PROCESS_INFORMATION pi;
    si.lpAttributeList = malloc(n);
    if (si.lpAttributeList && InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &n)) {
        UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, pass, (in ? 2 : 1) * sizeof *pass, NULL, NULL);
        if (CreateProcessW(exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, NULL, NULL, &si.StartupInfo, &pi)) {
            AssignProcessToJobObject(vpn_job, pi.hProcess); // if this app dies, it goes too
            ResumeThread(pi.hThread);
            CloseHandle(pi.hThread);
            proc = pi.hProcess;
            if (pid) *pid = pi.dwProcessId;
        }
        DeleteProcThreadAttributeList(si.lpAttributeList);
    }
    free(si.lpAttributeList);
    return proc;
}
static int make_pipe(HANDLE *r, HANDLE *w, int ours_is_read) {
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    return CreatePipe(r, w, &sa, 0) && SetHandleInformation(ours_is_read ? *r : *w, HANDLE_FLAG_INHERIT, 0);
}
// Runs a program to its end and collects what it prints. Returns its exit code, or -1.
static int run_tool(const wchar_t *exe, const wchar_t *args, char *out, size_t cap) {
    wchar_t cmd[700];
    HANDLE r, w;
    DWORD code = (DWORD)-1, got;
    size_t at = 0;
    if (!make_pipe(&r, &w, 1)) return -1;
    swprintf(cmd, 700, L"\"%ls\" %ls", exe, args);
    HANDLE p = spawn(exe, cmd, NULL, w, NULL);
    CloseHandle(w);
    char junk[512];
    while (p && ReadFile(r, at + 1 < cap ? out + at : junk, (DWORD)(at + 1 < cap ? cap - at - 1 : sizeof junk), &got, NULL) && got) if (at + 1 < cap) at += got;
    if (cap) out[at] = 0;
    CloseHandle(r);
    if (p) { WaitForSingleObject(p, 30000); GetExitCodeProcess(p, &code); CloseHandle(p); }
    return (int)code;
}

static int openvpn_tool(const wchar_t *name, wchar_t out[MAX_PATH + 40]) {
    wchar_t pf[MAX_PATH];
    if (SHGetFolderPathW(NULL, CSIDL_PROGRAM_FILES, NULL, 0, pf)) return 0;
    swprintf(out, MAX_PATH + 40, L"%ls\\OpenVPN\\bin\\%ls", pf, name);
    return GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES;
}

// ---- adapters: made for a session, and removed with it ----

#define ADAPTER L"OpenXNode "

static int make_adapter(Session *s, char *err, size_t cap) {
    wchar_t tool[MAX_PATH + 40], args[200];
    char out[600] = "";
    if (!openvpn_tool(L"tapctl.exe", tool)) { snprintf(err, cap, "OpenVPN 2.7 is not installed. Get it from openvpn.net/community, then try again."); return 0; }
    swprintf(s->adapter, 32, ADAPTER L"%d", s->slot + 1);
    AcquireSRWLockExclusive(&adapters);
    // The tap-windows6 kind works with every profile; OpenVPN's faster kind refuses older ciphers.
    swprintf(args, 200, L"create --name \"%ls\" --hwid root\\tap0901", s->adapter);
    int code = run_tool(tool, args, out, sizeof out);
    if (code) { // perhaps one was left behind
        wchar_t del[200];
        swprintf(del, 200, L"delete \"%ls\"", s->adapter);
        run_tool(tool, del, NULL, 0);
        code = run_tool(tool, args, out, sizeof out);
    }
    ReleaseSRWLockExclusive(&adapters);
    out[strcspn(out, "\r\n")] = 0;
    if (code) { snprintf(err, cap, "Could not create a VPN adapter (error %d). %.200s", code, out); return 0; }
    NET_LUID luid;
    NET_IFINDEX index = 0;
    for (int i = 0; i < 50 && !index; i++)
        if (ConvertInterfaceAliasToLuid(s->adapter, &luid) || ConvertInterfaceLuidToIndex(&luid, &index)) { index = 0; Sleep(100); }
    if (!index) { snprintf(err, cap, "Windows did not finish setting up the VPN adapter."); return 0; }
    s->ifindex = index;
    MIB_IPINTERFACE_ROW row;
    InitializeIpInterfaceEntry(&row);
    row.Family = AF_INET;
    row.InterfaceIndex = index;
    if (!GetIpInterfaceEntry(&row)) { // nothing else is on this link, so skip the wait for address conflicts
        row.DadTransmits = 0;
        row.SitePrefixLength = 0;
        SetIpInterfaceEntry(&row);
    }
    return 1;
}
static void drop_adapter(Session *s) {
    wchar_t tool[MAX_PATH + 40], args[200];
    if (!*s->adapter || !openvpn_tool(L"tapctl.exe", tool)) return;
    swprintf(args, 200, L"delete \"%ls\"", s->adapter);
    AcquireSRWLockExclusive(&adapters);
    run_tool(tool, args, NULL, 0);
    ReleaseSRWLockExclusive(&adapters);
    *s->adapter = 0;
    s->ifindex = 0;
}
// After a crash or power cut: removes the adapters named "OpenXNode <number>", and no others.
static DWORD WINAPI clean_main(void *unused) {
    (void)unused;
    AcquireSRWLockExclusive(&adapters);
    static char out[16384];
    wchar_t tool[MAX_PATH + 40], args[200];
    if (openvpn_tool(L"tapctl.exe", tool) && !run_tool(tool, L"list", out, sizeof out))
        for (char *line = out, *end; *line; line = end) { // {GUID} <tab> name <tab> kind
            end = line + strcspn(line, "\r\n");
            if (*end) *end++ = 0;
            char *name = strchr(line, '\t');
            if (*line != '{' || !name || strncmp(++name, "OpenXNode ", 10)) continue;
            size_t digits = strspn(name + 10, "0123456789");
            if (!digits || (name[10 + digits] && name[10 + digits] != '\t')) continue;
            swprintf(args, 200, L"delete %.38hs", line);
            run_tool(tool, args, NULL, 0);
        }
    ReleaseSRWLockExclusive(&adapters);
    return 0;
}

// ---- OpenVPN ----

// Finds "dhcp-option DNS 10.8.0.1" or "dns server 0 address 10.8.0.1" among the server's settings.
static void use_pushed_dns(Session *s, const char *line) {
    static const char *keys[] = { "dhcp-option DNS ", " address " };
    for (int i = 0; i < 2; i++)
        for (const char *p = line; (p = strstr(p, keys[i])); ) {
            char ip[16];
            UINT32 addr;
            p += strlen(keys[i]);
            size_t n = strspn(p, "0123456789.");
            if (n < 7 || n > 15) continue;
            memcpy(ip, p, n);
            ip[n] = 0;
            if (inet_pton(AF_INET, ip, &addr) == 1) { route_set_dns(s->slot, addr); return; }
        }
}

static DWORD WINAPI log_main(void *arg) {
    Session *s = arg;
    char *line = malloc(8192), c;
    size_t n = 0;
    DWORD got;
    while (line && ReadFile(s->log, &c, 1, &got, NULL) && got) {
        if (c != '\n') { if (c != '\r' && n < 8191) line[n++] = c; continue; }
        line[n] = 0;
        n = 0;
#ifdef AT_LOG
        FILE *copy = fopen(AT_LOG, "a");
        if (copy) { fprintf(copy, "[%d] %s\n", s->slot, line); fclose(copy); }
#endif
        if (strstr(line, "PUSH_REPLY")) use_pushed_dns(s, line);
        if (strstr(line, " Note:") || strstr(line, "WARNING") || strstr(line, "DEPRECATED")
            || strstr(line, "cannot be used in this context") /* the server settings we refuse */) continue;
        int bad = strstr(line, "Options warning") || strstr(line, "rror") || strstr(line, "annot") || strstr(line, "ailed") || strstr(line, "FATAL");
        if (bad && !strstr(line, "Use --help") && !strstr(line, "Exiting due to fatal")) {
            const char *text = line; // drop the "2026-12-27 12:00:00 " prefix
            if (strlen(line) > 20 && line[4] == '-' && line[13] == ':') text = line + 20;
            AcquireSRWLockExclusive(&lock);
            snprintf(s->problem, sizeof s->problem, "%s", text);
            ReleaseSRWLockExclusive(&lock);
        }
    }
    free(line);
    return 0;
}

static HANDLE spawn_openvpn(Session *s, UINT16 port, DWORD *pid, HANDLE *log_thread, char *err, size_t cap) {
    wchar_t exe[MAX_PATH + 40], *cmd = NULL;
    HANDLE in_r = NULL, in_w = NULL, out_r = NULL, out_w = NULL, proc = NULL;
    if (!openvpn_tool(L"openvpn.exe", exe)) { snprintf(err, cap, "OpenVPN is not installed. Get it from openvpn.net/community, then try again."); return NULL; }
    size_t dl = wcslen(s->dir), room = dl + 1500;
    const wchar_t *slash = dl && s->dir[dl - 1] == L'\\' ? L"\\" : L""; // keeps "C:\" from escaping the quote
    if (!(cmd = calloc(room, sizeof *cmd))) return NULL;
    // The profile comes in on stdin. Later options win over it: use this session's adapter, ignore the
    // server's routes and DNS, run no scripts, and add one low-priority route that only sockets on the
    // VPN adapter will use.
    swprintf(cmd, room, L"\"%ls\" --cd \"%ls%ls\" --config stdin --dev tun --dev-node \"%ls\" --disable-dco --ip-win32 netsh --route-nopull"
        L" --pull-filter ignore redirect-gateway --pull-filter ignore block-outside-dns --pull-filter ignore ifconfig-ipv6 --pull-filter ignore route-ipv6"
        L" --route 0.0.0.0 0.0.0.0 vpn_gateway 9000 --script-security 1 --auth-retry none --verb 3"
        L" --management 127.0.0.1 %u --management-client --management-query-passwords", exe, s->dir, slash, s->adapter, port);
    if (make_pipe(&in_r, &in_w, 0) && make_pipe(&out_r, &out_w, 1)) proc = spawn(exe, cmd, in_r, out_w, pid);
    DWORD e = GetLastError();
    if (in_r) CloseHandle(in_r);
    if (out_w) CloseHandle(out_w);
    if (proc) {
        s->problem[0] = 0;
        s->log = out_r;
        *log_thread = CreateThread(NULL, 0, log_main, s, 0, NULL);
        for (size_t at = 0; at < s->len;) {
            DWORD put = 0;
            if (!WriteFile(in_w, s->config + at, (DWORD)(s->len - at), &put, NULL) || !put) break;
            at += put;
        }
    } else {
        if (out_r) CloseHandle(out_r);
        snprintf(err, cap, "OpenVPN could not start (error %lu).", e);
    }
    if (in_w) CloseHandle(in_w);
    free(cmd);
    return proc;
}

// OpenVPN can lose commands that arrive together, so send one at a time and wait for its reply.
static void send_next(Session *s, SOCKET sock) {
    if (s->waiting || !s->queued) return;
    char *text = s->queue[0];
    send(sock, text, (int)strlen(text), 0);
    SecureZeroMemory(text, strlen(text));
    free(text);
    memmove(s->queue, s->queue + 1, (size_t)--s->queued * sizeof *s->queue);
    s->waiting = 1;
}
static void tell(Session *s, SOCKET sock, const char *text) {
    char *copy = s->queued < 8 ? _strdup(text) : NULL;
    if (copy) s->queue[s->queued++] = copy;
    send_next(s, sock);
}
static void forget_queue(Session *s) {
    while (s->queued) { char *t = s->queue[--s->queued]; SecureZeroMemory(t, strlen(t)); free(t); }
    s->waiting = 0;
}

// Sends: <what> "<realm>" "<value>", with the value quoted the way OpenVPN reads it.
static void tell_secret(Session *s, SOCKET sock, const char *what, const char *realm, const wchar_t *value) {
    char raw[1600], out[3400];
    int n = WideCharToMultiByte(CP_UTF8, 0, value, -1, raw, sizeof raw, NULL, NULL);
    int at = snprintf(out, sizeof out, "%s \"%s\" \"", what, realm);
    for (int i = 0; i < n - 1; i++) {
        if (raw[i] == '"' || raw[i] == '\\') out[at++] = '\\';
        out[at++] = raw[i];
    }
    snprintf(out + at, sizeof out - (size_t)at, "\"\n");
    tell(s, sock, out);
    SecureZeroMemory(raw, sizeof raw);
    SecureZeroMemory(out, sizeof out);
}

// Windows' own sign-in box. It can remember the sign-in in Credential Manager, once it has worked.
static int ask_sign_in(Session *s, SOCKET sock, const char *realm, int password_only) {
    wchar_t user[CREDUI_MAX_USERNAME_LENGTH + 1] = L"", pass[CREDUI_MAX_PASSWORD_LENGTH + 1] = L"", text[400];
    BOOL save = FALSE;
    swprintf(s->cred, 300, L"OpenXNode/%.200ls%ls", s->name, password_only ? L"/key" : L"");
    swprintf(text, 400, password_only ? L"Password for the private key in %.200ls" : L"VPN sign-in for %.200ls", s->name);
    if (password_only) wcscpy(user, L"private key");
    CREDUI_INFOW ui = { .cbSize = sizeof ui, .pszCaptionText = L"OpenXNode", .pszMessageText = text };
    DWORD flags = CREDUI_FLAGS_GENERIC_CREDENTIALS | CREDUI_FLAGS_SHOW_SAVE_CHECK_BOX | CREDUI_FLAGS_EXPECT_CONFIRMATION
                | (s->cred_retry ? CREDUI_FLAGS_ALWAYS_SHOW_UI | CREDUI_FLAGS_INCORRECT_PASSWORD : 0) | (password_only ? CREDUI_FLAGS_KEEP_USERNAME : 0);
    DWORD r = CredUIPromptForCredentialsW(&ui, s->cred, NULL, 0, user, CREDUI_MAX_USERNAME_LENGTH + 1, pass, CREDUI_MAX_PASSWORD_LENGTH + 1, &save, flags);
    if (r == NO_ERROR) {
        s->cred_pending = 1;
        if (!password_only) tell_secret(s, sock, "username", realm, user);
        tell_secret(s, sock, "password", realm, pass);
    }
    SecureZeroMemory(pass, sizeof pass);
    return r == NO_ERROR;
}
static void sign_in_result(Session *s, int ok) {
    if (s->cred_pending) CredUIConfirmCredentialsW(s->cred, ok);
    s->cred_pending = 0;
    s->cred_retry = !ok;
}

static void forget_lookups(void) {
    wchar_t exe[MAX_PATH + 20];
    UINT n = GetSystemDirectoryW(exe, MAX_PATH);
    if (!n) return;
    wcscpy(exe + n, L"\\ipconfig.exe");
    run_tool(exe, L"/flushdns", NULL, 0);
}

// Windows allows an address on one adapter only.
static int address_taken(Session *s, UINT32 addr) {
    int taken = 0;
    AcquireSRWLockExclusive(&lock);
    for (int i = 0; i < MAX_VPNS; i++) if (&sessions[i] != s && sessions[i].addr == addr) taken = 1;
    if (!taken) s->addr = addr;
    ReleaseSRWLockExclusive(&lock);
    return taken;
}
static int address_ready(Session *s, UINT32 addr) {
    MIB_UNICASTIPADDRESS_ROW row;
    InitializeUnicastIpAddressEntry(&row);
    row.InterfaceIndex = s->ifindex;
    row.Address.Ipv4 = (struct sockaddr_in){ .sin_family = AF_INET, .sin_addr.s_addr = addr };
    return !GetUnicastIpAddressEntry(&row) && row.DadState == IpDadStatePreferred;
}

// On failure, `why` says which step.
static int connected(Session *s, UINT32 addr, char *why, size_t cap) {
    snprintf(why, cap, "no address");
    int ok = 0;
    for (int i = 0; i < 80 && !(ok = address_ready(s, addr)) && !stopping(s, 0); i++) Sleep(100);
    if (!ok) return 0;
    SOCKADDR_INET to = { .Ipv4 = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(0x08080808) } }, from;
    MIB_IPFORWARD_ROW2 row;
    DWORD r = 1;
    for (int i = 0; i < 50 && r; i++) {
        if (!(r = GetBestRoute2(NULL, s->ifindex, NULL, &to, 0, &row, &from))) break;
        if (i == 20) { // the server gave no usable gateway: send straight into the adapter instead
            InitializeIpForwardEntry(&row);
            row.InterfaceIndex = s->ifindex;
            row.DestinationPrefix.Prefix.si_family = row.NextHop.si_family = AF_INET;
            row.Metric = 9000;
            row.Protocol = MIB_IPPROTO_NETMGMT;
            CreateIpForwardEntry2(&row); // goes away with the adapter
        }
        Sleep(100);
    }
    snprintf(why, cap, "no route, error %lu", r);
    if (r) return 0;
    route_set_vpn(s->slot, addr, s->ifindex);
    return 1;
}

// One line from OpenVPN. Returns 0 when the session cannot go on.
static int on_line(Session *s, SOCKET sock, char *line, int *was_on, char *err, size_t cap) {
    if (!strncmp(line, "SUCCESS:", 8) || !strncmp(line, "ERROR:", 6)) {
        s->waiting = 0;
        send_next(s, sock);
    } else if (!strncmp(line, ">PASSWORD:", 10)) {
        char *realm = strchr(line, '\''), *end = realm ? strchr(realm + 1, '\'') : NULL;
        if (!end) return 1;
        *end = 0;
        realm++;
        if (strstr(line, "Verification Failed")) {
            sign_in_result(s, 0);
            snprintf(err, cap, "The VPN server rejected the username or password.");
            return 0;
        }
        if (!ask_sign_in(s, sock, realm, !strstr(end + 1, "username"))) { snprintf(err, cap, "Sign-in was cancelled."); return 0; }
    } else if (!strncmp(line, ">FATAL:", 7)) {
        snprintf(err, cap, "OpenVPN: %.300s", line + 7);
        return 0;
    } else if (!strncmp(line, ">STATE:", 7)) { // time, state, detail, VPN address, ...
        char *f[8] = { 0 }, *p = line + 7;
        int n = 0;
        UINT32 addr = 0;
        while (n < 8 && p) { f[n++] = p; if ((p = strchr(p, ','))) *p++ = 0; }
        if (n < 2) return 1;
        if (n > 3) inet_pton(AF_INET, f[3], &addr);
        if (addr && (!strcmp(f[1], "ASSIGN_IP") || !strcmp(f[1], "CONNECTED")) && address_taken(s, addr)) {
            snprintf(err, cap, "This server gave the address %.40s, which another line is using. Connect again to get a different one.", f[3]);
            return 0;
        }
        if (!strcmp(f[1], "CONNECTED")) {
            char why[80], text[160];
            sign_in_result(s, 1);
            if (!connected(s, addr, why, sizeof why)) { snprintf(err, cap, "The VPN connected, but Windows did not set up its adapter (%s).", why); return 0; }
            *was_on = 1;
            forget_lookups(); // answers from before may name servers that suit the normal connection
            snprintf(text, sizeof text, "VPN address %.40s%s", f[3], dns_watching() ? "" : ". Site lookups still use your normal connection");
            say(s, ST_ON, text);
        } else if (!strcmp(f[1], "RECONNECTING") || !strcmp(f[1], "EXITING")) {
            route_set_vpn(s->slot, 0, 0);
            if (*was_on && f[1][0] == 'R') say(s, ST_RECONNECTING, "Connection lost. Its apps are paused until it is back.");
        } else if (!*was_on) {
            static const char *names[][2] = { { "WAIT", "Waiting for the server" }, { "AUTH", "Signing in" }, { "GET_CONFIG", "Getting settings" }, { "ASSIGN_IP", "Setting up the adapter" }, { "RESOLVE", "Finding the server" }, { "TCP_CONNECT", "Reaching the server" } };
            for (size_t i = 0; i < sizeof names / sizeof *names; i++) if (!strcmp(f[1], names[i][0])) say(s, ST_CONNECTING, names[i][1]);
        }
    }
    return 1;
}

static int readable(SOCKET s, int ms) { WSAPOLLFD p = { .fd = s, .events = POLLIN }; return WSAPoll(&p, 1, ms) > 0; }

static void run_vpn(Session *s, int *was_on, char *err, size_t cap) {
    struct sockaddr_in me = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) }, peer;
    int n = sizeof me, ok = 1;
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP), sock = INVALID_SOCKET;
    DWORD pid = 0;
    HANDLE proc = NULL, log_thread = NULL;
    if (ls == INVALID_SOCKET || bind(ls, (struct sockaddr *)&me, sizeof me) || listen(ls, 1) || getsockname(ls, (struct sockaddr *)&me, &n))
        snprintf(err, cap, "Could not open a local control connection.");
    else proc = spawn_openvpn(s, ntohs(me.sin_port), &pid, &log_thread, err, cap);
    if (proc) {
        match_set_vpn_pid(s->slot, pid);
        ULONGLONG end = GetTickCount64() + 20000;
        while (sock == INVALID_SOCKET && GetTickCount64() < end && !stopping(s, 0) && WaitForSingleObject(proc, 0) == WAIT_TIMEOUT) {
            if (!readable(ls, 200)) continue;
            n = sizeof peer;
            sock = accept(ls, (struct sockaddr *)&peer, &n);
            // Only this session's OpenVPN may control it.
            if (sock != INVALID_SOCKET && match_tcp_pid(AF_INET, ntohs(peer.sin_port), htonl(INADDR_LOOPBACK), ntohs(me.sin_port)) != pid) { closesocket(sock); sock = INVALID_SOCKET; }
        }
        if (sock != INVALID_SOCKET) {
            char line[4096];
            int at = 0;
            tell(s, sock, "state on\n"); // its earlier states are only progress text, so missing them is fine
            while (ok && !stopping(s, 0)) {
                if (!readable(sock, 200)) { if (WaitForSingleObject(proc, 0) != WAIT_TIMEOUT) break; continue; }
                char chunk[2048];
                int got = recv(sock, chunk, sizeof chunk, 0);
                if (got <= 0) break;
                for (int i = 0; i < got && ok; i++) {
                    if (chunk[i] == '\n') {
                        line[at] = 0;
                        ok = on_line(s, sock, line, was_on, err, cap);
                        at = 0;
                    } else if (chunk[i] != '\r' && at < (int)sizeof line - 1) line[at++] = chunk[i];
                }
            }
            route_set_vpn(s->slot, 0, 0);
            forget_queue(s);
            tell(s, sock, "signal SIGTERM\n");
            forget_queue(s);
        }
        if (WaitForSingleObject(proc, 6000) == WAIT_TIMEOUT) { TerminateProcess(proc, 1); WaitForSingleObject(proc, 3000); }
        if (log_thread) { WaitForSingleObject(log_thread, 3000); CloseHandle(log_thread); }
        CloseHandle(s->log);
        CloseHandle(proc);
        if (!*err) snprintf(err, cap, *s->problem ? "OpenVPN stopped: %.300s." : "OpenVPN stopped unexpectedly.", s->problem);
        match_set_vpn_pid(s->slot, 0);
    }
    if (sock != INVALID_SOCKET) closesocket(sock);
    if (ls != INVALID_SOCKET) closesocket(ls);
}

static DWORD WINAPI session_main(void *arg) {
    Session *s = arg;
    char err[480] = "";
    int was_on = 0;
    if (!route_join(s->slot, err, sizeof err)) { // its apps are blocked from here until the VPN is up
        say(s, ST_CONNECTING, "Making an adapter");
        if (make_adapter(s, err, sizeof err) && !stopping(s, 0)) run_vpn(s, &was_on, err, sizeof err);
        AcquireSRWLockExclusive(&lock);
        s->addr = 0;
        ReleaseSRWLockExclusive(&lock);
        if (was_on && !stopping(s, 0)) { // keep its apps blocked rather than letting them slip onto the normal connection
            char text[512];
            snprintf(text, sizeof text, "%s Its apps stay blocked until you turn it off.", err);
            say(s, ST_LOST, text);
            stopping(s, INFINITE);
        }
        match_set_apps(s->slot, NULL);
        route_leave(s->slot);
        drop_adapter(s);
    }
    match_set_apps(s->slot, NULL);
    match_free_table();
    SecureZeroMemory(s->config, s->len);
    free(s->config); free(s->dir); free(s->name);
    s->config = NULL; s->dir = s->name = NULL;
    if (stopping(s, 0)) say(s, ST_OFF, ""); else say(s, ST_ERROR, err);
    return 0;
}

// ---- called from Blood ----

static int alive(const Session *s) { return s->thread && WaitForSingleObject(s->thread, 0) == WAIT_TIMEOUT; }
static Session *find(uint64_t id) {
    for (int i = 0; i < MAX_VPNS; i++) if (sessions[i].id == id) return &sessions[i];
    return NULL;
}

// 0: started. 1: this line is still closing. 2: too many are running.
int32_t at_start(uint64_t id, const uint8_t *config, size_t config_len, const uint8_t *path, size_t path_len, const uint8_t *apps, size_t apps_len) {
    Session *s = find(id);
    if (s && alive(s)) return 1;
    for (int pass = 0; pass < 2 && !s; pass++) // prefer a slot with no message left to show
        for (int i = 0; i < MAX_VPNS && !s; i++) if (!alive(&sessions[i]) && (pass || sessions[i].state != ST_ERROR)) s = &sessions[i];
    if (!s) return 2;
    if (!vpn_job) {
        WSADATA w;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = { .BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE };
        WSAStartup(MAKEWORD(2, 2), &w);
        vpn_job = CreateJobObjectW(NULL, NULL);
        SetInformationJobObject(vpn_job, JobObjectExtendedLimitInformation, &li, sizeof li);
    }
    if (s->thread) { CloseHandle(s->thread); s->thread = NULL; }
    if (s->id != id) s->cred_retry = 0;
    s->id = id;
    s->slot = (int)(s - sessions);
    s->cred_pending = 0;
    if (!s->stop) s->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    ResetEvent(s->stop);
    s->dir = wide(path, path_len);
    wchar_t *slash = s->dir ? wcsrchr(s->dir, L'\\') : NULL;
    s->name = _wcsdup(slash ? slash + 1 : L"profile");
    if (slash) slash[slash == s->dir + 2] = 0; // keep the slash in "C:\"
    s->config = malloc(config_len + 1);
    if (!s->dir || !s->name || !s->config) return 2;
    memcpy(s->config, config, config_len);
    s->len = config_len;
    wchar_t *list = wide(apps, apps_len);
    match_set_apps(s->slot, list);
    free(list);
    say(s, ST_CONNECTING, "Starting");
    s->thread = CreateThread(NULL, 0, session_main, s, 0, NULL);
    return s->thread ? 0 : 2;
}

void at_stop(uint64_t id) {
    Session *s = find(id);
    if (!s || !alive(s)) return;
    say(s, ST_STOPPING, "Disconnecting");
    SetEvent(s->stop);
}
// Called as the window closes: finish undoing everything first.
void at_quit(void) {
    for (int i = 0; i < MAX_VPNS; i++) if (alive(&sessions[i])) SetEvent(sessions[i].stop);
    for (int i = 0; i < MAX_VPNS; i++) if (sessions[i].thread) WaitForSingleObject(sessions[i].thread, 60000);
}
void at_set_apps(uint64_t id, const uint8_t *apps, size_t n) {
    Session *s = find(id);
    if (!s || !alive(s)) return;
    wchar_t *w = wide(apps, n);
    match_set_apps(s->slot, w);
    free(w);
    route_recheck();
}

uint32_t at_state(uint64_t id) { Session *s = find(id); return s ? (uint32_t)s->state : ST_OFF; }
uint64_t at_message(uint64_t id, uint8_t *out, size_t cap) {
    Session *s = find(id);
    if (!s) return 0;
    AcquireSRWLockShared(&lock);
    size_t n = strnlen(s->message, sizeof s->message);
    if (n > cap) n = cap;
    memcpy(out, s->message, n);
    ReleaseSRWLockShared(&lock);
    return n;
}
uint64_t at_count(uint64_t id, uint32_t which) {
    UINT64 v[3];
    Session *s = find(id);
    if (!s || which > 2) return 0;
    route_counts(s->slot, &v[0], &v[1], &v[2]);
    return v[which];
}

static struct { volatile LONG busy; wchar_t *path; } picks[2];
// Windows keeps a lot loaded after showing a file picker, so a second copy of this program shows it
// ("--pick0" or "--pick1"), prints the choice and exits.
static void show_picker(int kind) {
    static wchar_t buf[2048];
    uint8_t text[6200];
    DWORD put;
    OPENFILENAMEW o = { .lStructSize = sizeof o, .lpstrFile = buf, .nMaxFile = 2048,
        .lpstrFilter = kind ? L"Programs (*.exe)\0*.exe\0" : L"OpenVPN profiles (*.ovpn;*.conf)\0*.ovpn;*.conf\0All files\0*.*\0",
        .lpstrTitle = kind ? L"Choose an app" : L"Choose an OpenVPN profile",
        .Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY };
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (GetOpenFileNameW(&o)) WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, (DWORD)narrow(buf, text, sizeof text), &put, NULL);
}
static DWORD WINAPI pick_main(void *arg) {
    int kind = (int)(intptr_t)arg;
    wchar_t exe[MAX_PATH], cmd[MAX_PATH + 20];
    uint8_t text[6200];
    DWORD at = 0, got = 0;
    HANDLE r, w;
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    swprintf(cmd, MAX_PATH + 20, L"\"%ls\" --pick%d", exe, kind);
    if (CreatePipe(&r, &w, &sa, 0)) {
        SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW si = { .cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdOutput = w };
        PROCESS_INFORMATION pi;
        BOOL ok = CreateProcessW(exe, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
        CloseHandle(w);
        if (ok) {
            AllowSetForegroundWindow(pi.dwProcessId);
            while (at < sizeof text && ReadFile(r, text + at, sizeof text - at, &got, NULL) && got) at += got;
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        CloseHandle(r);
    }
    if (at) {
        AcquireSRWLockExclusive(&lock);
        free(picks[kind].path);
        picks[kind].path = wide(text, at);
        ReleaseSRWLockExclusive(&lock);
    }
    InterlockedExchange(&picks[kind].busy, 0);
    return 0;
}
void at_pick(uint32_t kind) {
    if (kind > 1 || InterlockedExchange(&picks[kind].busy, 1)) return;
    HANDLE h = CreateThread(NULL, 0, pick_main, (void *)(intptr_t)kind, 0, NULL);
    if (h) CloseHandle(h); else picks[kind].busy = 0;
}
// The chosen path, once. 0 bytes means nothing new.
uint64_t at_picked(uint32_t kind, uint8_t *out, size_t cap) {
    if (kind > 1) return 0;
    size_t n = 0;
    AcquireSRWLockExclusive(&lock);
    if (picks[kind].path) { n = narrow(picks[kind].path, out, cap); free(picks[kind].path); picks[kind].path = NULL; }
    ReleaseSRWLockExclusive(&lock);
    return n;
}

typedef struct { wchar_t (*path)[1024]; int n; } Found;
static BOOL CALLBACK on_window(HWND w, LPARAM arg) {
    Found *f = (Found *)arg;
    DWORD pid = 0, cap = 1024, cloaked = 0;
    if (f->n >= 60 || !IsWindowVisible(w) || GetWindow(w, GW_OWNER) || !GetWindowTextLengthW(w)) return TRUE;
    DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
    GetWindowThreadProcessId(w, &pid);
    if (cloaked || pid == GetCurrentProcessId()) return TRUE;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return TRUE;
    wchar_t *p = f->path[f->n];
    int ok = QueryFullProcessImageNameW(h, 0, p, &cap);
    CloseHandle(h);
    const wchar_t *base = ok ? wcsrchr(p, L'\\') : NULL;
    if (!base || !_wcsicmp(base, L"\\explorer.exe") || !_wcsicmp(base, L"\\ApplicationFrameHost.exe")) return TRUE;
    for (int i = 0; i < f->n; i++) if (match_same_app(f->path[i], p)) return TRUE;
    f->n++;
    return TRUE;
}
// Programs with a window open, one path per line.
uint64_t at_running(uint8_t *out, size_t cap) {
    Found f = { calloc(61, sizeof *f.path), 0 };
    size_t at = 0;
    if (!f.path) return 0;
    EnumWindows(on_window, (LPARAM)&f);
    for (int i = 0; i < f.n && at + 1 < cap; i++) {
        size_t n = narrow(f.path[i], out + at, cap - at - 1);
        if (n) { at += n; out[at++] = '\n'; }
    }
    free(f.path);
    return at;
}

static uint64_t read_file(const wchar_t *path, uint8_t *out, size_t cap) {
    DWORD got = 0;
    LARGE_INTEGER size;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    if (!GetFileSizeEx(h, &size) || size.QuadPart > (LONGLONG)cap || !ReadFile(h, out, (DWORD)size.QuadPart, &got, NULL)) got = 0;
    CloseHandle(h);
    return got;
}
uint64_t at_read(const uint8_t *path, size_t n, uint8_t *out, size_t cap) {
    wchar_t *w = wide(path, n);
    uint64_t got = w ? read_file(w, out, cap) : 0;
    free(w);
    return got;
}
static int settings_path(const wchar_t *name, wchar_t *out) {
    if (SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, out)) return 0;
    wcscat(out, L"\\OpenXNode");
    CreateDirectoryW(out, NULL);
    wcscat(out, name);
    return 1;
}
// The app was called AppTunnel at first. Its canvas is copied over once, and the old file is left alone.
static void adopt_old_settings(const wchar_t *fresh) {
    wchar_t old[MAX_PATH + 40];
    if (GetFileAttributesW(fresh) != INVALID_FILE_ATTRIBUTES || SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, old)) return;
    wcscat(old, L"\\AppTunnel\\settings.txt");
    CopyFileW(old, fresh, TRUE);
}
uint64_t at_load(uint8_t *out, size_t cap) {
    wchar_t p[MAX_PATH + 40], old[MAX_PATH + 60];
    if (!settings_path(L"\\settings.txt", p)) return 0;
    adopt_old_settings(p);
    uint64_t n = read_file(p, out, cap);
    if (n && (n < 6 || memcmp(out, "graph=", 6))) { // from before there were nodes: keep a copy
        swprintf(old, MAX_PATH + 60, L"%ls.old", p);
        CopyFileW(p, old, TRUE);
    }
    return n;
}
static void save_as(const wchar_t *name, const uint8_t *text, size_t n) {
    wchar_t p[MAX_PATH + 40];
    DWORD put;
    if (!settings_path(name, p)) return;
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    WriteFile(h, text, (DWORD)n, &put, NULL);
    CloseHandle(h);
}

void at_save(const uint8_t *text, size_t n) { save_as(L"\\settings.txt", text, n); }
// The choices in the Settings panel.
uint64_t at_load_options(uint8_t *out, size_t cap) {
    wchar_t p[MAX_PATH + 40];
    return settings_path(L"\\options.txt", p) ? read_file(p, out, cap) : 0;
}
void at_save_options(const uint8_t *text, size_t n) { save_as(L"\\options.txt", text, n); }

static int asked(const wchar_t *flag) { return wcsstr(GetCommandLineW(), flag) != NULL; }
// Whether to open in the tray instead of a window.
uint32_t at_in_tray(void) { return (uint32_t)asked(L" --tray"); }
// Whether xnode.exe started the app, which then quits when it isn't needed any more.
uint32_t at_once(void) { return (uint32_t)asked(L" --once"); }

static DWORD WINAPI boot_main(void *arg) {
    wchar_t home[MAX_PATH];
    int there = 0;
    if (at_once() && update_home(home)) { // the user allowed it this time, so shortcuts need not ask again
        startup_job(SHORTCUTS, 2, &there);
        if (!there) startup_job(SHORTCUTS, 1, NULL);
    }
    clean_main(arg);
    update_clean();
    return 0;
}
// 0: carry on. 1: leave, because an administrator copy is starting, one is already open, or the user said no.
uint32_t at_boot(void) {
    const wchar_t *pick = wcsstr(GetCommandLineW(), L"\" --pick");
    if (pick) { show_picker(pick[8] == L'1'); return 1; }
    TOKEN_ELEVATION up = { 0 };
    DWORD n;
    HANDLE t;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) { GetTokenInformation(t, TokenElevation, &up, sizeof up, &n); CloseHandle(t); }
    if (!up.TokenIsElevated) {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(NULL, exe, MAX_PATH);
        if (asked(L" --asked")) MessageBoxW(NULL, L"OpenXNode needs an administrator account to set up VPNs.", L"OpenXNode", MB_ICONWARNING | MB_SETFOREGROUND); // Windows gave no more rights: don't try forever
        else ShellExecuteW(NULL, L"runas", exe, at_once() ? L"--asked --tray --once" : at_in_tray() ? L"--asked --tray" : L"--asked", NULL, SW_SHOWNORMAL);
        return 1;
    }
    CreateMutexW(NULL, FALSE, L"Local\\OpenXNode.window");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND w = FindWindowW(L"OpenXNode", NULL);
        DWORD pid = 0;
        if (w && !asked(L" --tray")) { // it may be in the tray
            GetWindowThreadProcessId(w, &pid);
            AllowSetForegroundWindow(pid);
            PostMessageW(w, RegisterWindowMessageW(L"OpenXNode.show"), 0, 0);
        }
        return 1;
    }
    int updated = asked(L" --updated");
    if (!updated && !at_once() && at_update_run(asked(L" --tray") ? 2 : 1)) return 1; // one was waiting: install it, then open
    update_boot(updated);
    remote_start();
    dns_clean();
    HANDLE t2 = CreateThread(NULL, 0, boot_main, NULL, 0, NULL);
    if (t2) CloseHandle(t2);
    return 0;
}
