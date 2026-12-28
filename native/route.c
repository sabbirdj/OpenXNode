// Moves chosen apps' traffic through their VPN's adapter. Everything else passes through untouched.
//
// TCP: a chosen app's packets are turned around so that they arrive at a relay listening in this
// process. The relay connects to the real server from the VPN adapter and copies bytes both ways.
// UDP: each datagram is sent from a socket on the VPN adapter, and replies are handed back to the app.
// DNS: lookups made for a chosen app, by itself or by Windows, are answered through the VPN.
// IPv6 is refused for chosen apps, so that they use IPv4 through the VPN instead of leaking.
#include "engine.h"
#include <stddef.h>
#define WINDIVERTEXPORT extern
#include "windivert.h"

static __typeof__(&WinDivertOpen) dv_open;
static __typeof__(&WinDivertRecvEx) dv_recv;
static __typeof__(&WinDivertSendEx) dv_send_many;
static __typeof__(&WinDivertSend) dv_send;
static __typeof__(&WinDivertShutdown) dv_shutdown;
static __typeof__(&WinDivertClose) dv_close;
static __typeof__(&WinDivertSetParam) dv_param;
static __typeof__(&WinDivertHelperCalcChecksums) dv_sums;

static HANDLE divert = INVALID_HANDLE_VALUE, packet_thread, relay_thread;
static SOCKET listener = INVALID_SOCKET, wake_rx = INVALID_SOCKET, wake_tx = INVALID_SOCKET;
static UINT16 relay_port; // host order
static volatile LONG running, changes, moved;
static struct {
    volatile LONG addr, ifi;
    volatile LONG epoch; // goes up when the address changes, so connections from the old one are dropped
    volatile LONG dns, dns_waiting;
    volatile LONG64 dns_since, conns, bytes, blocked;
} vpns[MAX_VPNS];
static int users;
static SRWLOCK users_lock = SRWLOCK_INIT;
static int driver_was_running;

static ULONGLONG now(void) { return GetTickCount64(); }
static void wake(void) { if (wake_tx != INVALID_SOCKET) send(wake_tx, "x", 1, 0); }

void route_counts(int slot, UINT64 *c, UINT64 *b, UINT64 *x) { *c = (UINT64)vpns[slot].conns; *b = (UINT64)vpns[slot].bytes; *x = (UINT64)vpns[slot].blocked; }

// ---- which DNS server to ask through the VPN ----

// A long answer was cut short, so Windows will ask again over TCP, for this VPN.
static volatile ULONGLONG dns_tcp_until;
static volatile LONG dns_tcp_slot;
void route_set_dns(int slot, UINT32 addr) { InterlockedExchange(&vpns[slot].dns, (LONG)addr); InterlockedExchange(&vpns[slot].dns_waiting, 0); }
static UINT32 dns_server(int slot) {
    // Use a public server if the VPN has none of its own, or its server has gone quiet.
    int quiet = vpns[slot].dns_waiting >= 3 && now() - (ULONGLONG)vpns[slot].dns_since > 2500;
    return vpns[slot].dns && !quiet ? (UINT32)vpns[slot].dns : htonl(0x01010101);
}

static struct { UINT32 addr; int yes; ULONGLONG at; } local_cache[1024];
void route_set_vpn(int slot, UINT32 addr, DWORD ifindex) {
    InterlockedExchange(&vpns[slot].ifi, (LONG)ifindex);
    InterlockedExchange(&vpns[slot].addr, (LONG)addr);
    InterlockedIncrement(&vpns[slot].epoch);
    InterlockedIncrement(&changes);
    memset(local_cache, 0, sizeof local_cache);
    wake();
}

// ---- TCP flows: (server address, app port) -> where the app was really going ----

typedef struct Flow {
    struct Flow *next;
    UINT32 raddr, ifi, sub, gen;
    UINT32 via; // connect here instead of raddr (DNS), or 0
    UINT16 lport, dport; // host order
    int accepted, slot;
    DWORD pid; // whose it is
    ULONGLONG seen, dead;
} Flow;
static Flow *flows[4096];
static UINT8 port_used[65536]; // quick "no flow here" answer for everyone else's packets
static SRWLOCK flow_lock = SRWLOCK_INIT;

static unsigned flow_slot(UINT32 raddr, UINT16 lport) { return ((raddr * 2654435761u) >> 16 ^ lport) & 4095; }
static Flow *flow_find(UINT32 raddr, UINT16 lport) {
    for (Flow *f = flows[flow_slot(raddr, lport)]; f; f = f->next) if (f->raddr == raddr && f->lport == lport) return f;
    return NULL;
}
static void flow_sweep(int all) {
    ULONGLONG t = now();
    AcquireSRWLockExclusive(&flow_lock);
    memset(port_used, 0, sizeof port_used);
    for (int i = 0; i < 4096; i++)
        for (Flow **p = &flows[i]; *p;) {
            Flow *f = *p;
            if (all || (f->dead && t - f->dead > 30000) || (!f->accepted && t - f->seen > 60000)) { *p = f->next; free(f); }
            else { port_used[f->lport] = 1; p = &f->next; }
        }
    ReleaseSRWLockExclusive(&flow_lock);
}

// ---- UDP: one VPN socket per app port ----

