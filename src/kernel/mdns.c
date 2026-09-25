// SmolOS — mDNS responder (RFC 6762), v5.5.
//
// Answers "<computer name>.local" (A record) on the LAN, so a new Server
// edition can be opened as http://smolos.local:5000 before anyone knows
// its address. The name is the computer name in lower case with anything
// but letters, digits and '-' turned into '-'. Before using a name it is
// probed three times (another computer answering means it is taken:
// "-2", "-3", ... is added), then announced twice; it is announced again
// when the address changes. Queries are answered once a second at most
// (per RFC 6762 §6), legacy unicast queries (from a port other than 5353)
// get a unicast answer with the question repeated.
//
// Conflicts (RFC 6762 §8.2, §9): an answer from another computer for our
// name while we use it makes us probe the same name again; only an answer
// to that probe gives the name up (before v5.5 one forged packet renamed
// the server). Two computers probing for one name at once: the one whose
// address is lexicographically later goes on, the other waits a second
// and probes again. After 15 conflicts in 10 seconds probes are 5
// seconds apart (§8.1). UDP port 5353 is the kernel's (sys_bind refuses
// it to programs).
//
// Only questions for our own name are answered: nothing is ever sent for
// other names, and answers other computers send are only read for our
// name (to notice a conflict). Only packets from this link count (RFC
// 6762 §11: our subnet, or 169.254/16): a unicast packet routed here from
// another network could otherwise read the name or force a rename.
// Unicast answers are limited to 5 a second, so spoofed questions cannot
// make this server flood someone else.
#include "kernel.h"
#include "net_own.h"          // v5.6 Phase 4: the gates to the network's core
#include "net.h"
#include "socket.h"
#include "netcfg.h"

#define MDNS_PORT  5353
#define MDNS_GROUP 0xE00000FBu
#define TTL_HOST   120

static volatile int g_on, g_registered, g_task;
static char g_name[80];               // "smolos.local"
static char g_label[64];              // "smolos"
static int  g_suffix;                 // 0, 2, 3, ... after conflicts
enum { M_OFF, M_PROBE, M_ANNOUNCE, M_RUN };
static volatile int g_state;
static int g_step;
static uint64_t g_next;
static volatile int g_conflict;       // another computer answered for our name
static volatile int g_defer;          // another computer probing for it at the same time wins the tie-break
static uint32_t g_announced_ip;
static uint64_t g_conflict_t[15];     // when the last 15 conflicts were (RFC 6762 §8.1)
static int g_conflict_i;
static int g_port_warned;
static uint64_t g_last_answer;
static uint64_t g_uni_sec;
static int g_uni_n;

#define UNICAST_PER_SEC 5
static int unicast_ok(void) {
    uint64_t sec = pit_ticks() / 100;
    if (sec != g_uni_sec) { g_uni_sec = sec; g_uni_n = 0; }
    return g_uni_n++ < UNICAST_PER_SEC;
}

extern const char *setup_computer_name(void);
extern int net_send_udp_mcast(uint32_t group, uint16_t sport, uint16_t dport, const void *data, uint16_t len);

static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

static void make_name(void) {
    const char *cn = setup_computer_name();
    int n = 0;
    for (const char *p = cn; *p && n < 50; p++) {
        char c = lower(*p);
        g_label[n++] = ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) ? c : '-';
    }
    while (n && g_label[n - 1] == '-') n--;
    g_label[n] = 0;
    int s = 0;
    while (g_label[s] == '-') s++;
    if (s) memmove(g_label, g_label + s, strlen(g_label + s) + 1);
    if (!g_label[0]) strcpy(g_label, "smolos");
    if (g_suffix) {
        int l = (int)strlen(g_label);
        if (l > 50) l = 50;
        ksnprintf(g_label + l, sizeof(g_label) - (size_t)l, "-%d", g_suffix);
    }
    ksnprintf(g_name, sizeof(g_name), "%s.local", g_label);
}

const char *mdns_name(void) { return g_name[0] ? g_name : "smolos.local"; }

