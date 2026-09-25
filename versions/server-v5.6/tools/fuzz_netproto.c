// Host-side fuzz/robustness harness for src/kernel/net_proto.c.
//
// Compiles the kernel's protocol stack on the host with stubbed driver
// entry points, then throws millions of random and mutated Ethernet
// frames at net_proto_rx() under AddressSanitizer + UBSan. Any
// out-of-bounds read in the ARP / IPv4 / ICMP / UDP / DHCP / DNS
// parsers shows up as a sanitizer report instead of a silent kernel
// memory read.
//
//   gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
//       -Iinclude -Isrc/kernel tools/fuzz_netproto.c -o build/fuzz_netproto
//   build/fuzz_netproto [iterations] [seed]
//
// Not part of the kernel build.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>

// ---- stubs for the kernel symbols net_proto.c needs ----
static uint64_t g_ticks;
uint64_t pit_ticks(void) { return g_ticks; }
uint32_t rand32(void) { return (uint32_t)rand() ^ ((uint32_t)rand() << 16); }
static uint8_t g_mac[6] = {0x52,0x54,0x00,0x12,0x34,0x56};
const uint8_t *net_mac(void) { return g_mac; }
int net_present(void) { return 1; }
int net_link_up(void) { return 1; }
static uint64_t g_sent, g_sent_bytes;
static uint8_t g_last_tx[2048]; static uint32_t g_last_tx_len;
int net_send_frame(const void *data, uint32_t len) {
    if (len > sizeof(g_last_tx)) { fprintf(stderr, "TX oversize %u\n", len); abort(); }
    memcpy(g_last_tx, data, len); g_last_tx_len = len;
    g_sent++; g_sent_bytes += len;
    return (int)len;
}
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
void net_mac_str(const uint8_t *mac, char *out, int cap) {
    snprintf(out, cap, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}
int net_parse_ip(const char *s, uint32_t *out) {
    unsigned a, b, c, d; char t;
    if (sscanf(s, "%u.%u.%u.%u%c", &a, &b, &c, &d, &t) != 4) return 0;
    if (a > 255 || b > 255 || c > 255 || d > 255) return 0;
    *out = (a << 24) | (b << 16) | (c << 8) | d;
    return 1;
}
uint64_t irq_save_cli(void) { return 0; }
void irq_restore(uint64_t f) { (void)f; }

#define HOST_FUZZ 1
#include "../src/kernel/net_proto.c"

// ---- v5.0: TCP under the same harness ----
typedef struct task task_t;
static int g_fake_task;
task_t *task_current(void) { return (task_t *)&g_fake_task; }
int task_id(task_t *t) { return t ? 1 : 0; }
void task_block_current(void) {}
void task_wake(task_t *t) { (void)t; }
void task_wake_id(task_t *t, int id) { (void)t; (void)id; }
void sched_yield(void) {}
void *kmalloc(size_t n) { return calloc(1, n); }
void kfree(void *p) { free(p); }
#include "../src/kernel/tcp.c"

static int build_ipv4(uint8_t *f, uint8_t proto, uint32_t src, uint32_t dst, const uint8_t *payload, int plen);
// A TCP segment inside IPv4 to us, optional valid checksum.
static int build_tcp(uint8_t *f, uint32_t src, uint16_t sport, uint16_t dport, uint32_t seq, uint32_t ack,
                     uint8_t flags, const uint8_t *data, int dlen, int good_sum) {
    uint8_t seg[20 + 1500];
    tcp_hdr_t *h = (tcp_hdr_t *)seg;
    h->sport = tbs16(sport); h->dport = tbs16(dport); h->seq = tbs32(seq); h->ack = tbs32(ack);
    h->off = 5 << 4; h->flags = flags; h->win = tbs16(8192); h->check = 0; h->urg = 0;
    if (dlen > 1400) dlen = 1400;
    if (dlen > 0) memcpy(seg + 20, data, dlen);
    if (good_sum) h->check = tbs16(tcp_csum(seg, 20 + dlen, tcp_pseudo(src, 0x0A00020F, 20 + dlen)));
    return build_ipv4(f, 6, src, 0x0A00020F, seg, 20 + dlen);
}

// ---- frame builders ----
static uint16_t csum(const uint8_t *p, int len) {
    uint32_t s = 0;
    for (int i = 0; i + 1 < len; i += 2) s += (p[i] << 8) | p[i + 1];
    if (len & 1) s += p[len - 1] << 8;
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    return (uint16_t)~s;
}
static int build_ipv4(uint8_t *f, uint8_t proto, uint32_t src, uint32_t dst,
                      const uint8_t *payload, int plen) {
    memset(f, 0xFF, 6); memcpy(f + 6, "\x02\x00\x00\x00\x00\x01", 6);
    f[12] = 0x08; f[13] = 0x00;
    uint8_t *ip = f + 14;
    ip[0] = 0x45; ip[1] = 0;
    int total = 20 + plen;
    ip[2] = total >> 8; ip[3] = total & 255;
    ip[4] = 0; ip[5] = 1; ip[6] = 0; ip[7] = 0; ip[8] = 64; ip[9] = proto;
    ip[10] = ip[11] = 0;
    ip[12] = src >> 24; ip[13] = src >> 16; ip[14] = src >> 8; ip[15] = src;
    ip[16] = dst >> 24; ip[17] = dst >> 16; ip[18] = dst >> 8; ip[19] = dst;
    uint16_t c = csum(ip, 20); ip[10] = c >> 8; ip[11] = c & 255;
    memcpy(ip + 20, payload, plen);
    return 14 + total;
}
static int build_udp(uint8_t *f, uint32_t src, uint32_t dst, uint16_t sp, uint16_t dp,
                     const uint8_t *body, int blen) {
    uint8_t u[1600];
    int ulen = 8 + blen;
    u[0] = sp >> 8; u[1] = sp; u[2] = dp >> 8; u[3] = dp; u[4] = ulen >> 8; u[5] = ulen; u[6] = u[7] = 0;
    memcpy(u + 8, body, blen);
    return build_ipv4(f, 17, src, dst, u, ulen);
}

static void mutate(uint8_t *f, int len) {
    int n = 1 + rand() % 8;
    for (int i = 0; i < n; i++) {
        int pos = rand() % len;
        switch (rand() % 4) {
            case 0: f[pos] = (uint8_t)rand(); break;
            case 1: f[pos] ^= (uint8_t)(1 << (rand() % 8)); break;
            case 2: f[pos] = 0xFF; break;
            default: f[pos] = 0; break;
        }
    }
}

// v5.4: deterministic TCP checks before the random part. A flood of SYNs
// must not take the whole connection table (half-open ones are limited
// and the oldest makes room after a second); a reset only counts at
// exactly the next expected sequence number (RFC 5961), one elsewhere in
// the window only draws a challenge ACK.
static uint32_t last_tx_seq(void) {                    // seq of the last segment we sent (0 if it was no TCP segment)
    if (g_last_tx_len < 14 + 40 || g_last_tx[12] != 0x08 || g_last_tx[13] != 0x00 || g_last_tx[14 + 9] != 6) return 0;
    const uint8_t *t = g_last_tx + 14 + 20 + 4;
    return (uint32_t)t[0] << 24 | (uint32_t)t[1] << 16 | (uint32_t)t[2] << 8 | t[3];
}
static int tcp_checks(void) {
    int fails = 0;
    uint8_t f[2048];
    int lid = tcp_listen(8080, 16);
    for (int i = 0; i < 500; i++) {                     // 500 SYNs from 200 addresses, nobody completes
        int len = build_tcp(f, 0x0A000100 + (uint32_t)(i % 200) + 1, (uint16_t)(10000 + i), 8080, 1000u + (uint32_t)i, 0, 0x02, 0, 0, 1);
        net_proto_rx(f, (uint32_t)len);
    }
    int half = 0, used = 0;
    for (int i = 0; i < TCP_MAX_CONNS; i++) if (g_c[i].used) { used++; if (g_c[i].state == TCPS_SYN_RCVD) half++; }
    if (half > HALF_OPEN_PER_LISTENER || used >= TCP_MAX_CONNS) { printf("FAIL: SYN flood: %d half-open, %d of %d used\n", half, used, TCP_MAX_CONNS); fails++; }
    else printf("  ok   SYN flood: %d half-open, %d of %d connections used\n", half, used, TCP_MAX_CONNS);
    // a second later a real client gets in although the flood goes on
    g_ticks += 150;
    for (int i = 0; i < 50; i++) {
        int len = build_tcp(f, 0x0A000100 + (uint32_t)(i % 200) + 1, (uint16_t)(20000 + i), 8080, 5000u + (uint32_t)i, 0, 0x02, 0, 0, 1);
        net_proto_rx(f, (uint32_t)len);
    }
    g_ticks += 150;
    uint32_t cip = 0x0A000209, cseq = 777000;              // on our subnet: its MAC is learnt from the SYN
    int len = build_tcp(f, cip, 5555, 8080, cseq, 0, 0x02, 0, 0, 1);
    net_proto_rx(f, (uint32_t)len);
    uint32_t sseq = last_tx_seq();
    len = build_tcp(f, cip, 5555, 8080, cseq + 1, sseq + 1, 0x10, 0, 0, 1);
    net_proto_rx(f, (uint32_t)len);
    int cid = tcp_accept(lid, 0);
    if (cid < 0 || tcp_state(cid) != TCPS_ESTABLISHED) { printf("FAIL: a real client could not connect during the flood (%d)\n", cid); fails++; }
    else printf("  ok   a real client connects during the flood\n");
    if (cid >= 0) {
        uint64_t sent0 = g_sent;
        len = build_tcp(f, cip, 5555, 8080, cseq + 1 + 100, 0, 0x04, 0, 0, 1);        // RST inside the window
        net_proto_rx(f, (uint32_t)len);
        if (tcp_state(cid) != TCPS_ESTABLISHED || g_sent == sent0) { printf("FAIL: an inexact reset: state %d, challenge ACK %s\n", tcp_state(cid), g_sent == sent0 ? "missing" : "sent"); fails++; }
        else printf("  ok   an inexact reset only draws a challenge ACK\n");
        len = build_tcp(f, cip, 5555, 8080, cseq + 1, 0, 0x04, 0, 0, 1);              // RST at exactly rcv_nxt
        net_proto_rx(f, (uint32_t)len);
        if (tcp_state(cid) != TCPS_CLOSED) { printf("FAIL: an exact reset did not close (state %d)\n", tcp_state(cid)); fails++; }
        else printf("  ok   an exact reset closes the connection\n");
        tcp_abort(cid);
    }
    tcp_listen_close(lid);
    g_ticks += 2000;
    tcp_tick();
    return fails;
}

int main(int argc, char **argv) {
    long iters = argc > 1 ? atol(argv[1]) : 2000000;
    unsigned seed = argc > 2 ? (unsigned)atol(argv[2]) : 1;
    srand(seed);
    net_proto_init();
    // Pretend DHCP finished so every handler is reachable.
    g_ip = 0x0A00020F; g_netmask = 0xFFFFFF00; g_gateway = 0x0A000202; g_dns = 0x0A000203;
    g_dhcp_state = 3;
    tcp_init();
    if (tcp_checks()) { printf("fuzz_netproto: TCP checks failed\n"); return 1; }
    int lid = tcp_listen(80, 4);
    int cli = tcp_connect(0x0A000202, 8000, 0);       // a SYN_SENT client too
    (void)lid; (void)cli;
    long tcp_frames = 0, tcp_established = 0;

    static uint8_t frame[2048];
    static uint8_t body[1600];
    long crashes = 0;
    for (long it = 0; it < iters; it++) {
        g_ticks += 1;
        int kind = rand() % 12;
        int len;
        if (kind == 0) {
            // pure random bytes, random length
            len = rand() % 1600;
            for (int i = 0; i < len; i++) frame[i] = (uint8_t)rand();
        } else if (kind == 1) {
            // ARP request/reply for us, mutated
            memset(frame, 0xFF, 6); memcpy(frame + 6, "\x02\x00\x00\x00\x00\x01", 6);
            frame[12] = 0x08; frame[13] = 0x06;
            uint8_t *a = frame + 14;
            a[0] = 0; a[1] = 1; a[2] = 8; a[3] = 0; a[4] = 6; a[5] = 4; a[6] = 0; a[7] = 1 + rand() % 2;
            memcpy(a + 8, "\x02\x00\x00\x00\x00\x01", 6);
            a[14] = 10; a[15] = 0; a[16] = 2; a[17] = 2;
            memset(a + 18, 0, 6);
            a[24] = 10; a[25] = 0; a[26] = 2; a[27] = 15;
            len = 42;
            if (rand() % 2) mutate(frame, len);
        } else if (kind == 2) {
            // ICMP echo request with random payload size
            int pl = rand() % 1500;
            body[0] = 8; body[1] = 0; body[2] = body[3] = 0; body[4] = 1; body[5] = 2; body[6] = 0; body[7] = 7;
            for (int i = 8; i < pl; i++) body[i] = (uint8_t)i;
            if (pl < 8) pl = 8;
            len = build_ipv4(frame, 1, 0x0A000202, 0x0A00020F, body, pl);
            if (rand() % 3 == 0) mutate(frame, len);
        } else if (kind == 3) {
            // DNS reply on an ephemeral port while a query is pending
            g_dns_state = 1;
            int bl = rand() % 512;
            for (int i = 0; i < bl; i++) body[i] = (uint8_t)rand();
            if (bl >= 2 && rand() % 2) { body[0] = g_dns_q_id >> 8; body[1] = g_dns_q_id; }
            if (bl >= 8 && rand() % 2) { body[6] = 0; body[7] = 1 + rand() % 3; }
            // often make a plausible qname + pointer answer
            if (bl > 40 && rand() % 2) {
                body[12] = 3; memcpy(body + 13, "foo", 3); body[16] = 0;
                body[17] = 0; body[18] = 1; body[19] = 0; body[20] = 1;
                body[21] = 0xC0; body[22] = 12; body[23] = 0; body[24] = 1; body[25] = 0; body[26] = 1;
                body[27] = body[28] = body[29] = body[30] = 0; body[31] = 0; body[32] = (uint8_t)(rand() % 8);
            }
            len = build_udp(frame, 0x0A000203, 0x0A00020F, 53, 49152 + rand() % 16384, body, bl);
        } else if (kind == 4) {
            // DHCP reply, random state
            g_dhcp_state = 1 + rand() % 4;
            int bl = rand() % 600;
            for (int i = 0; i < bl; i++) body[i] = (uint8_t)rand();
            if (bl >= 240) {
                body[0] = 2;
                body[4] = g_dhcp_xid >> 24; body[5] = g_dhcp_xid >> 16; body[6] = g_dhcp_xid >> 8; body[7] = g_dhcp_xid;
                body[236] = 0x63; body[237] = 0x82; body[238] = 0x53; body[239] = 0x63;
            }
            len = build_udp(frame, 0x0A000202, 0xFFFFFFFF, 67, 68, body, bl);
            if (rand() % 2) mutate(frame, len);
        } else if (kind == 5) {
            // random UDP to random port
            int bl = rand() % 1400;
            for (int i = 0; i < bl; i++) body[i] = (uint8_t)rand();
            len = build_udp(frame, rand(), 0x0A00020F, rand(), rand(), body, bl);
            if (rand() % 2) mutate(frame, len);
        } else if (kind == 6 || kind == 7) {
            // TCP: mostly well-formed segments aimed at the listener or the
            // client, random flags/seq/ack, sometimes a bad checksum, then
            // maybe mutated. Half of them continue a connection we hold.
            int bl = rand() % 300;
            for (int i = 0; i < bl; i++) body[i] = (uint8_t)rand();
            uint8_t flags = (uint8_t)(rand() % 64);
            uint16_t dport = (rand() % 3 == 0) ? 80 : (rand() % 2 ? (uint16_t)tcp_local_port(cli) : (uint16_t)rand());
            uint16_t sport = (rand() % 2) ? 8000 : (uint16_t)(1024 + rand() % 60000);
            uint32_t src = (rand() % 2) ? 0x0A000202 : (uint32_t)rand();
            uint32_t seq = rand(), ack = rand();
            // aim at a live connection's numbers sometimes
            for (int i = 0; i < TCP_MAX_CONNS && rand() % 2; i++) {
                if (g_c[i].used && g_c[i].state != TCPS_CLOSED) { src = g_c[i].rip; sport = g_c[i].rport; dport = g_c[i].lport; seq = g_c[i].rcv_nxt; ack = g_c[i].snd_nxt; break; }
            }
            len = build_tcp(frame, src, sport, dport, seq, ack, flags, body, bl, rand() % 8 != 0);
            if (rand() % 3 == 0) mutate(frame, len);
            tcp_frames++;
            // drain what the app would read
            for (int i = 0; i < TCP_MAX_CONNS; i++) if (g_c[i].used && g_c[i].state == TCPS_ESTABLISHED) {
                tcp_established++;
                uint8_t tmp[512]; tcp_recv(i, tmp, sizeof(tmp), 0);
                if (rand() % 50 == 0) tcp_send(i, tmp, (uint32_t)(rand() % 500), 0);
                if (rand() % 200 == 0) tcp_close(i);
            }
            int a = tcp_accept(lid, 0); if (a >= 0 && rand() % 4 == 0) tcp_close(a);
            if (!g_c[cli].used || g_c[cli].state == TCPS_CLOSED) { tcp_abort(cli); cli = tcp_connect(0x0A000202, 8000, 0); }
        } else {
            // valid-looking IPv4 with random proto / header length / lengths, then mutate
            int pl = rand() % 1480;
            for (int i = 0; i < pl; i++) body[i] = (uint8_t)rand();
            len = build_ipv4(frame, rand() % 256, rand(), (rand() % 2) ? 0x0A00020F : 0xFFFFFFFF, body, pl);
            frame[14] = 0x40 | (rand() % 16);
            mutate(frame, len);
        }
        // occasionally truncate
        if (rand() % 4 == 0 && len > 1) len = rand() % len;
        net_proto_rx(frame, (uint32_t)len);
        if ((it % 100) == 0) { net_proto_tick(); tcp_tick(); }
    }
    printf("fuzz_netproto: %ld frames (%ld tcp, %ld established-ticks), %llu tx frames (%llu bytes), %ld crashes\n",
           iters, tcp_frames, tcp_established, (unsigned long long)g_sent, (unsigned long long)g_sent_bytes, crashes);
    return 0;
}
