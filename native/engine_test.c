// Checks the engine without a VPN by using the normal adapter as if it were the VPN's.
//   engine_test match            path-matching rules; needs nothing
//   engine_test route <apps> <apps> <report>       two slots on the real driver, using the normal adapter
//   engine_test lines <report> <profile=app>...    whole sessions with real adapters
//   engine_test boot                               the startup cleanup
//   engine_test update <0|1> [run]                 one update check, then what it led to. Build it with
//                                                  UPDATE_SITE and UPDATE_HOME set to a test server and folder
//   engine_test startup                            whether Windows accepts the startup tasks; changes nothing
// All but the first need administrator. Apps are separated by |. A script steers a run through <report>.stage.
#include "engine.h"

int32_t at_start(uint64_t, const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t);
void at_stop(uint64_t);
void at_quit(void);
uint32_t at_state(uint64_t);
uint64_t at_message(uint64_t, uint8_t *, size_t);
uint32_t at_boot(void);
void at_update(uint32_t);
uint32_t at_update_state(void);
uint64_t at_update_text(uint8_t *, size_t);

static int failed;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failed = 1; } } while (0)

static void test_dns_names(void) {
    static const UINT8 q[] = "\x12\x34\x01\x00\x00\x01\x00\x00\x00\x00\x00\x00\x03WwW\x07" "example\x03" "com\x00\x00\x01\x00\x01";
    char name[256];
    CHECK(dns_name(q, sizeof q - 1, name) && !strcmp(name, "www.example.com"));
    for (UINT n = 0; n < sizeof q - 1; n++) CHECK(!dns_name(q, n, name)); // cut short
    UINT8 bad[sizeof q];
    memcpy(bad, q, sizeof q);
    bad[12] = 0xC0; // a pointer where a label belongs
    CHECK(!dns_name(bad, sizeof bad - 1, name));
    CHECK(dns_is_home_name("nas") && dns_is_home_name("tv.local") && !dns_is_home_name("local.example.com") && !dns_is_home_name("example.com"));
}

static void test_match(void) {
    CHECK(match_same_app(L"C:\\A\\x.exe", L"c:\\a\\X.EXE"));
    CHECK(!match_same_app(L"C:\\A\\x.exe", L"C:\\B\\x.exe"));
    CHECK(!match_same_app(L"C:\\A\\x.exe", L"C:\\A\\x.exe2"));
    CHECK(match_same_app(L"C:\\D\\app-1.0.9\\D.exe", L"C:\\D\\app-1.0.10\\D.exe"));
    CHECK(!match_same_app(L"C:\\D\\app-1.0.9\\D.exe", L"C:\\D\\app-1.0.10\\E.exe"));
    CHECK(!match_same_app(L"C:\\D\\app-store\\D.exe", L"C:\\D\\app-other\\D.exe"));
    CHECK(match_same_app(L"C:\\P\\WindowsApps\\X_1.2.12.0_x64__abc\\X.exe", L"C:\\P\\WindowsApps\\X_1.10.0.0_x64__abc\\X.exe"));
    CHECK(!match_same_app(L"C:\\P\\WindowsApps\\X_1.2.12.0_x64__abc\\X.exe", L"C:\\P\\WindowsApps\\X_1.2.12.0_x64__evil\\X.exe"));
    CHECK(!match_same_app(L"C:\\P\\X_1\\X.exe", L"C:\\P\\X_2\\X.exe"));
    wchar_t me[1024];
    GetModuleFileNameW(NULL, me, 1024);
    match_set_apps(3, me);
    CHECK(match_pid(GetCurrentProcessId()) == NO_VPN); // never routes itself
}

// Reads the first character of <report>.stage, which the test script writes to steer a run.
static int stage_of(const char *report) {
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s.stage", report);
    FILE *f = fopen(path, "r");
    int c = f ? fgetc(f) : 0;
    if (f) fclose(f);
    return c;
}

// Two VPN slots, both using the normal adapter.
// Stages: a = first up, b = both up, m = both up with their apps swapped, d = both down, q = quit.
static int test_route(const char *apps0, const char *apps1, const char *report) {
    FILE *out = fopen(report, "w");
    if (!out) return 1;
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
    char err[300] = "";
    const char *apps[2] = { apps0, apps1 };
    SOCKADDR_INET to = { .Ipv4 = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(0x01010101) } }, from;
    MIB_IPFORWARD_ROW2 row;
    GetBestRoute2(NULL, 0, NULL, &to, 0, &row, &from);
    for (int s = 0; s < 2; s++) {
        wchar_t list[1024];
        MultiByteToWideChar(CP_UTF8, 0, apps[s], -1, list, 1024);
        for (wchar_t *p = list; *p; p++) if (*p == L'|') *p = L'\n';
        match_set_apps(s, list);
        if (route_join(s, err, sizeof err)) { fprintf(out, "start failed: %s\n", err); fclose(out); return 1; }
    }
    int was = 0;
    for (int i = 0; i < 1600; i++) {
        int c = stage_of(report);
        if (c == 'q') break;
        if (c != was && c) {
            if (c == 'm') {
                for (int s = 0; s < 2; s++) {
                    wchar_t list[1024];
                    MultiByteToWideChar(CP_UTF8, 0, apps[!s], -1, list, 1024);
                    for (wchar_t *p = list; *p; p++) if (*p == L'|') *p = L'\n';
                    match_set_apps(s, list);
                }
                route_recheck();
                was = c;
                continue;
            }
            for (int s = 0; s < 2; s++) {
                int up = c == 'b' || (c == 'a' && !s);
                route_set_vpn(s, up ? from.Ipv4.sin_addr.s_addr : 0, up ? row.InterfaceIndex : 0);
            }
            UINT32 dns = 0;
            char ip[40] = "";
            GetEnvironmentVariableA("AT_DNS", ip, 40);
            if (inet_pton(AF_INET, ip, &dns) == 1) route_set_dns(0, dns);
            was = c;
        }
        rewind(out);
        fprintf(out, "started stage=%c", was ? was : '-');
        for (int s = 0; s < 2; s++) {
            UINT64 a, b, x;
            route_counts(s, &a, &b, &x);
            fprintf(out, " [%d: conns=%llu bytes=%llu blocked=%llu]", s + 1, a, b, x);
        }
        fprintf(out, "      \n");
        fflush(out);
        Sleep(50);
    }
    DnsStats d = dns_stats();
    route_leave(0);
    route_leave(1);
    fprintf(out, "lookups=%llu chosen=%llu unknown=%llu late=%llu held avg %.1f ms, longest %llu ms\nstopped\n", d.lookups, d.chosen, d.unknown, d.late, d.lookups ? (double)d.held_ms / (double)d.lookups : 0, d.longest_ms);
    fclose(out);
    return 0;
}