typedef struct Assoc {
    struct Assoc *next;
    SOCKET s;
    UINT32 laddr, ifi, sub;
    UINT16 lport;
    ULONGLONG seen;
    int slot;
    LONG epoch;
    // For DNS only: the server the lookup was meant for, which the answer must appear to come from.
    int dns, v6;
    UINT32 server;
    UINT8 me[16], them[16];
} Assoc;
static Assoc *assocs;
static SRWLOCK assoc_lock = SRWLOCK_INIT;
static struct { ULONGLONG at; int slot; } udp_known[65536];

static int bind_to_vpn(SOCKET s, int slot) {
    DWORD ifi = htonl((DWORD)vpns[slot].ifi);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = (UINT32)vpns[slot].addr };
    return a.sin_addr.s_addr && !setsockopt(s, IPPROTO_IP, IP_UNICAST_IF, (char *)&ifi, sizeof ifi) && !bind(s, (struct sockaddr *)&a, sizeof a);
}

// ---- packets ----

#pragma pack(push, 1)
typedef struct { UINT8 vihl, tos; UINT16 len, id, frag; UINT8 ttl, proto; UINT16 sum; UINT32 src, dst; } Ip4;
typedef struct { UINT32 vtf; UINT16 len; UINT8 next, hop; UINT8 src[16], dst[16]; } Ip6;
typedef struct { UINT16 src, dst; UINT32 seq, ack; UINT8 off, flags; UINT16 win, sum, urg; } Tcp;
typedef struct { UINT16 src, dst, len, sum; } Udp;
#pragma pack(pop)
enum { PASS, CHANGED, DROP };

// Addresses on this PC or its own network stay off the VPN (printers, router, other PCs).
static int is_local4(UINT32 addr) {
    UINT32 h = ntohl(addr);
    if (h >> 24 == 127 || h >> 24 == 0 || h >> 16 == 0xA9FE || h >> 28 >= 14) return 1;
    unsigned i = (h * 2654435761u) >> 22;
    if (local_cache[i].addr != addr || now() - local_cache[i].at > 30000) {
        SOCKADDR_INET to = { .Ipv4 = { .sin_family = AF_INET, .sin_addr.s_addr = addr } }, from;
        MIB_IPFORWARD_ROW2 row;
        int yes = GetBestRoute2(NULL, 0, NULL, &to, 0, &row, &from) == NO_ERROR
               && row.NextHop.Ipv4.sin_addr.s_addr == 0 && row.DestinationPrefix.PrefixLength >= 8;
        // A VPN's own network is not this PC's: two VPNs often use the same private addresses.
        for (int s = 0; s < MAX_VPNS; s++) if (vpns[s].addr && (DWORD)vpns[s].ifi == row.InterfaceIndex) yes = 0;
        local_cache[i].yes = yes; local_cache[i].at = now(); local_cache[i].addr = addr;
        return yes;
    }
    return local_cache[i].yes;
}
static int is_local6(const UINT8 *a) {
    static const UINT8 one[16] = { [15] = 1 };
    return a[0] == 0xFF || (a[0] == 0xFE && (a[1] & 0xC0) == 0x80) || (a[0] & 0xFE) == 0xFC || !memcmp(a, one, 16);
}

static void deliver(void *pkt, UINT len, UINT32 ifi, UINT32 sub, int v6) {
    WINDIVERT_ADDRESS a = { 0 };
    a.Layer = WINDIVERT_LAYER_NETWORK;
    a.IPv6 = v6;
    a.Network.IfIdx = ifi;
    a.Network.SubIfIdx = sub;
    dv_sums(pkt, len, &a, 0);
    dv_send(divert, pkt, len, NULL, &a);
}

// Tell the app at once that the connection failed, instead of leaving it to time out.
static void refuse(const UINT8 *ip, const Tcp *t, const WINDIVERT_ADDRESS *addr, int v6, int slot) {
    UINT8 out[sizeof(Ip6) + sizeof(Tcp)] = { 0 };
    UINT hl = v6 ? sizeof(Ip6) : sizeof(Ip4);
    if (v6) {
        const Ip6 *in = (const Ip6 *)ip;
        Ip6 *o = (Ip6 *)out;
        o->vtf = htonl(0x60000000); o->len = htons(sizeof(Tcp)); o->next = IPPROTO_TCP; o->hop = 64;
        memcpy(o->src, in->dst, 16); memcpy(o->dst, in->src, 16);
    } else {
        const Ip4 *in = (const Ip4 *)ip;
        *(Ip4 *)out = (Ip4){ .vihl = 0x45, .len = htons(hl + sizeof(Tcp)), .ttl = 64, .proto = IPPROTO_TCP, .src = in->dst, .dst = in->src };
    }
    *(Tcp *)(out + hl) = (Tcp){ .src = t->dst, .dst = t->src, .ack = htonl(ntohl(t->seq) + 1), .off = 0x50, .flags = 0x14 };
    deliver(out, hl + sizeof(Tcp), addr->Network.IfIdx, addr->Network.SubIfIdx, v6);
    InterlockedIncrement64(&vpns[slot].blocked);
}

