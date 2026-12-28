// Which process owns a connection, and which VPN is its app on?
#include "engine.h"
#include <tlhelp32.h>

#define MAX_APPS 64
static struct { wchar_t *app[MAX_APPS]; int count; } sets[MAX_VPNS];
static volatile DWORD vpn_pid[MAX_VPNS];
static SRWLOCK lock = SRWLOCK_INIT;

typedef struct { DWORD pid; ULONGLONG born; int slot; } Known;
static Known known[1024];

void match_set_vpn_pid(int slot, DWORD pid) { vpn_pid[slot] = pid; }

void match_set_apps(int slot, const wchar_t *lines) {
    AcquireSRWLockExclusive(&lock);
    for (int i = 0; i < sets[slot].count; i++) free(sets[slot].app[i]);
    sets[slot].count = 0;
    memset(known, 0, sizeof known);
    while (lines && *lines && sets[slot].count < MAX_APPS) {
        size_t n = wcscspn(lines, L"\n");
        if (n) {
            wchar_t *p = calloc(n + 1, sizeof *p);
            if (p) { memcpy(p, lines, n * sizeof *p); sets[slot].app[sets[slot].count++] = p; }
        }
        lines += n + (lines[n] == L'\n');
    }
    ReleaseSRWLockExclusive(&lock);
}

// Updaters such as Discord's keep each version in "app-1.2.3". Skip the version so that the
// app still matches after it updates itself. Store apps have it too: "WindowsApps\Name_1.2.3_x64__id".
static const wchar_t *skip_version(const wchar_t *p, const wchar_t *start) {
    if (p > start && p[-1] == L'\\' && !_wcsnicmp(p, L"app-", 4) && iswdigit(p[4])) return p + 4 + wcscspn(p + 4, L"\\");
    if (p > start && p[-1] == L'_' && iswdigit(*p) && wcsstr(start, L"\\WindowsApps\\")) return p + wcsspn(p, L"0123456789.");
    return p;
}

// Compares up to the end of `a` (or its folder, for `prefix`).
static int same_path(const wchar_t *a, size_t alen, const wchar_t *b, int prefix) {
    const wchar_t *a0 = a, *b0 = b, *end = a + alen;
    while (a < end) {
        const wchar_t *a2 = skip_version(a, a0), *b2 = skip_version(b, b0);
        if (a2 != a && b2 != b) { a = a2; b = b2; continue; }
        if (!*b || CompareStringOrdinal(a, 1, b, 1, TRUE) != CSTR_EQUAL) return 0;
        a++; b++;
    }
    return prefix || !*b;
}

int match_same_app(const wchar_t *a, const wchar_t *b) { return same_path(a, wcslen(a), b, 0); }

static int proc_info(DWORD pid, wchar_t *path, DWORD cap, ULONGLONG *born) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return 0;
    FILETIME c, e, k, u;
    int ok = GetProcessTimes(h, &c, &e, &k, &u);
    if (ok) *born = ((ULONGLONG)c.dwHighDateTime << 32) | c.dwLowDateTime;
    if (ok && path) ok = QueryFullProcessImageNameW(h, 0, path, &cap);
    CloseHandle(h);
    return ok;
}

// A helper counts as part of a chosen app when it lives in the app's folder and the app started it.
static int is_helper(wchar_t *const *apps, int app_count, DWORD pid, ULONGLONG born, const wchar_t *path) {
    unsigned long long in_folder = 0;
    for (int i = 0; i < app_count; i++) {
        const wchar_t *slash = wcsrchr(apps[i], L'\\');
        if (slash && same_path(apps[i], (size_t)(slash - apps[i]) + 1, path, 1)) in_folder |= 1ull << i;
    }
    if (!in_folder) return 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    int yes = 0;
    for (int depth = 0; depth < 8 && !yes; depth++) {
        PROCESSENTRY32W e = { .dwSize = sizeof e };
        DWORD parent = 0;
        for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e))
            if (e.th32ProcessID == pid) { parent = e.th32ParentProcessID; break; }
        wchar_t up[1024];
        ULONGLONG up_born;
        // A parent younger than its child is an unrelated process that reused the id.
        if (!parent || !proc_info(parent, up, 1024, &up_born) || up_born > born) break;
        for (int i = 0; i < app_count; i++)
            if ((in_folder >> i & 1) && match_same_app(apps[i], up)) yes = 1;
        pid = parent;
        born = up_born;
    }
    CloseHandle(snap);
    return yes;
}