// Whole sessions, one per "profile=app" argument. The stage is a line to stop (1-9), or q to quit.
static int test_lines(const char *report, int count, char **args) {
    static uint8_t text[1 << 20];
    FILE *out = fopen(report, "w");
    if (!out) return 1;
    ULONGLONG t0 = GetTickCount64();
    for (int i = 0; i < count; i++) {
        char *app = strchr(args[i], '=');
        *app++ = 0;
        FILE *f = fopen(args[i], "rb");
        size_t n = f ? fread(text, 1, sizeof text, f) : 0;
        if (f) fclose(f);
        int r = at_start((uint64_t)i + 1, text, n, (const uint8_t *)args[i], strlen(args[i]), (const uint8_t *)app, strlen(app));
        if (r) fprintf(out, "line %d: start gave %d\n", i + 1, r);
    }
    uint32_t last[9];
    char was[9][512] = { 0 };
    memset(last, 99, sizeof last);
    for (int k = 0, quit = 0; k < 2400 && !quit; k++) {
        for (int i = 0; i < count; i++) {
            uint8_t m[512];
            uint32_t st = at_state((uint64_t)i + 1);
            size_t len = (size_t)at_message((uint64_t)i + 1, m, 511);
            m[len] = 0;
            if (st == last[i] && !strcmp(was[i], (char *)m)) continue;
            fprintf(out, "%5.1f s  line %d state %u: %s\n", (double)(GetTickCount64() - t0) / 1000, i + 1, st, m);
            fflush(out);
            last[i] = st;
            strcpy(was[i], (char *)m);
        }
        int c = stage_of(report);
        if (c >= '1' && c <= '9' && at_state((uint64_t)(c - '0')) != ST_OFF && at_state((uint64_t)(c - '0')) != ST_STOPPING) at_stop((uint64_t)(c - '0'));
        quit = c == 'q';
        Sleep(50);
    }
    ULONGLONG t1 = GetTickCount64();
    at_quit();
    fprintf(out, "quit took %.1f s\nended\n", (double)(GetTickCount64() - t1) / 1000);
    fclose(out);
    return 0;
}

static void test_versions(void) {
    char v[40], h[65];
    CHECK(update_version("0.2.0") > update_version("0.1.9") && update_version("0.10.0") > update_version("0.9.9") && update_version("1.0.0") > update_version("0.99.99"));
    static const char *bad[] = { "", "1", "1.2", "1.2.3.4", "1.2.x", "v1.2.3", "1..3", "-1.2.3", "12345.0.0", "1.2.3 " };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) CHECK(!update_version(bad[i]));
#define SUM "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
    CHECK(update_read("version=1.2.3\r\nsha256=" SUM "\r\n", v, h) && !strcmp(v, "1.2.3") && !strcmp(h, SUM));
    CHECK(!update_read("", v, h) && !update_read("version=1.2.3\n", v, h) && !update_read("version=../../x\nsha256=" SUM, v, h));
    CHECK(!update_read("version=1.2.3\nsha256=0123", v, h) && !update_read("version=1.2.3\nsha256=" SUM "00", v, h));
}
static int test_update(int what, int run) {
    uint8_t t[300];
    at_update((uint32_t)what);
    uint32_t st;
    do Sleep(50); while ((st = at_update_state()) == 0 || st == 1 || st == 4 || (what && st == 3));
    size_t n = at_update_text(t, 299);
    t[n] = 0;
    printf("state %u: %s%s\n", st, t, run ? at_update_run(1) ? " | started" : " | nothing to run" : "");
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 2 && !strcmp(argv[1], "update")) return test_update(atoi(argv[2]), argc > 3);
    if (argc == 2 && !strcmp(argv[1], "startup")) { HRESULT a = startup_job(STARTUP, 3, NULL), b = startup_job(SHORTCUTS, 3, NULL); printf("startup tasks: 0x%08lX 0x%08lX\n", a, b); return FAILED(a) || FAILED(b); }
    if (argc == 5 && !strcmp(argv[1], "route")) return test_route(argv[2], argv[3], argv[4]);
    if (argc > 3 && !strcmp(argv[1], "lines")) return test_lines(argv[2], argc - 3, argv + 3);
    if (argc == 2 && !strcmp(argv[1], "boot")) { at_boot(); Sleep(12000); return 0; }
    test_match();
    test_dns_names();
    test_versions();
    puts(failed ? "FAILED" : "all native checks passed");
    return failed;
}