static DWORD tcp_owner(int family, UINT16 lport, UINT32 raddr, UINT16 rport) {
    DWORD pid = 0;
    for (int i = 0; i < 4 && !(pid = match_tcp_pid(family, lport, raddr, rport)); i++) Sleep(i ? 1 : 0);
    return pid;
}
// Windows' own DNS service counts while it repeats a chosen app's lookup over TCP.
static int tcp_slot(int family, UINT16 lport, UINT32 raddr, UINT16 rport, DWORD *owner) {
    DWORD pid = tcp_owner(family, lport, raddr, rport);
    if (owner) *owner = pid;
    if (!pid) return NO_VPN;
    return rport == 53 && pid == dns_service_pid() && now() < dns_tcp_until ? (int)dns_tcp_slot : match_pid(pid);
}
static int udp_slot(int family, UINT16 lport) {
    ULONGLONG t = now();
    if (!udp_known[lport].at || t - udp_known[lport].at > 2000) {
        DWORD pid = match_udp_pid(family, lport);
        if (pid || t - udp_known[lport].at > 10000) udp_known[lport].slot = pid ? match_pid(pid) : NO_VPN;
        udp_known[lport].at = t;
    }
    return udp_known[lport].slot;
}

static void turn_around(Ip4 *ip, WINDIVERT_ADDRESS *addr, UINT32 ifi, UINT32 sub) {
    UINT32 a = ip->src; ip->src = ip->dst; ip->dst = a;
    addr->Outbound = 0;
    addr->Network.IfIdx = ifi;
    addr->Network.SubIfIdx = sub;
}

static int on_tcp4(Ip4 *ip, Tcp *t, WINDIVERT_ADDRESS *addr) {
    UINT16 sp = ntohs(t->src), dp = ntohs(t->dst);
    if (!addr->Outbound) return DROP; // someone on the network knocking on the relay's port
    if (sp == relay_port) { // relay -> app
        AcquireSRWLockShared(&flow_lock);
        Flow *f = flow_find(ip->dst, dp);
        if (f) { t->src = htons(f->dport); turn_around(ip, addr, f->ifi, f->sub); }
        ReleaseSRWLockShared(&flow_lock);
        return f ? CHANGED : DROP;
    }
    if ((t->flags & 0x12) != 0x02) { // not a new connection
        int hit = 0;
        if (port_used[sp]) {
            AcquireSRWLockShared(&flow_lock);
            Flow *f = flow_find(ip->dst, sp);
            if (f && f->dport == dp) { t->dst = htons(relay_port); f->seen = now(); turn_around(ip, addr, f->ifi, f->sub); hit = 1; }
            ReleaseSRWLockShared(&flow_lock);
        }
        return hit ? CHANGED : PASS;
    }
    int local = is_local4(ip->dst);
    DWORD pid = 0;
    int slot = !local || (dp == 53 && ntohl(ip->dst) >> 24 != 127) ? tcp_slot(AF_INET, sp, ip->dst, dp, &pid) : NO_VPN;
    int chosen = slot != NO_VPN;
    if (chosen && !vpns[slot].addr) { refuse((UINT8 *)ip, t, addr, 0, slot); return DROP; }
    AcquireSRWLockExclusive(&flow_lock);
    Flow *f = flow_find(ip->dst, sp);
    if (chosen && !f && (f = calloc(1, sizeof *f))) {
        unsigned i = flow_slot(ip->dst, sp);
        f->raddr = ip->dst; f->lport = sp; f->next = flows[i]; flows[i] = f;
        port_used[sp] = 1;
        InterlockedIncrement64(&vpns[slot].conns);
    } else if (chosen && f && (f->accepted || f->dport != dp || f->slot != slot)) { f->gen++; f->accepted = 0; f->dead = 0; InterlockedIncrement64(&vpns[slot].conns); }
    if (f && chosen) {
        f->dport = dp; f->ifi = addr->Network.IfIdx; f->sub = addr->Network.SubIfIdx; f->seen = now();
        f->slot = slot;
        f->pid = pid;
        f->via = local ? dns_server(slot) : 0;
        t->dst = htons(relay_port);
        turn_around(ip, addr, f->ifi, f->sub);
    } else if (f) { f->dport = 0; f->gen++; f->accepted = 0; f->dead = 1; } // the port now belongs to another app
    ReleaseSRWLockExclusive(&flow_lock);
    return chosen ? (f ? CHANGED : DROP) : PASS;
}

static Assoc *new_assoc(UINT16 lport, int slot) { // with assoc_lock held
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    Assoc *a = NULL;
    u_long nb = 1;
    DWORD off = 0, got;
    if (s != INVALID_SOCKET && bind_to_vpn(s, slot) && !ioctlsocket(s, FIONBIO, &nb) && (a = calloc(1, sizeof *a))) {
        WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &off, sizeof off, NULL, 0, &got, NULL, NULL);
        a->s = s;
        a->lport = lport;
        a->slot = slot;
        a->epoch = vpns[slot].epoch;
        a->next = assocs;
        assocs = a;
        InterlockedIncrement64(&vpns[slot].conns);
    } else if (s != INVALID_SOCKET) closesocket(s);
    return a;
}

