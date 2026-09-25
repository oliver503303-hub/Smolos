// Host-side fuzz/robustness harness for src/kernel/mdns.c (v5.5).
//
// The mDNS responder answers UDP packets from anyone on the LAN, in the
// kernel. This compiles the real mdns.c on the host with stubbed network
// calls and feeds its packet handler (rx) random and mutated packets
// under AddressSanitizer + UBSan: every packet sits in a malloc of
// exactly its length, so a read past its end is a report. It also
// checks what it answers:
//
//   - a query for our name gets an A record with our address, one for
//     another name gets nothing;
//   - compression pointer loops, pointers past the end and overlong
//     names are refused;
//   - a query from outside our subnet gets no answer (RFC 6762 §11);
//   - unicast answers are rate limited like multicast ones (a spoofed
//     flood does not turn the server into a reflector);
//   - every packet sent is a well-formed answer (or one of our probes),
//     at most 256 bytes;
//   - long computer names and "-NN" suffixes still fit;
//   - conflicts as RFC 6762 §8-9 says: an answer for our name while we
//     use it only makes us probe it again, an answer to that probe gives
//     it up ("-2"), the tie-break between two probes, and 5 s between
//     probes after 15 conflicts in 10 s.
//
//   gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
//       -Iinclude -Isrc/kernel tools/fuzz_mdns.c -o build/fuzz_mdns
//   build/fuzz_mdns [iterations] [seed]
//
// Not part of the kernel build.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>

// ---- stubs for the kernel symbols mdns.c needs ----
static uint64_t g_ticks = 1000;
uint64_t pit_ticks(void) { return g_ticks; }
uint32_t rand32(void) { return (uint32_t)rand() ^ ((uint32_t)rand() << 16); }
void kprintf(const char *fmt, ...) { (void)fmt; }
int ksnprintf(char *out, size_t cap, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(out, cap, fmt, ap);
    va_end(ap);
    return n < 0 ? 0 : (n >= (int)cap ? (int)cap - 1 : n);
}
void net_ip_str(uint32_t ip, char *out, int cap) {
    snprintf(out, cap, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
}
#define OUR_IP   0x0A00020Fu                  // 10.0.2.15/24
#define OUR_MASK 0xFFFFFF00u
uint32_t net_local_ip(void) { return OUR_IP; }
uint32_t net_subnet(void) { return OUR_MASK; }

static long g_sent, g_sent_unicast, g_bad;
static uint8_t g_last[512]; static int g_last_len; static uint32_t g_last_to;
static void check_answer(const void *data, uint16_t len) {
    const uint8_t *p = data;
    if (len > 256 || len < 12 + 2 + 10 + 4) { printf("FAIL: answer of %u bytes\n", len); g_bad++; return; }
    if (!(p[2] & 0x80)) {
        // one of our probes (the responder's rounds): one question, no
        // answer, our proposed record in the authority section
        if (p[5] != 1 || p[7] != 0 || p[9] != 1) { printf("FAIL: a query that is not a probe\n"); g_bad++; }
        return;
    }
    memcpy(g_last, data, len); g_last_len = len;
}
int net_send_udp(uint32_t dst_ip, uint16_t src_port, uint16_t dst_port, const void *data, uint16_t len) {
    (void)src_port; (void)dst_port;
    g_sent++; g_sent_unicast++; g_last_to = dst_ip;
    check_answer(data, len);
    return len;
}
int net_send_udp_mcast(uint32_t group, uint16_t sport, uint16_t dport, const void *data, uint16_t len) {
    (void)group; (void)sport; (void)dport;
    g_sent++; g_last_to = 0;
    check_answer(data, len);
    return len;
}
typedef void (*udp_cb_t)(uint32_t src_ip, uint16_t src_port, const uint8_t *data, uint32_t len, void *user);
int udp_register(uint16_t port, udp_cb_t cb, void *user) { (void)port; (void)cb; (void)user; return 0; }
void udp_unregister(uint16_t port) { (void)port; }
typedef struct task task_t;
static int g_fake_task;
task_t *task_spawn_kernel(const char *name, void (*entry)(void *), void *arg) { (void)name; (void)entry; (void)arg; return (task_t *)&g_fake_task; }
void task_sleep_ms(uint32_t ms) { (void)ms; }
static char g_computer[64] = "SmolOS";
const char *setup_computer_name(void) { return g_computer; }

#include "../src/kernel/mdns.c"

static uint64_t g_rng = 0x9E3779B97F4A7C15ull;
static uint32_t rn(uint32_t n) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return n ? (uint32_t)(g_rng % n) : 0; }

