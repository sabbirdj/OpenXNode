// Finds out which app asked for each DNS lookup.
//
// Windows' DNS service sends lookups for every app, so the packet doesn't say who asked. But Windows
// logs each request with the asking process (ETW, Microsoft-Windows-DNS-Client, event 3006) before the
// service sends anything. So: hold the packet, write a marker into the same log, and wait for the marker
// to come out. Everything logged before the packet has then been read, and the asker is known.
#include "engine.h"
#include <evntrace.h>
#include <evntcons.h>
#include <evntprov.h>

static const GUID DNS_CLIENT = { 0x1C95126E, 0x7EEA, 0x49A9, { 0xA3, 0xFE, 0xA3, 0x78, 0xB0, 0x3D, 0xDB, 0x4D } };
static const GUID MARKER = { 0x7d0f3c52, 0x1b7e, 0x4c0b, { 0x9a, 0x55, 0x2e, 0x61, 0x90, 0xc4, 0x3f, 0x18 } };
static const wchar_t SESSION[] = L"OpenXNode DNS";

#define REMEMBER 15000 // ms; covers the DNS service's own retries
#define GIVE_UP 250    // ms to wait for the log before letting a lookup go normally
#define NAMES 512
#define HELD 256
#define NOBODY (-2)
typedef struct { char name[256]; ULONGLONG chosen_at, other_at; int slot; } Asked; // slot: the VPN that asked last
typedef struct { UINT8 *pkt; UINT len; UINT8 addr[128]; char name[256]; ULONGLONG at; LONG marker; } Held;

static Asked asked[NAMES];
static Held held[HELD];
static int held_count;
static SRWLOCK lock = SRWLOCK_INIT;
static CONDITION_VARIABLE changed = CONDITION_VARIABLE_INIT;
static LONG marker_sent, marker_seen;
static volatile LONG running;
static DWORD service_pid;
static TRACEHANDLE session, reader = INVALID_PROCESSTRACE_HANDLE;
static REGHANDLE marker_log;
static HANDLE read_thread, decide_thread;
static void (*release)(void *pkt, UINT len, void *addr, int slot);
static DnsStats stats;

typedef struct { EVENT_TRACE_PROPERTIES p; wchar_t name[64]; } Props;
static void fill(Props *p) {
    memset(p, 0, sizeof *p);
    p->p.Wnode.BufferSize = sizeof *p;
    p->p.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    p->p.Wnode.ClientContext = 1;
    p->p.LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
    p->p.BufferSize = 16;
    p->p.MinimumBuffers = 64;
    p->p.MaximumBuffers = 256;
    p->p.FlushTimer = 1;
    p->p.LoggerNameOffset = offsetof(Props, name);
}