// Asks the VPN's DNS server instead of the one the packet was meant for.
static void dns_forward(const UINT8 *p, UINT len, const WINDIVERT_ADDRESS *addr, int slot) {
    int v6 = p[0] >> 4 == 6, made = 0;
    UINT hl = v6 ? sizeof(Ip6) : (p[0] & 15u) * 4, size = v6 ? 16 : 4;
    const UINT8 *me = v6 ? ((const Ip6 *)p)->src : (const UINT8 *)&((const Ip4 *)p)->src;
    const UINT8 *them = v6 ? ((const Ip6 *)p)->dst : (const UINT8 *)&((const Ip4 *)p)->dst;
    const Udp *u = (const Udp *)(p + hl);
    if (!vpns[slot].addr) { InterlockedIncrement64(&vpns[slot].blocked); return; }
    AcquireSRWLockExclusive(&assoc_lock);
    Assoc *a = assocs;
    while (a && !(a->dns && a->slot == slot && a->v6 == v6 && a->lport == ntohs(u->src) && !memcmp(a->me, me, size) && !memcmp(a->them, them, size))) a = a->next;
    if (!a && (a = new_assoc(ntohs(u->src), slot))) {
        a->dns = made = 1;
        a->v6 = v6;
        memcpy(a->me, me, size);
        memcpy(a->them, them, size);
    }
    if (a) {
        struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = dns_server(slot) };
        a->server = to.sin_addr.s_addr;
        a->ifi = addr->Network.IfIdx; a->sub = addr->Network.SubIfIdx; a->seen = now();
        if (InterlockedIncrement(&vpns[slot].dns_waiting) == 1) InterlockedExchange64(&vpns[slot].dns_since, (LONG64)now());
        sendto(a->s, (const char *)(u + 1), (int)(len - hl - sizeof *u), 0, (struct sockaddr *)&to, sizeof to);
    }
    ReleaseSRWLockExclusive(&assoc_lock);
    if (made) wake();
}
static void dns_decided(void *pkt, UINT len, void *addr, int slot) {
    if (slot != NO_VPN) dns_forward(pkt, len, addr, slot); else dv_send(divert, pkt, len, NULL, addr);
}

// A packet to port 53. Returns -1 to treat it like any other traffic.
static int on_dns(UINT8 *p, UINT len, UINT hl, int local, WINDIVERT_ADDRESS *addr) {
    const Udp *u = (const Udp *)(p + hl);
    char name[256];
    int v6 = p[0] >> 4 == 6;
    DWORD pid = match_udp_pid(v6 ? AF_INET6 : AF_INET, ntohs(u->src));
    if (!dns_name((const UINT8 *)(u + 1), len - hl - sizeof *u, name)) return -1;
    // The service repeats some lookups and may close the socket before the repeat gets here (pid 0).
    if (!pid || pid == dns_service_pid()) {
        if (dns_is_home_name(name) || !dns_watching()) return PASS;
        dns_hold(p, len, addr, sizeof *addr, name); // if too many are waiting, drop it: Windows asks again
        return DROP;
    }
    int slot = match_pid(pid);
    if (slot == NO_VPN || (!v6 && !local)) return -1; // not chosen, or going through the VPN as it is
    if (dns_is_home_name(name)) return PASS;
    dns_forward(p, len, addr, slot);
    return DROP;
}

static int on_udp4(Ip4 *ip, Udp *u, UINT avail, WINDIVERT_ADDRESS *addr) {
    UINT16 sp = ntohs(u->src);
    int slot = is_local4(ip->dst) ? NO_VPN : udp_slot(AF_INET, sp);
    if (slot == NO_VPN) return PASS;
    UINT len = ntohs(u->len);
    if (!vpns[slot].addr || len < sizeof *u || len > avail) { InterlockedIncrement64(&vpns[slot].blocked); return DROP; }
    int made = 0;
    AcquireSRWLockExclusive(&assoc_lock);
    Assoc *a = assocs;
    while (a && !(!a->dns && a->slot == slot && a->lport == sp && a->laddr == ip->src)) a = a->next;
    if (!a) {
        if ((a = new_assoc(sp, slot))) { a->laddr = ip->src; made = 1; }
    }
    if (a) {
        a->ifi = addr->Network.IfIdx; a->sub = addr->Network.SubIfIdx; a->seen = now();
        struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = u->dst, .sin_addr.s_addr = ip->dst };
        int n = sendto(a->s, (char *)(u + 1), (int)(len - sizeof *u), 0, (struct sockaddr *)&to, sizeof to);
        if (n > 0) InterlockedAdd64(&vpns[slot].bytes, n);
    } else InterlockedIncrement64(&vpns[slot].blocked);
    ReleaseSRWLockExclusive(&assoc_lock);
    if (made) wake();
    return DROP;
}