// a query: header + questions for the given dotted names
static int build_query(uint8_t *p, int cap, const char *const *names, int nq, uint16_t qtype, uint16_t qclass, int response) {
    memset(p, 0, 12);
    p[2] = response ? 0x84 : 0;
    p[4] = (uint8_t)(nq >> 8); p[5] = (uint8_t)nq;
    int n = 12;
    for (int q = 0; q < nq; q++) {
        const char *s = names[q];
        while (*s) {
            const char *dot = strchr(s, '.');
            int l = dot ? (int)(dot - s) : (int)strlen(s);
            if (n + 1 + l + 6 > cap) return n;
            p[n++] = (uint8_t)l; memcpy(p + n, s, (size_t)l); n += l;
            s += l; if (*s == '.') s++;
        }
        p[n++] = 0;
        p[n++] = (uint8_t)(qtype >> 8); p[n++] = (uint8_t)qtype; p[n++] = (uint8_t)(qclass >> 8); p[n++] = (uint8_t)qclass;
    }
    return n;
}

// deliver one packet in an exact-size allocation
static void deliver(uint32_t src, uint16_t sport, const uint8_t *data, int len) {
    uint8_t *copy = malloc(len > 0 ? (size_t)len : 1);
    memcpy(copy, data, (size_t)(len > 0 ? len : 0));
    rx(src, sport, copy, (uint32_t)len, 0);
    free(copy);
}

static long passed, failed;
static void ok(const char *what, int cond) {
    if (cond) passed++; else { failed++; printf("FAIL: %s\n", what); }
}