// ---- wire format ----
static int put_name(uint8_t *p, int cap) {
    int n = 0, l = (int)strlen(g_label);
    if (l + 8 > cap) return -1;
    p[n++] = (uint8_t)l; memcpy(p + n, g_label, (size_t)l); n += l;
    p[n++] = 5; memcpy(p + n, "local", 5); n += 5;
    p[n++] = 0;
    return n;
}
static int put_a(uint8_t *p, int cap, uint32_t ip, uint32_t ttl, int flush) {
    int n = put_name(p, cap);
    if (n < 0 || n + 14 > cap) return -1;
    p[n++] = 0; p[n++] = 1;                                  // A
    p[n++] = flush ? 0x80 : 0; p[n++] = 1;                   // IN (+ cache flush)
    p[n++] = (uint8_t)(ttl >> 24); p[n++] = (uint8_t)(ttl >> 16); p[n++] = (uint8_t)(ttl >> 8); p[n++] = (uint8_t)ttl;
    p[n++] = 0; p[n++] = 4;
    p[n++] = (uint8_t)(ip >> 24); p[n++] = (uint8_t)(ip >> 16); p[n++] = (uint8_t)(ip >> 8); p[n++] = (uint8_t)ip;
    return n;
}

static void send_answer(uint32_t to_ip, uint16_t to_port, uint16_t id, int with_question) {
    uint32_t ip = net_local_ip();
    if (!ip) return;
    uint8_t pkt[256];
    memset(pkt, 0, 12);
    pkt[0] = (uint8_t)(id >> 8); pkt[1] = (uint8_t)id;
    pkt[2] = 0x84;                                           // response, authoritative
    int n = 12;
    int legacy = to_port != MDNS_PORT;
    if (with_question) {
        pkt[5] = 1;
        int k = put_name(pkt + n, (int)sizeof(pkt) - n);
        if (k < 0) return;
        n += k;
        pkt[n++] = 0; pkt[n++] = 1; pkt[n++] = 0; pkt[n++] = 1;
    }
    pkt[7] = 1;
    int k = put_a(pkt + n, (int)sizeof(pkt) - n, ip, legacy ? 10 : TTL_HOST, !legacy);
    if (k < 0) return;
    n += k;
    if (to_ip) net_send_udp(to_ip, MDNS_PORT, to_port, pkt, (uint16_t)n);
    else net_send_udp_mcast(MDNS_GROUP, MDNS_PORT, MDNS_PORT, pkt, (uint16_t)n);
}

static void send_probe(void) {
    uint32_t ip = net_local_ip();
    if (!ip) return;
    uint8_t pkt[256];
    memset(pkt, 0, 12);
    pkt[5] = 1;                                              // one question
    pkt[9] = 1;                                              // one authority record: what we want
    int n = 12;
    int k = put_name(pkt + n, (int)sizeof(pkt) - n);
    if (k < 0) return;
    n += k;
    pkt[n++] = 0; pkt[n++] = 255;                            // ANY
    pkt[n++] = 0x80; pkt[n++] = 1;                           // IN, unicast answer please
    k = put_a(pkt + n, (int)sizeof(pkt) - n, ip, TTL_HOST, 0);
    if (k < 0) return;
    n += k;
    net_send_udp_mcast(MDNS_GROUP, MDNS_PORT, MDNS_PORT, pkt, (uint16_t)n);
}

// Read a (possibly compressed) name at *off; compare it with ours.
// Returns 1 = ours, 0 = another name, -1 = malformed. *off moves past it.
static int name_is_ours(const uint8_t *p, uint32_t len, uint32_t *off) {
    char nm[160];
    int n = 0, jumped = 0, hops = 0;
    uint32_t o = *off, end = 0;
    for (;;) {
        if (o >= len) return -1;
        uint8_t l = p[o];
        if ((l & 0xC0) == 0xC0) {
            if (o + 1 >= len || ++hops > 16) return -1;
            if (!jumped) end = o + 2;
            jumped = 1;
            o = ((uint32_t)(l & 0x3F) << 8) | p[o + 1];
            continue;
        }
        if (l & 0xC0) return -1;
        if (l == 0) { if (!jumped) end = o + 1; break; }
        if (o + 1 + l > len || n + l + 1 >= (int)sizeof(nm)) return -1;
        if (n) nm[n++] = '.';
        for (int i = 0; i < l; i++) nm[n++] = lower((char)p[o + 1 + i]);
        o += 1 + l;
    }
    nm[n] = 0;
    *off = end;
    char want[80];
    int w = 0;
    for (const char *q = g_name; *q && w < 79; q++) want[w++] = lower(*q);
    want[w] = 0;
    return !strcmp(nm, want);
}