static int on_packet(UINT8 *p, UINT len, WINDIVERT_ADDRESS *addr) {
    if (len >= sizeof(Ip4) && p[0] >> 4 == 4) {
        Ip4 *ip = (Ip4 *)p;
        UINT hl = (ip->vihl & 15u) * 4;
        if (hl < sizeof(Ip4) || (ntohs(ip->frag) & 0x1FFF)) return PASS;
        if (ip->proto == IPPROTO_TCP && len >= hl + sizeof(Tcp)) return on_tcp4(ip, (Tcp *)(p + hl), addr);
        if (ip->proto == IPPROTO_UDP && len >= hl + sizeof(Udp) && addr->Outbound && ((Udp *)(p + hl))->dst == htons(53)) {
            int what = on_dns(p, len, hl, is_local4(ip->dst), addr);
            if (what >= 0) return what;
        }
        if (ip->proto == IPPROTO_UDP && len >= hl + sizeof(Udp) && addr->Outbound) return on_udp4(ip, (Udp *)(p + hl), len - hl, addr);
    } else if (len >= sizeof(Ip6) && p[0] >> 4 == 6) {
        Ip6 *ip = (Ip6 *)p;
        if (!addr->Outbound) return ip->next == IPPROTO_TCP ? DROP : PASS;
        if (ip->next == IPPROTO_UDP && len >= sizeof(Ip6) + sizeof(Udp) && ((Udp *)(ip + 1))->dst == htons(53)) {
            int what = on_dns(p, len, sizeof(Ip6), 0, addr);
            if (what >= 0) return what;
        }
        int dns6 = ip->next == IPPROTO_TCP && len >= sizeof(Ip6) + sizeof(Tcp) && ((Tcp *)(ip + 1))->dst == htons(53);
        if (is_local6(ip->dst) && !dns6) return PASS;
        if (ip->next == IPPROTO_TCP && len >= sizeof(Ip6) + sizeof(Tcp)) {
            Tcp *t = (Tcp *)(ip + 1);
            int slot = (t->flags & 0x12) == 0x02 ? tcp_slot(AF_INET6, ntohs(t->src), 0, ntohs(t->dst), NULL) : NO_VPN;
            if (slot == NO_VPN) return PASS;
            refuse(p, t, addr, 1, slot);
            return DROP;
        }
        if (ip->next == IPPROTO_UDP && len >= sizeof(Ip6) + sizeof(Udp)) {
            int slot = udp_slot(AF_INET6, ntohs(((Udp *)(ip + 1))->src));
            if (slot == NO_VPN) return PASS;
            InterlockedIncrement64(&vpns[slot].blocked);
            return DROP;
        }
    }
    return PASS;
}

static UINT packet_len(const UINT8 *p, UINT left) {
    UINT n = 0;
    if (left >= sizeof(Ip4) && p[0] >> 4 == 4) n = ntohs(((const Ip4 *)p)->len);
    else if (left >= sizeof(Ip6) && p[0] >> 4 == 6) n = ntohs(((const Ip6 *)p)->len) + sizeof(Ip6);
    return n && n <= left ? n : left;
}

#define BATCH 64
static DWORD WINAPI packet_main(void *unused) {
    (void)unused;
    const UINT cap = 4 * WINDIVERT_MTU_MAX;
    UINT8 *buf = malloc(cap);
    static WINDIVERT_ADDRESS addr[BATCH];
    while (buf && running) {
        UINT got = 0, addr_len = sizeof addr;
        if (!dv_recv(divert, buf, cap, &got, 0, addr, &addr_len, NULL)) {
            if (GetLastError() == ERROR_NO_DATA || !running) break;
            continue;
        }
        UINT count = addr_len / sizeof addr[0], in = 0, out = 0, kept = 0;
        for (UINT i = 0; i < count && in < got; i++) {
            UINT n = packet_len(buf + in, got - in);
            WINDIVERT_ADDRESS a = addr[i];
            int what = on_packet(buf + in, n, &a);
            if (what == CHANGED) dv_sums(buf + in, n, &a, 0);
            if (what != DROP) {
                if (out != in) memmove(buf + out, buf + in, n);
                addr[kept++] = a;
                out += n;
            }
            in += n;
        }
        if (kept && !dv_send_many(divert, buf, out, NULL, 0, addr, kept * sizeof addr[0], NULL) && kept > 1)
            for (UINT i = 0, at = 0; i < kept; i++) { // one bad packet must not take the others with it
                UINT n = packet_len(buf + at, out - at);
                dv_send(divert, buf + at, n, NULL, &addr[i]);
                at += n;
            }
    }
    free(buf);
    match_free_table();
    return 0;
}

// ---- relay ----

#define BUF 32768
#define MAX_CONNS 4096
typedef struct { int at, len; char data[BUF]; } Buf;
typedef struct { SOCKET s[2]; int connecting, eof[2], shut[2], dead; Buf in[2]; UINT32 raddr, gen; UINT16 lport; int slot; LONG epoch; DWORD pid; } Conn;
static Conn *conns[MAX_CONNS];
static int conn_count;

static void hang_up(SOCKET s, int rude) {
    if (s == INVALID_SOCKET) return;
    struct linger l = { 1, 0 };
    if (rude) setsockopt(s, SOL_SOCKET, SO_LINGER, (char *)&l, sizeof l);
    closesocket(s);
}
static void conn_free(Conn *c, int rude) {
    hang_up(c->s[0], rude);
    hang_up(c->s[1], rude);
    AcquireSRWLockExclusive(&flow_lock);
    Flow *f = flow_find(c->raddr, c->lport);
    if (f && f->gen == c->gen) f->dead = now();
    ReleaseSRWLockExclusive(&flow_lock);
    free(c);
}
static void accept_one(void) {
    struct sockaddr_in from;
    int n = sizeof from;
    SOCKET a = accept(listener, (struct sockaddr *)&from, &n);
    if (a == INVALID_SOCKET) return;
    UINT16 dport = 0;
    UINT32 via = 0;
    Conn *c = conn_count < MAX_CONNS ? calloc(1, sizeof *c) : NULL;
    if (c) {
        AcquireSRWLockExclusive(&flow_lock);
        Flow *f = flow_find(from.sin_addr.s_addr, ntohs(from.sin_port));
        if (f && !f->accepted && !f->dead) { f->accepted = 1; dport = f->dport; via = f->via; c->gen = f->gen; c->raddr = f->raddr; c->lport = f->lport; c->slot = f->slot; c->pid = f->pid; c->epoch = vpns[f->slot].epoch; }
        ReleaseSRWLockExclusive(&flow_lock);
    }
    if (!dport) { hang_up(a, 1); free(c); return; }
    SOCKET b = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    c->s[0] = a;
    c->s[1] = b;
    c->connecting = 1;
    u_long nb = 1;
    BOOL yes = TRUE;
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(dport), .sin_addr.s_addr = via ? via : from.sin_addr.s_addr };
    ioctlsocket(a, FIONBIO, &nb);
    setsockopt(a, IPPROTO_TCP, TCP_NODELAY, (char *)&yes, sizeof yes);
    if (b == INVALID_SOCKET || !bind_to_vpn(b, c->slot) || ioctlsocket(b, FIONBIO, &nb)) { conn_free(c, 1); return; }
    setsockopt(b, IPPROTO_TCP, TCP_NODELAY, (char *)&yes, sizeof yes);
    if (connect(b, (struct sockaddr *)&to, sizeof to) && WSAGetLastError() != WSAEWOULDBLOCK) { conn_free(c, 1); return; }
    conns[conn_count++] = c;
}