static void semantic_checks(void) {
    uint8_t p[512];
    const char *ours[] = { "smolos.local" }, *other[] = { "printer.local" }, *upper[] = { "SMOLOS.Local" };
    uint32_t lan = 0x0A000205u, far = 0xC0A80105u;         // 10.0.2.5, 192.168.1.5
    g_state = M_RUN;
    // a multicast query for our name: answered (multicast), A = our address
    long s0 = g_sent; g_ticks += 1000;
    int n = build_query(p, sizeof(p), ours, 1, 1, 1, 0);
    deliver(lan, 5353, p, n);
    ok("a query for our name is answered", g_sent == s0 + 1);
    ok("the answer carries our address", g_last_len >= 4 && (uint32_t)((g_last[g_last_len - 4] << 24) | (g_last[g_last_len - 3] << 16) |
        (g_last[g_last_len - 2] << 8) | g_last[g_last_len - 1]) == OUR_IP);
    // the same name in capitals
    s0 = g_sent; g_ticks += 1000;
    n = build_query(p, sizeof(p), upper, 1, 1, 1, 0);
    deliver(lan, 5353, p, n);
    ok("names are compared without case", g_sent == s0 + 1);
    // another name: nothing
    s0 = g_sent; g_ticks += 1000;
    n = build_query(p, sizeof(p), other, 1, 1, 1, 0);
    deliver(lan, 5353, p, n);
    ok("a query for another name is not answered", g_sent == s0);
    // off-link: nothing (RFC 6762 section 11)
    s0 = g_sent; g_ticks += 1000;
    n = build_query(p, sizeof(p), ours, 1, 1, 1, 0);
    deliver(far, 5353, p, n);
    deliver(far, 40000, p, n);
    n = build_query(p, sizeof(p), ours, 1, 1, 0x8001, 0);
    deliver(far, 5353, p, n);
    ok("queries from outside the subnet are not answered", g_sent == s0);
    // legacy unicast (another source port): answered to that port, question repeated
    s0 = g_sent; g_ticks += 1000;
    n = build_query(p, sizeof(p), ours, 1, 1, 1, 0);
    p[0] = 0x12; p[1] = 0x34;
    deliver(lan, 40000, p, n);
    ok("a legacy unicast query gets a unicast answer with its id and the question",
       g_sent == s0 + 1 && g_last_to == lan && g_last[0] == 0x12 && g_last[1] == 0x34 && g_last[5] == 1);
    // a flood of spoofed unicast queries: rate limited
    s0 = g_sent; g_ticks += 1000;
    for (int i = 0; i < 200; i++) { n = build_query(p, sizeof(p), ours, 1, 1, 0x8001, 0); deliver(lan + (uint32_t)i % 50, 5353, p, n); }
    for (int i = 0; i < 200; i++) { n = build_query(p, sizeof(p), ours, 1, 1, 1, 0); deliver(lan, (uint16_t)(40000 + i), p, n); }
    ok("400 unicast queries within one second are answered 5 times at most", g_sent - s0 <= 5);
    // compression loop, pointer past the end, pointer into itself
    static const uint8_t loop[] = { 0,0, 0,0, 0,1, 0,0, 0,0, 0,0, 0xC0, 12, 0,1, 0,1 };
    s0 = g_sent; g_ticks += 1000;
    deliver(lan, 5353, loop, sizeof(loop));
    static const uint8_t past[] = { 0,0, 0,0, 0,1, 0,0, 0,0, 0,0, 0xC0, 0xFF, 0,1, 0,1 };
    deliver(lan, 5353, past, sizeof(past));
    static const uint8_t cut[] = { 0,0, 0,0, 0,1, 0,0, 0,0, 0,0, 6, 's','m','o' };
    deliver(lan, 5353, cut, sizeof(cut));
    ok("loops, pointers past the end and cut names are refused", g_sent == s0);
    // a name through a compression pointer
    uint8_t c[64]; int k = 0;
    memset(c, 0, 12); c[5] = 2; k = 12;
    c[k++] = 7; memcpy(c + k, "printer", 7); k += 7;
    int local_at = k; c[k++] = 5; memcpy(c + k, "local", 5); k += 5; c[k++] = 0;
    c[k++] = 0; c[k++] = 1; c[k++] = 0; c[k++] = 1;
    c[k++] = 6; memcpy(c + k, "smolos", 6); k += 6; c[k++] = 0xC0; c[k++] = (uint8_t)local_at;
    c[k++] = 0; c[k++] = 1; c[k++] = 0; c[k++] = 1;
    s0 = g_sent; g_ticks += 1000;
    deliver(lan, 5353, c, k);
    ok("a compressed name is read (second question answered)", g_sent == s0 + 1);
    // a response from someone else with our name and another address: conflict
    uint8_t r[80]; memset(r, 0, 12); r[2] = 0x84; r[7] = 1; k = 12;
    r[k++] = 6; memcpy(r + k, "smolos", 6); k += 6; r[k++] = 5; memcpy(r + k, "local", 5); k += 5; r[k++] = 0;
    r[k++] = 0; r[k++] = 1; r[k++] = 0x80; r[k++] = 1; r[k++] = 0; r[k++] = 0; r[k++] = 0; r[k++] = 120; r[k++] = 0; r[k++] = 4;
    r[k++] = 10; r[k++] = 0; r[k++] = 2; r[k++] = 99;
    g_conflict = 0;
    deliver(lan, 5353, r, k);
    ok("another computer answering for our name is a conflict", g_conflict == 1);
    g_conflict = 0;
    deliver(far, 5353, r, k);
    ok("an answer from outside the subnet is ignored", g_conflict == 0);
    g_conflict = 0;
}