static void rx(uint32_t src_ip, uint16_t sport, const uint8_t *p, uint32_t len, void *user) {
    (void)user;
    if (!g_on || len < 12 || !g_name[0]) return;
    uint32_t mine = net_local_ip(), mask = net_subnet();
    if (src_ip == mine) return;                              // our own multicast, looped back
    int link_local = (src_ip & 0xFFFF0000u) == 0xA9FE0000u;  // 169.254/16
    if (!link_local && (!mask || (src_ip & mask) != (mine & mask))) return;   // not from this link
    uint16_t id = (uint16_t)((p[0] << 8) | p[1]);
    int response = p[2] & 0x80;
    uint32_t qd = (uint32_t)((p[4] << 8) | p[5]), an = (uint32_t)((p[6] << 8) | p[7]);
    uint32_t ns = (uint32_t)((p[8] << 8) | p[9]);
    uint32_t off = 12;
    if (response) {
        // someone else answering for our name with another address = conflict
        for (uint32_t i = 0; i < qd && i < 16; i++) {          // (responses rarely repeat questions)
            if (name_is_ours(p, len, &off) < 0 || off + 4 > len) return;
            off += 4;
        }
        for (uint32_t i = 0; i < an && i < 32; i++) {
            int ours = name_is_ours(p, len, &off);
            if (ours < 0 || off + 10 > len) return;
            uint16_t type = (uint16_t)((p[off] << 8) | p[off + 1]);
            uint16_t rdlen = (uint16_t)((p[off + 8] << 8) | p[off + 9]);
            off += 10;
            if (off + rdlen > len) return;
            if (ours == 1 && type == 1 && rdlen == 4) {
                uint32_t a = ((uint32_t)p[off] << 24) | ((uint32_t)p[off + 1] << 16) | ((uint32_t)p[off + 2] << 8) | p[off + 3];
                if (a != net_local_ip()) g_conflict = 1;
            }
            off += rdlen;
        }
        return;
    }
    if ((p[2] & 0x78) != 0) return;                          // standard queries only
    int want = 0, unicast = 0;
    for (uint32_t i = 0; i < qd && i < 16; i++) {
        int ours = name_is_ours(p, len, &off);
        if (ours < 0 || off + 4 > len) return;
        uint16_t qt = (uint16_t)((p[off] << 8) | p[off + 1]);
        uint16_t qc = (uint16_t)((p[off + 2] << 8) | p[off + 3]);
        off += 4;
        if (ours == 1 && (qt == 1 || qt == 255) && ((qc & 0x7FFF) == 1 || (qc & 0x7FFF) == 255)) {
            want = 1;
            if (qc & 0x8000) unicast = 1;
        }
    }
    // a probe from someone else for our name while we probe too (RFC 6762
    // §8.2): the address it proposes (its authority record) against ours;
    // the lexicographically later one goes on, the other waits a second
    // and probes again
    if (want && ns && g_state == M_PROBE) {
        for (uint32_t i = 0; i < an + ns && i < 32; i++) {
            int ours = name_is_ours(p, len, &off);
            if (ours < 0 || off + 10 > len) return;
            uint16_t type = (uint16_t)((p[off] << 8) | p[off + 1]);
            uint16_t rdlen = (uint16_t)((p[off + 8] << 8) | p[off + 9]);
            off += 10;
            if (off + rdlen > len) return;
            if (i >= an && ours == 1 && type == 1 && rdlen == 4) {
                uint32_t a = ((uint32_t)p[off] << 24) | ((uint32_t)p[off + 1] << 16) | ((uint32_t)p[off + 2] << 8) | p[off + 3];
                if (a > net_local_ip()) g_defer = 1;
            }
            off += rdlen;
        }
        return;
    }
    if (!want || g_state != M_RUN) return;
    if (sport != MDNS_PORT) { if (unicast_ok()) send_answer(src_ip, sport, id, 1); return; }   // legacy unicast resolver
    if (unicast) { if (unicast_ok()) send_answer(src_ip, MDNS_PORT, 0, 0); return; }
    uint64_t now = pit_ticks();
    if (g_last_answer && now - g_last_answer < 100) return;  // once a second per record
    g_last_answer = now;
    send_answer(0, MDNS_PORT, 0, 0);
}