// Side `i` can be read into in[i]; in[i] is written to the other side.
static void conn_read(Conn *c, int i) {
    Buf *b = &c->in[i];
    if (!b->len) b->at = 0;
    else if (b->at + b->len == BUF) { memmove(b->data, b->data + b->at, b->len); b->at = 0; }
    int room = BUF - b->at - b->len;
    if (!room) return;
    int n = recv(c->s[i], b->data + b->at + b->len, room, 0);
    if (n > 0) { b->len += n; InterlockedAdd64(&vpns[c->slot].bytes, n); }
    else if (n == 0) c->eof[i] = 1;
    else if (WSAGetLastError() != WSAEWOULDBLOCK) c->dead = 1;
}
static void conn_write(Conn *c, int i) {
    Buf *b = &c->in[!i];
    if (!b->len) return;
    int n = send(c->s[i], b->data + b->at, b->len, 0);
    if (n > 0) { b->at += n; b->len -= n; }
    else if (WSAGetLastError() != WSAEWOULDBLOCK) c->dead = 1;
}
static int conn_wants(Conn *c, int i) {
    if (i && c->connecting) return POLLOUT;
    return (!c->eof[i] && c->in[i].len < BUF ? POLLIN : 0) | (c->in[!i].len ? POLLOUT : 0);
}
static void conn_event(Conn *c, int i, int ev) {
    if (c->dead) return;
    if (i && c->connecting) {
        if (ev & (POLLERR | POLLHUP | POLLNVAL)) { c->dead = 1; return; }
        if (ev & POLLOUT) c->connecting = 0;
    }
    if (ev & (POLLIN | POLLHUP | POLLERR) && !c->eof[i]) conn_read(c, i);
    if (!c->connecting) { conn_write(c, !i); if (ev & POLLOUT) conn_write(c, i); }
    for (int k = 0; k < 2 && !c->connecting; k++)
        if (c->eof[k] && !c->in[k].len && !c->shut[k]) { shutdown(c->s[!k], SD_SEND); c->shut[k] = 1; }
}

static void udp_reply(Assoc *a) {
    static UINT8 pkt[WINDIVERT_MTU_MAX];
    const UINT head = (a->v6 ? sizeof(Ip6) : sizeof(Ip4)) + sizeof(Udp);
    for (int i = 0; i < 64; i++) {
        struct sockaddr_in from;
        int fl = sizeof from;
        int n = recvfrom(a->s, (char *)pkt + head, 65535 - (int)head, 0, (struct sockaddr *)&from, &fl);
        if (n < 0) return;
        if (a->dns) {
            if (from.sin_addr.s_addr != a->server || from.sin_port != htons(53) || n < 12) continue;
            if (pkt[head + 2] & 2) { dns_tcp_slot = a->slot; dns_tcp_until = now() + 5000; }
            InterlockedExchange(&vpns[a->slot].dns_waiting, 0);
            if (a->v6) {
                Ip6 *o = (Ip6 *)pkt;
                *o = (Ip6){ .vtf = htonl(0x60000000), .len = htons((UINT16)(sizeof(Udp) + n)), .next = IPPROTO_UDP, .hop = 64 };
                memcpy(o->src, a->them, 16);
                memcpy(o->dst, a->me, 16);
                *(Udp *)(o + 1) = (Udp){ .src = htons(53), .dst = htons(a->lport), .len = o->len };
                deliver(pkt, head + n, a->ifi, a->sub, 1);
                continue;
            }
            memcpy(&from.sin_addr, a->them, 4);
            memcpy(&a->laddr, a->me, 4);
        }
        a->seen = now();
        *(Ip4 *)pkt = (Ip4){ .vihl = 0x45, .len = htons((UINT16)(head + n)), .ttl = 64, .proto = IPPROTO_UDP, .src = from.sin_addr.s_addr, .dst = a->laddr };
        *(Udp *)(pkt + sizeof(Ip4)) = (Udp){ .src = from.sin_port, .dst = htons(a->lport), .len = htons((UINT16)(sizeof(Udp) + n)) };
        deliver(pkt, head + n, a->ifi, a->sub, 0);
        InterlockedAdd64(&vpns[a->slot].bytes, n);
    }
}
static void assoc_sweep(int all) {
    ULONGLONG t = now();
    AcquireSRWLockExclusive(&assoc_lock);
    for (Assoc **p = &assocs; *p;) {
        Assoc *a = *p;
        if (all || a->epoch != vpns[a->slot].epoch || t - a->seen > (a->dns ? 15000u : 120000u)) { *p = a->next; closesocket(a->s); free(a); } else p = &a->next;
    }
    ReleaseSRWLockExclusive(&assoc_lock);
}

