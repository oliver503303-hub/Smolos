// SmolOS — NTP client (v5.0, roadmap item 5). Off by default; switched
// on in Control Panel > Network Services. Asks the configured server
// (SNTP, RFC 4330) for the time once the network is up, sets the CMOS
// clock, and repeats every hour. "Sync now" from the applet or the
// Terminal (ntp sync) forces a request.

#include "kernel.h"
#include "net.h"
#include "socket.h"
#include "services.h"

#define NTP_PORT 123
#define NTP_EPOCH_OFFSET 2208988800ULL

static int g_enabled, g_force, g_task_started;
static char g_status[128] = "off";
static uint64_t g_last_sync_unix, g_last_try_tick;
static volatile int g_reply_ok; static volatile uint64_t g_reply_unix;
static uint16_t g_client_port = 0;
static int g_tz_min;                     // v5.5: the time zone (minutes east of UTC); the clock keeps local time
void ntp_set_tz(int minutes) { g_tz_min = minutes; }
int  ntp_tz(void) { return g_tz_min; }

// v5.5: only the server we asked, answering our own request: the reply
// must come from its address and port and carry, as its originate time,
// the random transmit time we sent (RFC 4330 section 5). Before, any
// packet to our port set the clock.
static volatile uint32_t g_want_ip;
static volatile uint16_t g_want_port;
static uint8_t g_nonce[8];

static void ntp_cb(uint32_t src_ip, uint16_t sport, const uint8_t *body, uint32_t len, void *user) {
    (void)user;
    if (len < 48) return;
    if (src_ip != g_want_ip || sport != g_want_port) return;         // not the server we asked
    if (memcmp(body + 24, g_nonce, 8)) return;                        // not an answer to our request
    if ((body[0] & 0x07) != 4 && (body[0] & 0x07) != 2) return;      // server / symmetric passive mode only
    if (((body[0] >> 6) & 3) == 3) return;                            // clock not synchronised
    if (body[1] == 0) return;                                         // stratum 0: a "kiss-o'-death", no time
    uint32_t secs = ((uint32_t)body[40] << 24) | ((uint32_t)body[41] << 16) | ((uint32_t)body[42] << 8) | body[43];
    if (secs < NTP_EPOCH_OFFSET + 1600000000ULL - NTP_EPOCH_OFFSET) return;
    g_reply_unix = (uint64_t)secs - NTP_EPOCH_OFFSET;
    g_reply_ok = 1;
}

// Parse "host[:port]"
static void split_server(char *host, int cap, uint16_t *port) {
    strncpy(host, services_ntp_server(), (size_t)cap - 1); host[cap - 1] = 0;
    *port = NTP_PORT;
    char *c = strchr(host, ':');
    if (c) { *c = 0; int p = 0; for (const char *q = c + 1; *q >= '0' && *q <= '9'; q++) p = p * 10 + (*q - '0'); if (p > 0 && p < 65536) *port = (uint16_t)p; }
}

static int do_sync(void) {
    char host[64]; uint16_t port;
    split_server(host, sizeof(host), &port);
    uint32_t ip = 0;
    uint64_t dl = pit_ticks() + 500;
    for (;;) {
        int r = net_resolve(host, &ip);
        if (r == 1) break;
        if (r == -1 || pit_ticks() > dl) { ksnprintf(g_status, sizeof(g_status), "on: cannot resolve %s", host); return -1; }
        task_sleep_ms(50);
    }
    rand_bytes(g_nonce, sizeof(g_nonce));                              // our transmit time: the server sends it back
    g_want_ip = ip; g_want_port = port;
    g_client_port = (uint16_t)(50123 + (rand32() % 1000));
    if (udp_register(g_client_port, ntp_cb, 0) < 0) { ksnprintf(g_status, sizeof(g_status), "on: no UDP port"); return -1; }
    uint8_t pkt[48]; memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0x23;                                                     // LI 0, VN 4, mode 3 (client)
    memcpy(pkt + 40, g_nonce, 8);
    g_reply_ok = 0;
    int sent = 0;
    for (int attempt = 0; attempt < 3 && !g_reply_ok; attempt++) {
        if (net_send_udp(ip, g_client_port, port, pkt, 48) == 0) sent = 1;
        uint64_t wait = pit_ticks() + 150;
        while (!g_reply_ok && pit_ticks() < wait) task_sleep_ms(20);
    }
    udp_unregister(g_client_port);
    char ips[20]; net_ip_str(ip, ips, sizeof(ips));
    if (!g_reply_ok) { ksnprintf(g_status, sizeof(g_status), "on: no answer from %s (%s)%s", host, ips, sent ? "" : ", could not send"); return -1; }
    rtc_set_unix((uint64_t)((int64_t)g_reply_unix + (int64_t)g_tz_min * 60));
    g_last_sync_unix = g_reply_unix;
    rtc_time_t t; rtc_read(&t);
    ksnprintf(g_status, sizeof(g_status), "on: clock set from %s (%s) at %02d:%02d:%02d UTC",
              host, ips, t.hour, t.minute, t.second);
    kprintf("[ntp] clock set from %s (%s): unix %lu -> %04d-%02d-%02d %02d:%02d:%02d\n",
            host, ips, (unsigned long)g_reply_unix, t.year, t.month, t.day, t.hour, t.minute, t.second);
    return 0;
}

static void ntp_task(void *arg) {
    (void)arg;
    for (;;) {
        task_sleep_ms(1000);
        if (!g_enabled) continue;
        if (!net_present() || !net_local_ip()) continue;
        uint64_t now = pit_ticks();
        int due = g_force || g_last_sync_unix == 0 || (now - g_last_try_tick) > 3600ULL * 100;
        if (!due) continue;
        // after a failure retry every 60 s
        if (!g_force && g_last_sync_unix == 0 && g_last_try_tick && now - g_last_try_tick < 6000) continue;
        g_force = 0; g_last_try_tick = now;
        do_sync();
    }
}

void ntp_set_enabled(int on) {
    g_enabled = on ? 1 : 0;
    if (!on) { strcpy(g_status, "off"); return; }
    if (!g_status[0] || !strcmp(g_status, "off")) strcpy(g_status, "on: waiting for the network");
    g_force = 1;
    if (!g_task_started) { g_task_started = task_spawn_kernel("ntp", ntp_task, 0) != 0; }
}
void ntp_sync_now(void) { g_force = 1; if (!g_enabled) strcpy(g_status, "off (enable time sync first)"); }
const char *ntp_status(void) { return g_status; }
uint64_t ntp_last_sync(void) { return g_last_sync_unix; }