static void start_probe(void) {
    make_name();
    g_state = M_PROBE; g_step = 0; g_conflict = 0;
    g_next = pit_ticks() + 25 + rand32() % 25;               // 250-500 ms, then every 250 ms
}

// RFC 6762 §8.1: after 15 conflicts in 10 seconds, 5 seconds between probes
static int conflict_flood(uint64_t now) {
    g_conflict_t[g_conflict_i] = now;
    g_conflict_i = (g_conflict_i + 1) % 15;
    uint64_t oldest = g_conflict_t[g_conflict_i];            // the 15th most recent
    return oldest && now - oldest < 1000;
}

// One round of the responder (every 50 ms): probe, announce, and conflicts.
static void step(void) {
    uint32_t ip = net_local_ip();
    if (!ip) { g_state = M_OFF; return; }
    if (g_state == M_OFF || (g_state == M_RUN && ip != g_announced_ip)) start_probe();
    uint64_t now = pit_ticks();
    if (g_conflict) {
        // answered while we probe: the name is someone else's. Answered
        // while we use it: probe the same name again (§9); it is given up
        // only if that probe is answered too
        int taken = g_state == M_PROBE;
        int slow = conflict_flood(now);
        if (taken) {
            kprintf("[mdns] another computer uses %s\n", g_name);
            g_suffix = g_suffix ? g_suffix + 1 : 2;
            if (g_suffix > 99) g_suffix = 2;
        } else {
            kprintf("[mdns] another computer answered for %s: checking the name again\n", g_name);
        }
        start_probe();
        g_defer = 0;
        if (slow) g_next = now + 500;
        return;
    }
    if (g_defer) {                                           // lost a tie-break: probe again in a second
        g_defer = 0;
        start_probe();
        g_next = now + 100;
        return;
    }
    if (now < g_next) return;
    if (g_state == M_PROBE) {
        if (g_step < 3) { send_probe(); g_step++; g_next = now + 25; }
        else { g_state = M_ANNOUNCE; g_step = 0; g_next = now; }
    } else if (g_state == M_ANNOUNCE) {
        send_answer(0, MDNS_PORT, 0, 0);
        if (++g_step >= 2) {
            g_state = M_RUN; g_announced_ip = ip;
            char ips[20]; net_ip_str(ip, ips, sizeof(ips));
            kprintf("[mdns] answering %s -> %s\n", g_name, ips);
        }
        g_next = now + 100;
    }
}

static void mdns_task(void *arg) {
    (void)arg;
    for (;;) {
        task_sleep_ms(50);
        if (!g_on) {
            if (g_registered) { udp_unregister(MDNS_PORT); g_registered = 0; }
            g_state = M_OFF;
            continue;
        }
        if (!g_registered) {
            if (udp_register(MDNS_PORT, rx, 0) < 0) {
                if (!g_port_warned) { g_port_warned = 1; kprintf("[mdns] UDP port 5353 is in use: .local names are not answered\n"); }
                task_sleep_ms(2000);
                continue;
            }
            g_registered = 1;
        }
        step();
    }
}

void mdns_set_enabled(int on) {
    NET_GATE_V(mdns_set_enabled(on));
    make_name();
    g_on = on ? 1 : 0;
    if (!g_on) { g_state = M_OFF; return; }
    if (!g_task) {
        g_task = 1;
        if (!task_spawn_kernel_on("mdns", mdns_task, 0, net_core())) { g_task = 0; kprintf("[mdns] cannot start its task\n"); }
    }
}

void mdns_name_changed(void) {
    NET_GATE_V(mdns_name_changed());
    g_suffix = 0;
    if (g_on) { g_state = M_OFF; make_name(); }
}