static DWORD WINAPI relay_main(void *unused) {
    (void)unused;
    enum { WHO_WAKE, WHO_LISTEN, WHO_UDP, WHO_CONN };
    static WSAPOLLFD fds[2 + 4096 + 2 * MAX_CONNS];
    static struct { UINT8 who, side; void *p; } who[2 + 4096 + 2 * MAX_CONNS];
    LONG seen = changes;
    ULONGLONG swept = now();
    while (running) {
        if (seen != changes) { // a VPN's address changed or went away: nothing may outlive it
            seen = changes;
            int recheck = InterlockedExchange(&moved, 0);
            for (int i = 0; i < conn_count;)
                if (conns[i]->epoch != vpns[conns[i]->slot].epoch || (recheck && match_pid(conns[i]->pid) != conns[i]->slot)) { conn_free(conns[i], 1); conns[i] = conns[--conn_count]; } else i++;
            assoc_sweep(0);
        }
        int n = 0;
#define WATCH(sock, ev, w, sd, ptr) (fds[n] = (WSAPOLLFD){ .fd = (sock), .events = (SHORT)(ev) }, who[n].who = (w), who[n].side = (UINT8)(sd), who[n].p = (ptr), n++)
        WATCH(wake_rx, POLLIN, WHO_WAKE, 0, NULL);
        WATCH(listener, POLLIN, WHO_LISTEN, 0, NULL);
        AcquireSRWLockShared(&assoc_lock);
        for (Assoc *a = assocs; a && n < 4098; a = a->next) WATCH(a->s, POLLIN, WHO_UDP, 0, a);
        ReleaseSRWLockShared(&assoc_lock);
        for (int i = 0; i < conn_count; i++)
            for (int k = 0; k < 2; k++) {
                int ev = conn_wants(conns[i], k);
                if (ev) WATCH(conns[i]->s[k], ev, WHO_CONN, k, conns[i]);
            }
        int got = WSAPoll(fds, (ULONG)n, 1000);
        if (!running) break;
        for (int i = 0; got > 0 && i < n; i++) {
            if (!fds[i].revents) continue;
            char junk[64];
            switch (who[i].who) {
                case WHO_WAKE: while (recv(wake_rx, junk, sizeof junk, 0) > 0) {} break;
                case WHO_LISTEN: accept_one(); break;
                case WHO_UDP: udp_reply(who[i].p); break; // only this thread frees associations
                case WHO_CONN: conn_event(who[i].p, who[i].side, fds[i].revents); break;
            }
        }
        for (int i = 0; i < conn_count;) {
            Conn *c = conns[i];
            int done = c->eof[0] && c->eof[1] && !c->in[0].len && !c->in[1].len;
            if (c->dead || done) { conn_free(c, c->dead); conns[i] = conns[--conn_count]; } else i++;
        }
        if (now() - swept > 10000) { swept = now(); assoc_sweep(0); flow_sweep(0); }
    }
    while (conn_count) conn_free(conns[--conn_count], 1);
    assoc_sweep(1);
    return 0;
}

// ---- setup ----

static int driver_running(int stop) {
    int yes = 0;
    SC_HANDLE m = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    SC_HANDLE s = m ? OpenServiceW(m, L"WinDivert", SERVICE_QUERY_STATUS | SERVICE_STOP) : NULL;
    SERVICE_STATUS st;
    if (s) yes = QueryServiceStatus(s, &st) && st.dwCurrentState == SERVICE_RUNNING;
    if (s && stop) ControlService(s, SERVICE_CONTROL_STOP, &st);
    if (s) CloseServiceHandle(s);
    if (m) CloseServiceHandle(m);
    return yes;
}

// Windows Firewall would block the turned-around packets, so allow them in to this program's relay
// port while it runs. on_tcp4 drops anything that really comes from the network.
static void firewall(int add) {
    wchar_t sys[MAX_PATH], exe[MAX_PATH], cmd[1200];
    GetSystemDirectoryW(sys, MAX_PATH);
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (add) swprintf(cmd, 1200, L"\"%ls\\netsh.exe\" advfirewall firewall add rule name=\"OpenXNode relay\" dir=in action=allow protocol=TCP localport=%u program=\"%ls\"", sys, relay_port, exe);
    else swprintf(cmd, 1200, L"\"%ls\\netsh.exe\" advfirewall firewall delete rule name=\"OpenXNode relay\"", sys);
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return;
    WaitForSingleObject(pi.hProcess, 10000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

static int load_divert(void) {
    static HMODULE dll;
    wchar_t path[MAX_PATH + 16];
    if (dll) return 1;
    GetModuleFileNameW(NULL, path, MAX_PATH);
    wchar_t *slash = wcsrchr(path, L'\\');
    wcscpy(slash ? slash + 1 : path, L"WinDivert.dll");
    if (!(dll = LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR))) return 0;
#define GET(var, name) (var = (__typeof__(var))(void *)GetProcAddress(dll, name))
    return GET(dv_open, "WinDivertOpen") && GET(dv_recv, "WinDivertRecvEx") && GET(dv_send_many, "WinDivertSendEx") && GET(dv_send, "WinDivertSend")
        && GET(dv_shutdown, "WinDivertShutdown") && GET(dv_close, "WinDivertClose") && GET(dv_param, "WinDivertSetParam") && GET(dv_sums, "WinDivertHelperCalcChecksums");
}

static int open_sockets(void) {
    struct sockaddr_in any = { .sin_family = AF_INET }, me = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    int n = sizeof me;
    u_long nb = 1;
    BOOL yes = TRUE;
    listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    wake_rx = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    wake_tx = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (listener == INVALID_SOCKET || wake_rx == INVALID_SOCKET || wake_tx == INVALID_SOCKET) return 0;
    setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (char *)&yes, sizeof yes);
    if (bind(wake_rx, (struct sockaddr *)&me, sizeof me) || getsockname(wake_rx, (struct sockaddr *)&me, &n)) return 0;
    if (connect(wake_tx, (struct sockaddr *)&me, sizeof me) || ioctlsocket(wake_rx, FIONBIO, &nb)) return 0;
    n = sizeof any;
    if (bind(listener, (struct sockaddr *)&any, sizeof any) || listen(listener, SOMAXCONN) || ioctlsocket(listener, FIONBIO, &nb)) return 0;
    if (getsockname(listener, (struct sockaddr *)&any, &n)) return 0;
    relay_port = ntohs(any.sin_port);
    return 1;
}