// an answer for smolos.local with address `a` (what another computer sends)
static int build_answer(uint8_t *r, uint32_t a) {
    int k = 12;
    memset(r, 0, 12); r[2] = 0x84; r[7] = 1;
    r[k++] = 6; memcpy(r + k, "smolos", 6); k += 6; r[k++] = 5; memcpy(r + k, "local", 5); k += 5; r[k++] = 0;
    r[k++] = 0; r[k++] = 1; r[k++] = 0x80; r[k++] = 1; r[k++] = 0; r[k++] = 0; r[k++] = 0; r[k++] = 120; r[k++] = 0; r[k++] = 4;
    r[k++] = (uint8_t)(a >> 24); r[k++] = (uint8_t)(a >> 16); r[k++] = (uint8_t)(a >> 8); r[k++] = (uint8_t)a;
    return k;
}
// a probe for smolos.local proposing address `a` (question ANY/QU + authority A record)
static int build_probe(uint8_t *r, uint32_t a) {
    int k = 12;
    memset(r, 0, 12); r[5] = 1; r[9] = 1;
    r[k++] = 6; memcpy(r + k, "smolos", 6); k += 6; r[k++] = 5; memcpy(r + k, "local", 5); k += 5; r[k++] = 0;
    r[k++] = 0; r[k++] = 255; r[k++] = 0x80; r[k++] = 1;
    r[k++] = 0xC0; r[k++] = 12;                              // the same name, compressed
    r[k++] = 0; r[k++] = 1; r[k++] = 0; r[k++] = 1; r[k++] = 0; r[k++] = 0; r[k++] = 0; r[k++] = 120; r[k++] = 0; r[k++] = 4;
    r[k++] = (uint8_t)(a >> 24); r[k++] = (uint8_t)(a >> 16); r[k++] = (uint8_t)(a >> 8); r[k++] = (uint8_t)a;
    return k;
}
// run the responder's rounds (50 ms each) until `state`, at most `rounds`
static int run_until(int state, int rounds) {
    for (int i = 0; i < rounds; i++) { g_ticks += 5; step(); if (g_state == state) return 1; }
    return 0;
}

// v5.5: RFC 6762 §8.1, §8.2 and §9 (before, one forged answer renamed the server)
static void conflict_checks(void) {
    uint8_t r[128];
    uint32_t lan = 0x0A000205u;
    snprintf(g_computer, sizeof(g_computer), "SmolOS"); g_suffix = 0; g_state = M_OFF; g_conflict = g_defer = 0;
    memset(g_conflict_t, 0, sizeof(g_conflict_t));
    ok("a name nobody answers for is taken after probing and announcing", run_until(M_RUN, 100) && !strcmp(g_name, "smolos.local"));
    int k = build_answer(r, 0x0A000263u);
    deliver(lan, 5353, r, k);
    step();
    ok("an answer for our name while we use it: the same name is probed again", g_state == M_PROBE && !strcmp(g_name, "smolos.local"));
    ok("nobody answers that probe: the name stays", run_until(M_RUN, 100) && !strcmp(g_name, "smolos.local"));
    deliver(lan, 5353, r, k);
    step();
    g_ticks += 30; step();                                   // the first probe goes out
    deliver(lan, 5353, r, k);                                 // ... and is answered
    step();
    ok("an answer to our probe: the name is taken, smolos-2.local is probed", g_state == M_PROBE && !strcmp(g_name, "smolos-2.local"));
    ok("smolos-2.local is then used", run_until(M_RUN, 100) && !strcmp(g_name, "smolos-2.local"));
    // two computers probing for one name at once
    g_suffix = 0; g_state = M_OFF; step();
    ok("probing smolos.local again", g_state == M_PROBE && !strcmp(g_name, "smolos.local"));
    k = build_probe(r, 0x0A000201u);                          // 10.0.2.1 < 10.0.2.15: we win
    deliver(0x0A000201u, 5353, r, k);
    ok("a probe proposing an earlier address loses to ours (ignored)", !g_defer && !g_conflict);
    k = build_probe(r, 0x0A0002F0u);                          // 10.0.2.240 > 10.0.2.15: they win
    deliver(0x0A0002F0u, 5353, r, k);
    ok("a probe proposing a later address wins the tie-break", g_defer == 1 && !g_conflict);
    uint64_t t0 = g_ticks;
    step();
    ok("the loser waits a second and probes the same name again", g_state == M_PROBE && g_next >= t0 + 100 && !strcmp(g_name, "smolos.local"));
    // a conflict storm: 15 in 10 s, then 5 s between probes
    memset(g_conflict_t, 0, sizeof(g_conflict_t));
    g_state = M_RUN;
    int slowed = 0;
    for (int i = 0; i < 16; i++) {
        g_ticks += 20;
        g_state = M_RUN; g_conflict = 1;
        uint64_t t = g_ticks;
        step();
        if (g_next >= t + 500) slowed = i + 1;
    }
    ok("after 15 conflicts in 10 seconds the next probe waits 5 seconds", slowed >= 15);
    g_suffix = 0; g_state = M_RUN; make_name();
    memset(g_conflict_t, 0, sizeof(g_conflict_t));
}

