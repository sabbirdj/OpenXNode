// Internal interface shared by the engine files and the native test.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { ST_OFF, ST_CONNECTING, ST_ON, ST_RECONNECTING, ST_ERROR, ST_STOPPING, ST_LOST };

// Several VPNs can run at once. Each has a slot, 0 to MAX_VPNS - 1.
#define MAX_VPNS 16
#define NO_VPN (-1)

// match.c: which process owns a connection, and which VPN is its app on?
void  match_set_apps(int slot, const wchar_t *lines); // newline-separated exe paths
void  match_set_vpn_pid(int slot, DWORD pid);
int   match_same_app(const wchar_t *a, const wchar_t *b);
int   match_pid(DWORD pid);                           // a slot, or NO_VPN
DWORD match_tcp_pid(int family, UINT16 lport, UINT32 raddr, UINT16 rport); // host-order ports
DWORD match_udp_pid(int family, UINT16 lport);
void  match_free_table(void);                         // before a thread that used them ends

// dns.c: which app asked for a lookup?
typedef struct { UINT64 lookups, chosen, unknown, late, held_ms, longest_ms; } DnsStats;
int   dns_start(void (*release)(void *pkt, UINT len, void *addr, int slot)); // 0: Windows' log is unavailable
void  dns_stop(void);
void  dns_clean(void);                                // ends a log session left by a crash
int   dns_watching(void);
DWORD dns_service_pid(void);
int   dns_name(const UINT8 *query, UINT len, char out[256]);
int   dns_is_home_name(const char *name);
int   dns_hold(const void *pkt, UINT len, const void *addr, UINT addr_len, const char *name);
DnsStats dns_stats(void);

// route.c: moves chosen apps' traffic through the VPN adapter.
int   route_join(int slot, char *err, size_t cap);    // 0 on success; the first one starts the driver
void  route_recheck(void);                           // apps changed: drop connections now on the wrong VPN
void  route_leave(int slot);                          // the last one stops it
void  route_set_vpn(int slot, UINT32 addr, DWORD ifindex); // addr 0: VPN down, so block its apps
void  route_set_dns(int slot, UINT32 addr);                   // the VPN's DNS server, or 0 for a public one
void  route_counts(int slot, UINT64 *conns, UINT64 *bytes, UINT64 *blocked);

// update.c: new versions from GitHub.
int      update_home(wchar_t out[MAX_PATH]);         // the app's folder; 0 if Setup didn't install it
uint64_t update_version(const char *s);              // "1.2.3" as a number, or 0
int      update_read(const char *text, char version[40], char hash[65]);
void     update_boot(int just_ran);
void     update_clean(void);
uint32_t at_update_run(uint32_t then);

// startup.c: the scheduled tasks that open the app without an administrator prompt.
enum { STARTUP, SHORTCUTS };
HRESULT  startup_job(int which, int want, int *found);
int      user_sid(wchar_t out[200]);

// shortcut.c, remote.c: xnode.exe.
void     pipe_name(wchar_t out[80]);
void     app_title(const wchar_t *exe, wchar_t *out, size_t cap);
int      make_shortcut(const wchar_t *xnode, const wchar_t *exe);
void     remote_start(void);