int dns_name(const UINT8 *q, UINT len, char out[256]) {
    UINT at = 12, n = 0;
    if (len < 17 || (q[2] & 0x80) || q[4] || q[5] != 1) return 0;
    while (at < len && q[at]) {
        UINT k = q[at++];
        if (k > 63 || at + k > len || n + k + 1 > 255) return 0;
        if (n) out[n++] = '.';
        while (k--) { char c = (char)q[at++]; out[n++] = c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
    }
    out[n] = 0;
    return at + 5 <= len;
}

// Names that only mean something on the home network keep using it.
int dns_is_home_name(const char *name) {
    static const char *ends[] = { ".local", ".lan", ".home.arpa", ".internal", ".localdomain" };
    size_t n = strlen(name);
    if (!strchr(name, '.')) return 1;
    for (int i = 0; i < 5; i++) { size_t k = strlen(ends[i]); if (n > k && !strcmp(name + n - k, ends[i])) return 1; }
    return 0;
}

static void remember(const char *name, int vpn) {
    ULONGLONG t = GetTickCount64();
    Asked *slot = &asked[0];
    ULONGLONG oldest = ~0ull;
    for (int i = 0; i < NAMES; i++) {
        ULONGLONG used = max(asked[i].chosen_at, asked[i].other_at);
        if (!strcmp(asked[i].name, name)) { slot = &asked[i]; oldest = 0; break; }
        if (used < oldest) { oldest = used; slot = &asked[i]; }
    }
    if (strcmp(slot->name, name)) { memset(slot, 0, sizeof *slot); strcpy(slot->name, name); }
    if (vpn != NO_VPN) { slot->chosen_at = t; slot->slot = vpn; } else slot->other_at = t;
}

// The VPN whose app asked, NO_VPN if only other apps did, or NOBODY.
static int who_asked(const char *name) {
    ULONGLONG t = GetTickCount64();
    int found = NOBODY;
    ULONGLONG newest = 0;
    for (int i = 0; i < NAMES; i++) {
        size_t n = strlen(asked[i].name);
        // Windows may add a suffix to a short name: "nas" is sent as "nas.example.com".
        if (!n || strncmp(asked[i].name, name, n) || !(name[n] == 0 || (name[n] == '.' && !strchr(asked[i].name, '.')))) continue;
        if (asked[i].chosen_at && t - asked[i].chosen_at < REMEMBER) {
            if (asked[i].chosen_at >= newest) { newest = asked[i].chosen_at; found = asked[i].slot; }
        } else if (!newest && asked[i].other_at && t - asked[i].other_at < REMEMBER) found = NO_VPN;
    }
    return found;
}

static void WINAPI on_event(EVENT_RECORD *e) {
    if (IsEqualGUID(&e->EventHeader.ProviderId, &MARKER)) {
        if (e->EventHeader.ProcessId != GetCurrentProcessId() || e->UserDataLength != sizeof(LONG)) return;
        AcquireSRWLockExclusive(&lock);
        marker_seen = max(marker_seen, *(LONG *)e->UserData);
        ReleaseSRWLockExclusive(&lock);
        WakeAllConditionVariable(&changed);
        return;
    }
    if (e->EventHeader.EventDescriptor.Id != 3006 || e->EventHeader.ProcessId == service_pid) return;
    const wchar_t *w = e->UserData;
    char name[256];
    UINT n = 0, cap = e->UserDataLength / 2;
    for (; n < cap && n < 255 && w[n]; n++) name[n] = w[n] >= 'A' && w[n] <= 'Z' ? (char)(w[n] + 32) : w[n] < 128 ? (char)w[n] : '?';
    if (n && name[n - 1] == '.') n--;
    name[n] = 0;
    if (!n) return;
    int vpn = match_pid(e->EventHeader.ProcessId);
    AcquireSRWLockExclusive(&lock);
    remember(name, vpn);
    ReleaseSRWLockExclusive(&lock);
}
static DWORD WINAPI read_main(void *unused) { (void)unused; ProcessTrace(&reader, 1, NULL, NULL); return 0; }

static DWORD WINAPI decide_main(void *unused) {
    (void)unused;
    AcquireSRWLockExclusive(&lock);
    while (running) {
        int waiting = 0;
        for (int i = 0; i < held_count;) {
            Held h = held[i];
            ULONGLONG t = GetTickCount64(); // read each time: more lookups arrive while the lock is free
            int known = marker_seen >= h.marker, late = t - h.at > GIVE_UP;
            if (!known && !late) { waiting = 1; i++; continue; }
            int who = who_asked(h.name);
            stats.lookups++;
            stats.held_ms += t - h.at;
            stats.longest_ms = max(stats.longest_ms, t - h.at);
            stats.chosen += who >= 0;
            stats.unknown += who == NOBODY;
            stats.late += !known;
            memmove(held + i, held + i + 1, (size_t)(--held_count - i) * sizeof *held); // keeps their order
            ReleaseSRWLockExclusive(&lock);
            release(h.pkt, h.len, h.addr, who >= 0 ? who : NO_VPN);
            free(h.pkt);
            AcquireSRWLockExclusive(&lock);
        }
        if (waiting) { // push out what the log is still buffering
            ReleaseSRWLockExclusive(&lock);
            Props p;
            fill(&p);
            ControlTraceW(session, NULL, &p.p, EVENT_TRACE_CONTROL_FLUSH);
            AcquireSRWLockExclusive(&lock);
        }
        SleepConditionVariableSRW(&changed, &lock, waiting ? 3 : 1000, 0);
    }
    while (held_count) free(held[--held_count].pkt);
    ReleaseSRWLockExclusive(&lock);
    return 0;
}

// Takes a lookup sent by Windows' DNS service. Returns 0 if it could not be held.
int dns_hold(const void *pkt, UINT len, const void *addr, UINT addr_len, const char *name) {
    int ok = 0;
    if (!running || addr_len > sizeof held[0].addr) return 0;
    AcquireSRWLockExclusive(&lock);
    UINT8 *copy = held_count < HELD ? malloc(len) : NULL;
    if (copy) {
        Held *h = &held[held_count++];
        memcpy(copy, pkt, len);
        *h = (Held){ .pkt = copy, .len = len, .at = GetTickCount64(), .marker = ++marker_sent };
        memcpy(h->addr, addr, addr_len);
        strcpy(h->name, name);
        EVENT_DESCRIPTOR d = { .Id = 1, .Level = TRACE_LEVEL_INFORMATION };
        EVENT_DATA_DESCRIPTOR v;
        EventDataDescCreate(&v, &h->marker, sizeof h->marker);
        EventWrite(marker_log, &d, 1, &v);
        ok = 1;
    }
    ReleaseSRWLockExclusive(&lock);
    if (ok) WakeAllConditionVariable(&changed);
    return ok;
}

DWORD dns_service_pid(void) { return service_pid; }
int dns_watching(void) { return running; }
DnsStats dns_stats(void) { AcquireSRWLockShared(&lock); DnsStats s = stats; ReleaseSRWLockShared(&lock); return s; }

void dns_clean(void) {
    Props p;
    fill(&p);
    ControlTraceW(0, SESSION, &p.p, EVENT_TRACE_CONTROL_STOP);
}

int dns_start(void (*to)(void *, UINT, void *, int)) {
    SERVICE_STATUS_PROCESS st;
    DWORD n;
    SC_HANDLE m = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT), s = m ? OpenServiceW(m, L"Dnscache", SERVICE_QUERY_STATUS) : NULL;
    service_pid = s && QueryServiceStatusEx(s, SC_STATUS_PROCESS_INFO, (BYTE *)&st, sizeof st, &n) ? st.dwProcessId : 0;
    if (s) CloseServiceHandle(s);
    if (m) CloseServiceHandle(m);
    memset(asked, 0, sizeof asked);
    memset(&stats, 0, sizeof stats);
    marker_sent = marker_seen = 0;
    release = to;
    dns_clean();
    Props p;
    fill(&p);
    if (!service_pid || StartTraceW(&session, SESSION, &p.p)) { session = 0; return 0; }
    struct { EVENT_FILTER_EVENT_ID f; } ids = { { .FilterIn = TRUE, .Count = 1, .Events = { 3006 } } };
    EVENT_FILTER_DESCRIPTOR fd = { .Ptr = (ULONGLONG)(uintptr_t)&ids, .Size = sizeof ids, .Type = EVENT_FILTER_TYPE_EVENT_ID };
    ENABLE_TRACE_PARAMETERS only = { .Version = ENABLE_TRACE_PARAMETERS_VERSION_2, .EnableFilterDesc = &fd, .FilterDescCount = 1 };
    EVENT_TRACE_LOGFILEW lf = { .LoggerName = (wchar_t *)SESSION, .ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD, .EventRecordCallback = on_event };
    running = 1;
    if (EventRegister(&MARKER, NULL, NULL, &marker_log)
        || EnableTraceEx2(session, &DNS_CLIENT, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_VERBOSE, 0, 0, 1000, &only)
        || EnableTraceEx2(session, &MARKER, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_VERBOSE, 0, 0, 1000, NULL)
        || (reader = OpenTraceW(&lf)) == INVALID_PROCESSTRACE_HANDLE
        || !(read_thread = CreateThread(NULL, 0, read_main, NULL, 0, NULL))
        || !(decide_thread = CreateThread(NULL, 0, decide_main, NULL, 0, NULL))) { dns_stop(); return 0; }
    return 1;
}

void dns_stop(void) {
    running = 0;
    WakeAllConditionVariable(&changed);
    if (decide_thread) { WaitForSingleObject(decide_thread, INFINITE); CloseHandle(decide_thread); decide_thread = NULL; }
    if (session) { Props p; fill(&p); ControlTraceW(session, NULL, &p.p, EVENT_TRACE_CONTROL_STOP); session = 0; }
    if (reader != INVALID_PROCESSTRACE_HANDLE) { CloseTrace(reader); reader = INVALID_PROCESSTRACE_HANDLE; }
    if (read_thread) { WaitForSingleObject(read_thread, 5000); CloseHandle(read_thread); read_thread = NULL; }
    if (marker_log) { EventUnregister(marker_log); marker_log = 0; }
}