int main(int argc, char **argv) {
    long iters = argc > 1 ? atol(argv[1]) : 1000000;
    if (argc > 2) { g_rng ^= (uint64_t)atoll(argv[2]) * 0x2545F4914F6CDD1Dull; srand((unsigned)atoi(argv[2])); }
    mdns_set_enabled(1);
    semantic_checks();
    conflict_checks();
    // long names and suffixes still fit the answer
    static const char *const names[] = { "SmolOS", "a", "x-y-z", "----", "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789", "my server!", "" };
    for (int i = 0; i < 7; i++) {
        for (int sfx = 0; sfx <= 99; sfx += 33) {
            snprintf(g_computer, sizeof(g_computer), "%s", names[i]);
            g_suffix = sfx;
            make_name();
            uint8_t pkt[256];
            int n = put_a(pkt, (int)sizeof(pkt), OUR_IP, 120, 1);
            ok("our name fits an answer", n > 0 && strlen(g_name) < sizeof(g_name) && g_label[0]);
            long s0 = g_sent;
            g_state = M_RUN; g_ticks += 1000;
            send_answer(0, 5353, 0, 1);
            ok("an answer is sent for every name", g_sent == s0 + 1);
        }
    }
    snprintf(g_computer, sizeof(g_computer), "SmolOS"); g_suffix = 0; make_name();
    // random and mutated packets
    uint8_t base[512], pkt[600];
    const char *ours[] = { "smolos.local", "printer.local", "x.y.z" };
    int blen = build_query(base, sizeof(base), ours, 3, 1, 1, 0);
    for (long it = 0; it < iters; it++) {
        int len;
        switch (rn(4)) {
        case 0:                                            // random bytes
            len = (int)rn(sizeof(pkt));
            for (int i = 0; i < len; i++) pkt[i] = (uint8_t)rn(256);
            break;
        case 1:                                            // a query, bytes flipped / cut / extended
            memcpy(pkt, base, (size_t)blen); len = blen;
            for (int k = 0, m = 1 + (int)rn(6); k < m; k++) pkt[rn((uint32_t)len)] = (uint8_t)rn(256);
            if (rn(3) == 0) len = (int)rn((uint32_t)len + 1);
            break;
        case 2: {                                          // a response with answers, lengths extreme
            memcpy(pkt, base, (size_t)blen); len = blen;
            pkt[2] = 0x84; pkt[6] = (uint8_t)rn(256); pkt[7] = (uint8_t)rn(256);
            while (len < (int)sizeof(pkt) - 12 && rn(3)) { pkt[len++] = (uint8_t)(rn(2) ? 0xC0 : rn(64)); pkt[len++] = (uint8_t)rn(256); }
            break;
        }
        default:                                           // compression pointers everywhere
            memcpy(pkt, base, (size_t)blen); len = blen;
            for (int k = 0, m = 1 + (int)rn(4); k < m; k++) { int at = 12 + (int)rn((uint32_t)len - 12); pkt[at] = (uint8_t)(0xC0 | rn(4)); if (at + 1 < len) pkt[at + 1] = (uint8_t)rn(256); }
            break;
        }
        g_state = rn(3) ? M_RUN : M_PROBE;
        g_ticks += rn(200);
        uint32_t src = rn(4) ? 0x0A000200u + rn(256) : rand32();
        deliver(src, rn(2) ? 5353 : (uint16_t)rn(65536), pkt, len);
        if (rn(8) == 0) step();                            // the responder's round with whatever that packet set
        g_conflict = g_defer = 0;
        if (it && it % 200000 == 0) { fprintf(stderr, "fuzz_mdns %ld/%ld\n", it, iters); }
    }
    printf("fuzz_mdns: %ld checks passed, %ld failed; %ld packets, %ld answers sent (%ld unicast), %ld malformed answers\n",
           passed, failed, iters, g_sent, g_sent_unicast, g_bad);
    return failed || g_bad ? 1 : 0;
}