int match_pid(DWORD pid) {
    if (pid <= 4 || pid == GetCurrentProcessId()) return NO_VPN;
    for (int s = 0; s < MAX_VPNS; s++) if (pid == vpn_pid[s]) return NO_VPN;
    ULONGLONG born;
    if (!proc_info(pid, NULL, 0, &born)) return NO_VPN;
    AcquireSRWLockExclusive(&lock);
    Known *k = &known[(pid >> 2) & 1023];
    if (k->pid != pid || k->born != born) {
        wchar_t path[1024];
        int slot = NO_VPN;
        if (proc_info(pid, path, 1024, &born)) {
            for (int s = 0; s < MAX_VPNS && slot == NO_VPN; s++)
                for (int i = 0; i < sets[s].count; i++) if (match_same_app(sets[s].app[i], path)) slot = s;
            for (int s = 0; s < MAX_VPNS && slot == NO_VPN; s++)
                if (sets[s].count && is_helper(sets[s].app, sets[s].count, pid, born, path)) slot = s;
        }
        *k = (Known){ pid, born, slot };
    }
    int slot = k->slot;
    ReleaseSRWLockExclusive(&lock);
    return slot;
}

// One buffer per thread: the packet thread and the OpenVPN session both look things up.
static _Thread_local void *table;
static _Thread_local DWORD table_cap;
void match_free_table(void) { free(table); table = NULL; table_cap = 0; }

static int load(int udp, int family) {
    for (int i = 0; i < 5; i++) {
        DWORD n = table_cap;
        DWORD r = udp ? GetExtendedUdpTable(table, &n, FALSE, family, UDP_TABLE_OWNER_PID, 0)
                      : GetExtendedTcpTable(table, &n, FALSE, family, TCP_TABLE_OWNER_PID_ALL, 0);
        if (r == NO_ERROR) return table != NULL;
        if (r != ERROR_INSUFFICIENT_BUFFER) return 0;
        free(table);
        table_cap = n + 16384;
        table = malloc(table_cap);
        if (!table) { table_cap = 0; return 0; }
    }
    return 0;
}

DWORD match_tcp_pid(int family, UINT16 lport, UINT32 raddr, UINT16 rport) {
    UINT16 lp = htons(lport), rp = htons(rport);
    if (family == AF_INET && load(0, AF_INET)) {
        MIB_TCPTABLE_OWNER_PID *t = table;
        for (DWORD i = 0; i < t->dwNumEntries; i++)
            if ((UINT16)t->table[i].dwLocalPort == lp && t->table[i].dwRemoteAddr == raddr && (UINT16)t->table[i].dwRemotePort == rp)
                return t->table[i].dwOwningPid;
    }
    if (load(0, AF_INET6)) {
        MIB_TCP6TABLE_OWNER_PID *t = table;
        for (DWORD i = 0; i < t->dwNumEntries; i++)
            if ((UINT16)t->table[i].dwLocalPort == lp && (UINT16)t->table[i].dwRemotePort == rp) return t->table[i].dwOwningPid;
    }
    return 0;
}

DWORD match_udp_pid(int family, UINT16 lport) {
    UINT16 lp = htons(lport);
    if (family == AF_INET && load(1, AF_INET)) {
        MIB_UDPTABLE_OWNER_PID *t = table;
        for (DWORD i = 0; i < t->dwNumEntries; i++)
            if ((UINT16)t->table[i].dwLocalPort == lp) return t->table[i].dwOwningPid;
    }
    if (load(1, AF_INET6)) { // also holds sockets open for both IPv4 and IPv6
        MIB_UDP6TABLE_OWNER_PID *t = table;
        for (DWORD i = 0; i < t->dwNumEntries; i++)
            if ((UINT16)t->table[i].dwLocalPort == lp) return t->table[i].dwOwningPid;
    }
    return 0;
}