static void route_stop(void);
static int route_start(char *err, size_t cap) {
    dns_tcp_until = 0;
    memset(udp_known, 0, sizeof udp_known);
    if (!load_divert()) { snprintf(err, cap, "WinDivert.dll is missing. Keep it in the same folder as this app."); return 1; }
    if (!open_sockets()) { snprintf(err, cap, "Could not open the local relay."); route_stop(); return 1; }
    firewall(0);
    firewall(1);
    char filter[160];
    snprintf(filter, sizeof filter, "!loopback and ((outbound and (tcp or udp)) or (inbound and tcp.DstPort == %u))", relay_port);
    driver_was_running = driver_running(0);
    divert = dv_open(filter, WINDIVERT_LAYER_NETWORK, 0, 0);
    if (divert == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        if (e == ERROR_ACCESS_DENIED) snprintf(err, cap, "Windows did not allow the traffic driver. Run this app as administrator.");
        else if (e == ERROR_FILE_NOT_FOUND) snprintf(err, cap, "WinDivert64.sys is missing. Your antivirus may have removed it.");
        else snprintf(err, cap, "The traffic driver could not start (error %lu). Antivirus or Memory Integrity may be blocking it.", e);
        route_stop();
        return 1;
    }
    dv_param(divert, WINDIVERT_PARAM_QUEUE_LENGTH, WINDIVERT_PARAM_QUEUE_LENGTH_MAX);
    dv_param(divert, WINDIVERT_PARAM_QUEUE_SIZE, WINDIVERT_PARAM_QUEUE_SIZE_MAX);
    running = 1;
    relay_thread = CreateThread(NULL, 0, relay_main, NULL, 0, NULL);
    packet_thread = CreateThread(NULL, 0, packet_main, NULL, 0, NULL);
    if (packet_thread) SetThreadPriority(packet_thread, THREAD_PRIORITY_HIGHEST);
    dns_start(dns_decided); // if this fails, at_start's status text says so
    if (!relay_thread || !packet_thread) { snprintf(err, cap, "Could not start the relay."); route_stop(); return 1; }
    return 0;
}

static void route_stop(void) {
    running = 0;
    if (divert != INVALID_HANDLE_VALUE) dv_shutdown(divert, WINDIVERT_SHUTDOWN_BOTH);
    wake();
    dns_stop();
    HANDLE *threads[] = { &packet_thread, &relay_thread };
    for (int i = 0; i < 2; i++)
        if (*threads[i]) { WaitForSingleObject(*threads[i], INFINITE); CloseHandle(*threads[i]); *threads[i] = NULL; }
    if (divert != INVALID_HANDLE_VALUE) {
        dv_close(divert);
        divert = INVALID_HANDLE_VALUE;
        if (!driver_was_running) driver_running(1); // unload it, since some games refuse to run beside it
    }
    SOCKET *socks[] = { &listener, &wake_rx, &wake_tx };
    for (int i = 0; i < 3; i++) if (*socks[i] != INVALID_SOCKET) { closesocket(*socks[i]); *socks[i] = INVALID_SOCKET; }
    flow_sweep(1);
    if (relay_port) firewall(0);
    relay_port = 0;
}

void route_recheck(void) {
    memset(udp_known, 0, sizeof udp_known);
    InterlockedExchange(&moved, 1);
    InterlockedIncrement(&changes);
    wake();
}

int route_join(int slot, char *err, size_t cap) {
    AcquireSRWLockExclusive(&users_lock);
    vpns[slot].addr = vpns[slot].ifi = vpns[slot].dns = vpns[slot].dns_waiting = 0;
    vpns[slot].conns = vpns[slot].bytes = vpns[slot].blocked = 0;
    int failed = !users && route_start(err, cap);
    if (!failed) users++;
    ReleaseSRWLockExclusive(&users_lock);
    return failed;
}

void route_leave(int slot) {
    route_set_vpn(slot, 0, 0);
    AcquireSRWLockExclusive(&users_lock);
    if (!--users) route_stop();
    ReleaseSRWLockExclusive(&users_lock);
}
