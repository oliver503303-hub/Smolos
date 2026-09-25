// SmolOS — the QEMU guest agent (v5.5).
//
// With the guest agent switched on in Proxmox (Options > QEMU Guest
// Agent) the VM gets a virtio-serial device with a port named
// "org.qemu.guest_agent.0". Proxmox talks JSON over it: it shows the
// VM's addresses (guest-network-get-interfaces), shuts it down cleanly
// (guest-shutdown), freezes the file systems around a backup, reads the
// OS and host name. This file is a small legacy (0.9.5) virtio-console
// driver with the multiport protocol (enough for that one port) and
// those commands.
//
// Deliberately not offered: guest-exec, guest-file-*, setting passwords
// or the time — nothing that runs code or writes inside the server on
// the hypervisor's say-so. Unknown commands get CommandNotFound.
//
// The device is polled by the "qga" task (every 50 ms), not interrupt
// driven: the agent is not urgent, and it keeps the IRQ lines alone.
#include "kernel.h"
#include "io.h"
#include "net.h"
#include "users.h"
#include "services.h"
#include "vfs.h"
#include "smolos/version.h"

#define VIRTIO_VENDOR   0x1AF4
#define VIRTIO_CONSOLE  0x1003
#define VIO_HOST_FEAT   0x00
#define VIO_GUEST_FEAT  0x04
#define VIO_QADDR       0x08
#define VIO_QSIZE       0x0C
#define VIO_QSEL        0x0E
#define VIO_QNOTIFY     0x10
#define VIO_STATUS      0x12
#define VIO_ISR         0x13
#define VIO_CFG         0x14
#define F_MULTIPORT     (1u << 1)

// control messages
#define C_DEVICE_READY  0
#define C_PORT_ADD      1
#define C_PORT_REMOVE   2
#define C_PORT_READY    3
#define C_CONSOLE_PORT  4
#define C_PORT_OPEN     6
#define C_PORT_NAME     7

#define QMAX            256
#define NBUF            8
#define RXBUF           1024
#define TXBUF           8192
#define AGENT_NAME      "org.qemu.guest_agent.0"

typedef struct __attribute__((packed)) { uint64_t addr; uint32_t len; uint16_t flags, next; } desc_t;
typedef struct __attribute__((packed)) { uint32_t id, len; } used_elem_t;

typedef struct {
    int      ready;
    uint16_t size, last_used;
    volatile desc_t *desc;
    volatile uint16_t *avail;          // flags, idx, ring[size]
    volatile uint8_t  *used;           // flags, idx, ring[size] (8 bytes each)
    uint8_t  *area;
    void     *buf[QMAX];               // the buffer each descriptor carries
} vq_t;

// the rings (3 pages each fit any size up to 256) and the buffers, in
// the kernel's identity-mapped image: physical = virtual for the device
static uint8_t g_areas[4][3 * 4096] __attribute__((aligned(4096)));
static uint8_t g_crx_buf[NBUF][256] __attribute__((aligned(16)));
static uint8_t g_prx_buf[NBUF][RXBUF] __attribute__((aligned(16)));
static uint8_t g_ctx_buf[512] __attribute__((aligned(16)));
static uint8_t g_ptx_buf[TXBUF] __attribute__((aligned(16)));

static uint16_t g_io;
static uint8_t g_irq = 0xFF;             // the PCI interrupt line (shared: virtio-net sits on it too)
static volatile int g_isr_on;            // qga_isr() may read the device's ISR
static int g_present, g_port = -1, g_port_ready, g_host_open;
static vq_t g_crx, g_ctx, g_prx, g_ptx;   // control rx/tx, agent port rx/tx
static uint32_t g_requests;
static uint64_t g_freeze_tick, g_fs_total, g_fs_free;   // fsfreeze (a backup)

static uint8_t  in8(uint16_t o)  { return inb((uint16_t)(g_io + o)); }
static uint16_t in16(uint16_t o) { return inw((uint16_t)(g_io + o)); }
static uint32_t in32(uint16_t o) { return inl((uint16_t)(g_io + o)); }
static void out8(uint16_t o, uint8_t v)   { outb((uint16_t)(g_io + o), v); }
static void out16(uint16_t o, uint16_t v) { outw((uint16_t)(g_io + o), v); }
static void out32(uint16_t o, uint32_t v) { outl((uint16_t)(g_io + o), v); }

// ---------------------------------------------------------------- virtqueues
static int vq_setup(vq_t *q, int index, uint8_t *area) {
    out16(VIO_QSEL, (uint16_t)index);
    uint16_t n = in16(VIO_QSIZE);
    if (!n || n > QMAX) return -1;
    memset(area, 0, 3 * 4096);
    q->size = n;
    q->area = area;
    q->desc = (volatile desc_t *)area;
    q->avail = (volatile uint16_t *)(area + 16 * n);
    uint32_t used_off = (uint32_t)(16 * n + 6 + 2 * n + 4095) & ~4095u;
    q->used = area + used_off;
    q->last_used = 0;
    q->avail[0] = 1;                   // VRING_AVAIL_F_NO_INTERRUPT: we poll
    out32(VIO_QADDR, (uint32_t)((uintptr_t)area >> 12));
    q->ready = 1;
    return 0;
}
// hand a buffer to the device (write = the device fills it)
static void vq_put(vq_t *q, void *buf, uint32_t len, int write) {
    uint16_t idx = q->avail[1];
    uint16_t d = (uint16_t)(idx % q->size);                // one descriptor per slot: slot = descriptor
    q->desc[d].addr = (uint64_t)(uintptr_t)buf;
    q->desc[d].len = len;
    q->desc[d].flags = write ? 2 : 0;
    q->desc[d].next = 0;
    q->avail[2 + d] = d;
    q->buf[d] = buf;
    __asm__ __volatile__("" ::: "memory");
    q->avail[1] = (uint16_t)(idx + 1);
}
// the next buffer the device finished with (and how much it wrote), or 0
static void *vq_get(vq_t *q, uint32_t *len) {
    __asm__ __volatile__("" ::: "memory");
    uint16_t uidx = *(volatile uint16_t *)(q->used + 2);
    if (uidx == q->last_used) return 0;
    volatile used_elem_t *e = (volatile used_elem_t *)(q->used + 4) + (q->last_used % q->size);
    q->last_used++;
    uint32_t id = e->id;
    if (len) *len = e->len;
    if (id >= q->size) return 0;
    return q->buf[id];
}
static void notify(int index) { out16(VIO_QNOTIFY, (uint16_t)index); }
static int rxq(int port) { return port == 0 ? 0 : 2 + 2 * port; }
static int txq(int port) { return port == 0 ? 1 : 3 + 2 * port; }

// wait (a little) until the device took what we sent on q
static void tx_wait(vq_t *q) {
    for (int i = 0; i < 200; i++) {
        uint32_t l;
        if (vq_get(q, &l)) return;
        task_sleep_ms(5);
    }
}

static void control(uint32_t id, uint16_t event, uint16_t value) {
    uint32_t m[2] = { id, (uint32_t)event | ((uint32_t)value << 16) };
    memcpy(g_ctx_buf, m, 8);
    vq_put(&g_ctx, g_ctx_buf, 8, 0);
    notify(3);
    tx_wait(&g_ctx);
}

static void port_send(const char *data, uint32_t n) {
    if (g_port < 0 || !g_prx.ready || n > TXBUF) return;
    memcpy(g_ptx_buf, data, n);
    vq_put(&g_ptx, g_ptx_buf, n, 0);
    notify(txq(g_port));
    tx_wait(&g_ptx);
}

// ---------------------------------------------------------------- a small JSON reader
// Enough for the agent's requests: the top-level "execute" and a few
// members of "arguments". Every read is bounded by the text's end.
typedef struct { const char *p, *e; int bad; } js_t;
static void ws(js_t *j) { while (j->p < j->e && (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r')) j->p++; }
static int js_string(js_t *j, char *out, int cap) {
    ws(j);
    if (j->p >= j->e || *j->p != '"') { j->bad = 1; return -1; }
    j->p++;
    int n = 0;
    while (j->p < j->e && *j->p != '"') {
        char c = *j->p++;
        if (c == '\\') {
            if (j->p >= j->e) break;
            c = *j->p++;
            if (c == 'u') { if (j->e - j->p < 4) { j->p = j->e; break; } j->p += 4; c = '?'; }
            else if (c == 'n') c = '\n';
            else if (c == 't') c = '\t';
        }
        if (out && n < cap - 1) out[n++] = c;
    }
    if (j->p >= j->e) { j->bad = 1; return -1; }
    j->p++;
    if (out) out[n] = 0;
    return n;
}
static void js_skip(js_t *j, int depth) {
    ws(j);
    if (j->p >= j->e || depth > 16) { j->bad = 1; return; }
    char c = *j->p;
    if (c == '"') { js_string(j, 0, 0); return; }
    if (c == '{' || c == '[') {
        char close = c == '{' ? '}' : ']';
        j->p++;
        ws(j);
        if (j->p < j->e && *j->p == close) { j->p++; return; }
        for (;;) {
            if (c == '{') { js_string(j, 0, 0); ws(j); if (j->p >= j->e || *j->p != ':') { j->bad = 1; return; } j->p++; }
            js_skip(j, depth + 1);
            if (j->bad) return;
            ws(j);
            if (j->p < j->e && *j->p == ',') { j->p++; continue; }
            if (j->p < j->e && *j->p == close) { j->p++; return; }
            j->bad = 1;
            return;
        }
    }
    while (j->p < j->e && *j->p != ',' && *j->p != '}' && *j->p != ']' && *j->p != ' ' && *j->p != '\n') j->p++;   // number, true, false, null
}
// the raw text of member `key` of the object at j (0 if missing)
static int js_member(const char *obj, int len, const char *key, const char **val, int *vlen) {
    js_t j = { obj, obj + len, 0 };
    ws(&j);
    if (j.p >= j.e || *j.p != '{') return 0;
    j.p++;
    for (int guard = 0; guard < 64; guard++) {
        char k[40];
        ws(&j);
        if (j.p < j.e && *j.p == '}') return 0;
        if (js_string(&j, k, sizeof(k)) < 0) return 0;
        ws(&j);
        if (j.p >= j.e || *j.p != ':') return 0;
        j.p++;
        ws(&j);
        const char *start = j.p;
        js_skip(&j, 0);
        if (j.bad) return 0;
        if (!strcmp(k, key)) { *val = start; *vlen = (int)(j.p - start); return 1; }
        ws(&j);
        if (j.p < j.e && *j.p == ',') { j.p++; continue; }
        return 0;
    }
    return 0;
}

// ---------------------------------------------------------------- answers
typedef struct { char *b; int n, cap; } sb_t;
static void sb_put(sb_t *s, const char *t) { while (*t && s->n < s->cap - 1) s->b[s->n++] = *t++; s->b[s->n] = 0; }
#define sb_fmt(s, ...) do { char t_[512]; ksnprintf(t_, sizeof(t_), __VA_ARGS__); sb_put((s), t_); } while (0)
static void sb_jstr(sb_t *s, const char *t) {
    sb_put(s, "\"");
    for (; *t && s->n < s->cap - 8; t++) {
        unsigned char c = (unsigned char)*t;
        if (c == '"' || c == '\\') { s->b[s->n++] = '\\'; s->b[s->n++] = (char)c; }
        else if (c < 0x20 || c > 0x7E) s->b[s->n++] = '?';
        else s->b[s->n++] = (char)c;
    }
    s->b[s->n] = 0;
    sb_put(s, "\"");
}

static const char *const g_cmds[] = {
    "guest-sync-delimited", "guest-sync", "guest-ping", "guest-info", "guest-get-osinfo", "guest-get-host-name",
    "guest-network-get-interfaces", "guest-get-time", "guest-get-timezone", "guest-get-fsinfo", "guest-get-vcpus",
    "guest-get-users", "guest-fsfreeze-status", "guest-fsfreeze-freeze", "guest-fsfreeze-freeze-list",
    "guest-fsfreeze-thaw", "guest-fstrim", "guest-shutdown", 0,
};

static int prefix_bits(uint32_t m) { int n = 0; while (n < 32 && (m & (0x80000000u >> n))) n++; return n; }

static void answer(const char *req, int len) {
    static char out[TXBUF];
    sb_t s = { out, 0, sizeof(out) };
    const char *v; int vl;
    char cmd[48] = "";
    if (js_member(req, len, "execute", &v, &vl)) { js_t j = { v, v + vl, 0 }; js_string(&j, cmd, sizeof(cmd)); }
    g_requests++;
    const char *args = 0; int alen = 0;
    js_member(req, len, "arguments", &args, &alen);
    if (!strcmp(cmd, "guest-sync-delimited") || !strcmp(cmd, "guest-sync")) {
        const char *id; int il;
        if (!args || !js_member(args, alen, "id", &id, &il) || il < 1 || il > 24) { sb_put(&s, "{\"error\":{\"class\":\"GenericError\",\"desc\":\"id missing\"}}\n"); }
        else {
            char num[32];
            memcpy(num, id, (size_t)il); num[il] = 0;
            for (int i = 0; i < il; i++) if (!((num[i] >= '0' && num[i] <= '9') || num[i] == '-')) num[0] = 0;
            if (!strcmp(cmd, "guest-sync-delimited")) { out[s.n++] = (char)0xFF; out[s.n] = 0; }
            sb_fmt(&s, "{\"return\": %s}\n", num[0] ? num : "0");
        }
    } else if (!strcmp(cmd, "guest-ping")) {
        sb_put(&s, "{\"return\": {}}\n");
    } else if (!strcmp(cmd, "guest-info")) {
        sb_put(&s, "{\"return\": {\"version\": \"" SMOLOS_VERSION_STR "\", \"supported_commands\": [");
        for (int i = 0; g_cmds[i]; i++)
            sb_fmt(&s, "%s{\"enabled\": true, \"name\": \"%s\", \"success-response\": %s}", i ? ", " : "", g_cmds[i],
                   strcmp(g_cmds[i], "guest-shutdown") ? "true" : "false");
        sb_put(&s, "]}}\n");
    } else if (!strcmp(cmd, "guest-get-osinfo")) {
#ifdef SERVER_BUILD
        const char *pretty = SMOLOS_NAME " Server " SMOLOS_VERSION_STR;
#else
        const char *pretty = SMOLOS_NAME " " SMOLOS_EDITION_DESKTOP " " SMOLOS_VERSION_STR;
#endif
        sb_put(&s, "{\"return\": {\"id\": \"smolos\", \"name\": \"SmolOS\", \"pretty-name\": ");
        sb_jstr(&s, pretty);
        sb_put(&s, ", \"version\": \"" SMOLOS_VERSION_STR "\", \"version-id\": \"" SMOLOS_VERSION_STR "\", \"kernel-release\": \""
                   SMOLOS_VERSION_STR "\", \"kernel-version\": \"" SMOLOS_BUILD_DATE "\", \"machine\": \"x86_64\"}}\n");
    } else if (!strcmp(cmd, "guest-get-host-name")) {
        sb_put(&s, "{\"return\": {\"host-name\": ");
        sb_jstr(&s, setup_computer_name());
        sb_put(&s, "}}\n");
    } else if (!strcmp(cmd, "guest-network-get-interfaces")) {
        char mac[24], ip[20];
        net_mac_str(net_present() ? net_mac() : (const uint8_t *)"\0\0\0\0\0\0", mac, sizeof(mac));
        for (char *c = mac; *c; c++) if (*c >= 'A' && *c <= 'F') *c = (char)(*c + 32);
        sb_put(&s, "{\"return\": [{\"name\": \"lo\", \"hardware-address\": \"00:00:00:00:00:00\", \"ip-addresses\": "
                   "[{\"ip-address-type\": \"ipv4\", \"ip-address\": \"127.0.0.1\", \"prefix\": 8}]}");
        if (net_present()) {
            sb_fmt(&s, ", {\"name\": \"eth0\", \"hardware-address\": \"%s\", \"ip-addresses\": [", mac);
            if (net_local_ip()) {
                net_ip_str(net_local_ip(), ip, sizeof(ip));
                sb_fmt(&s, "{\"ip-address-type\": \"ipv4\", \"ip-address\": \"%s\", \"prefix\": %d}", ip, prefix_bits(net_subnet()));
            }
            sb_fmt(&s, "], \"statistics\": {\"rx-bytes\": %u, \"rx-packets\": %u, \"rx-errs\": 0, \"rx-dropped\": 0, "
                       "\"tx-bytes\": %u, \"tx-packets\": %u, \"tx-errs\": 0, \"tx-dropped\": 0}}",
                   net_rx_bytes(), net_rx_packets(), net_tx_bytes(), net_tx_packets());
        }
        sb_put(&s, "]}\n");
    } else if (!strcmp(cmd, "guest-get-time")) {
        int64_t utc = (int64_t)rtc_unix_now() - (int64_t)services_tz() * 60;     // the clock keeps local time
        sb_fmt(&s, "{\"return\": %ld000000000}\n", (long)utc);
    } else if (!strcmp(cmd, "guest-get-timezone")) {
        int m = services_tz();
        sb_fmt(&s, "{\"return\": {\"offset\": %d, \"zone\": \"UTC%c%02d:%02d\"}}\n", m * 60, m < 0 ? '-' : '+', (m < 0 ? -m : m) / 60, (m < 0 ? -m : m) % 60);
    } else if (!strcmp(cmd, "guest-get-fsinfo")) {
        uint64_t total = vfs_frozen() ? g_fs_total : vfs_total_bytes();
        uint64_t used = total - (vfs_frozen() ? g_fs_free : vfs_free_bytes());
        sb_fmt(&s, "{\"return\": [{\"name\": \"C:\", \"mountpoint\": \"C:\\\\\", \"type\": \"vfat\", \"used-bytes\": %lu, \"total-bytes\": %lu, \"disk\": []}]}\n",
               (unsigned long)used, (unsigned long)total);
    } else if (!strcmp(cmd, "guest-get-vcpus")) {
#ifdef SERVER_BUILD
        // v5.6: every core the machine has; online = started (at most 8)
        extern int smp_cores(void);
        extern int smp_machine_cores(void);
        int run = smp_cores(), all = smp_machine_cores();
        if (all < run) all = run;
        if (all > 64) all = 64;
        sb_put(&s, "{\"return\": [");
        for (int i = 0; i < all; i++) {
            char e[96];
            ksnprintf(e, sizeof(e), "%s{\"online\": %s, \"can-offline\": false, \"logical-id\": %d}", i ? ", " : "", i < run ? "true" : "false", i);
            sb_put(&s, e);
        }
        sb_put(&s, "]}\n");
#else
        sb_put(&s, "{\"return\": [{\"online\": true, \"can-offline\": false, \"logical-id\": 0}]}\n");
#endif
    } else if (!strcmp(cmd, "guest-get-users")) {
        sb_put(&s, "{\"return\": []}\n");
    } else if (!strcmp(cmd, "guest-fsfreeze-status")) {
        sb_put(&s, vfs_frozen() ? "{\"return\": \"frozen\"}\n" : "{\"return\": \"thawed\"}\n");
    } else if (!strcmp(cmd, "guest-fsfreeze-freeze") || !strcmp(cmd, "guest-fsfreeze-freeze-list")) {
        // A backup: the file operation in progress ends, no other starts
        // until the thaw (a file operation writes several sectors: a
        // snapshot between them would be as consistent as a power cut).
        // The sizes guest-get-fsinfo reports are read first: while frozen
        // nothing here may touch the file system. Thawed after 60 s at
        // the latest, or when the machine shuts down. A second freeze is
        // refused as qemu-ga refuses it (before v5.5 it asked for the
        // sizes, whose lock the first freeze holds: the agent hung, and
        // with it the 60 s thaw, so C: stayed frozen).
        if (vfs_frozen()) {
            sb_put(&s, "{\"error\": {\"class\": \"GenericError\", \"desc\": \"The file systems are frozen already: thaw them first\"}}\n");
        } else {
            g_fs_total = vfs_total_bytes(); g_fs_free = vfs_free_bytes();
            vfs_freeze(); g_freeze_tick = pit_ticks(); kprintf("[qga] C: frozen for a backup\n");
            sb_put(&s, "{\"return\": 1}\n");
        }
    } else if (!strcmp(cmd, "guest-fsfreeze-thaw")) {
        int was = vfs_thaw();
        if (was) kprintf("[qga] C: thawed\n");
        sb_put(&s, was ? "{\"return\": 1}\n" : "{\"return\": 0}\n");
    } else if (!strcmp(cmd, "guest-fstrim")) {
        sb_put(&s, "{\"return\": {\"paths\": []}}\n");
    } else if (!strcmp(cmd, "guest-shutdown")) {
        char mode[16] = "powerdown";
        const char *mv; int ml;
        if (args && js_member(args, alen, "mode", &mv, &ml)) { js_t j = { mv, mv + ml, 0 }; js_string(&j, mode, sizeof(mode)); }
        extern int system_shutdown_now(int reboot);
        kprintf("[qga] the hypervisor asked for a %s\n", !strcmp(mode, "reboot") ? "restart" : "shutdown");
        if (vfs_thaw()) kprintf("[qga] C: thawed\n");
        system_shutdown_now(!strcmp(mode, "reboot"));
        return;                                      // no answer on success (as qemu-ga)
    } else {
        sb_put(&s, "{\"error\": {\"class\": \"CommandNotFound\", \"desc\": \"The command ");
        char c2[48]; int k = 0;
        for (const char *p = cmd; *p && k < 40; p++) if ((*p >= 'a' && *p <= 'z') || *p == '-' || (*p >= '0' && *p <= '9')) c2[k++] = *p;
        c2[k] = 0;
        sb_put(&s, c2[0] ? c2 : "(none)");
        sb_put(&s, " has not been found\"}}\n");
    }
    port_send(out, (uint32_t)s.n);
}

// ---------------------------------------------------------------- the incoming stream
static char g_in[4096];
static int g_in_n;
static void feed(const uint8_t *d, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        uint8_t c = d[i];
        if (c == 0xFF) { g_in_n = 0; continue; }         // guest-sync-delimited: start over
        if (g_in_n == 0 && c != '{') continue;           // noise between requests
        if (g_in_n >= (int)sizeof(g_in) - 1) { g_in_n = 0; continue; }
        g_in[g_in_n++] = (char)c;
        // a complete object: braces balanced outside strings
        int depth = 0, str = 0, esc = 0, done = 0;
        for (int k = 0; k < g_in_n; k++) {
            char ch = g_in[k];
            if (str) { if (esc) esc = 0; else if (ch == '\\') esc = 1; else if (ch == '"') str = 0; continue; }
            if (ch == '"') str = 1;
            else if (ch == '{') depth++;
            else if (ch == '}' && --depth == 0) { done = k + 1; break; }
        }
        if (done) { answer(g_in, done); g_in_n = 0; }
    }
}

static void port_open(int port) {
    if (g_port_ready) return;
    if (vq_setup(&g_prx, rxq(port), g_areas[2]) < 0 || vq_setup(&g_ptx, txq(port), g_areas[3]) < 0) {
        kprintf("[qga] cannot set up the queues of port %d\n", port);
        return;
    }
    for (int i = 0; i < NBUF; i++) vq_put(&g_prx, g_prx_buf[i], RXBUF, 1);
    notify(rxq(port));
    g_port = port;
    g_port_ready = 1;
    control((uint32_t)port, C_PORT_OPEN, 1);
    kprintf("[qga] guest agent on virtio-serial port %d\n", port);
}

static void on_control(const uint8_t *m, uint32_t len) {
    if (len < 8) return;
    uint32_t id; uint16_t ev, val;
    memcpy(&id, m, 4); memcpy(&ev, m + 4, 2); memcpy(&val, m + 6, 2);
    if (ev == C_PORT_ADD) control(id, C_PORT_READY, id < 32 ? 1 : 0);
    else if (ev == C_PORT_NAME && len > 8) {
        char name[64];
        uint32_t n = len - 8 < sizeof(name) - 1 ? len - 8 : sizeof(name) - 1;
        memcpy(name, m + 8, n); name[n] = 0;
        if (!strcmp(name, AGENT_NAME) && id < 32) port_open((int)id);
    } else if (ev == C_PORT_OPEN && (int)id == g_port) {
        g_host_open = val;
        g_in_n = 0;
    } else if (ev == C_PORT_REMOVE && (int)id == g_port) {
        g_port_ready = 0;
    }
}

static void qga_task(void *arg) {
    (void)arg;
    // (here, not in qga_init: waiting for the device needs the scheduler)
    control(0, C_DEVICE_READY, 1);
    for (;;) {
        task_sleep_ms(50);
        // a freeze nobody thawed (the backup went wrong): not for ever
        if (vfs_frozen() && g_freeze_tick && pit_ticks() - g_freeze_tick > 60 * 100) {
            vfs_thaw();
            kprintf("[qga] C: thawed after 60 s without a thaw from the hypervisor\n");
        }
        (void)in8(VIO_ISR);                                // ack (we poll)
        uint32_t len;
        uint8_t *b;
        while ((b = vq_get(&g_crx, &len)) != 0) {
            if (len <= sizeof(g_crx_buf[0])) on_control(b, len);
            vq_put(&g_crx, b, sizeof(g_crx_buf[0]), 1);
            notify(2);
        }
        if (!g_port_ready) continue;
        int on = services_get("qga") == 1;                 // (off: the hypervisor sees no agent)
        while ((b = vq_get(&g_prx, &len)) != 0) {
            if (on && len <= RXBUF) feed(b, len);
            vq_put(&g_prx, b, RXBUF, 1);
            notify(rxq(g_port));
        }
    }
}

void qga_init(void) {
    int n = pci_count();
    const pci_dev_t *dev = 0;
    for (int i = 0; i < n; i++) { const pci_dev_t *p = pci_at(i); if (p->vendor == VIRTIO_VENDOR && p->device == VIRTIO_CONSOLE) { dev = p; break; } }
    if (!dev) return;                                      // no guest agent configured
    for (int b = 0; b < 6 && !g_io; b++) { uint32_t bar = pci_read32(dev->bus, dev->slot, dev->fn, (uint8_t)(0x10 + b * 4)); if (bar & 1) g_io = (uint16_t)(bar & ~3u); }
    if (!g_io) { kprintf("[qga] virtio-serial has no I/O BAR\n"); return; }
    // The device is polled, but its interrupt line is usually shared with
    // the network card's (unmasked) one: a raised line nobody clears
    // would storm. qga_isr() (from irq_dispatch) clears it.
    g_irq = pci_read8(dev->bus, dev->slot, dev->fn, 0x3C);
    g_isr_on = 1;
    uint32_t cmd = pci_read32(dev->bus, dev->slot, dev->fn, 0x04) | 1 | 4;   // I/O space, bus master
    outl(0xCF8, 0x80000000u | ((uint32_t)dev->bus << 16) | ((uint32_t)dev->slot << 11) | ((uint32_t)dev->fn << 8) | 0x04);
    outl(0xCFC, cmd);
    out8(VIO_STATUS, 0);
    out8(VIO_STATUS, 1);                                   // acknowledge
    out8(VIO_STATUS, 1 | 2);                               // driver
    uint32_t host = in32(VIO_HOST_FEAT);
    if (!(host & F_MULTIPORT)) { kprintf("[qga] virtio-serial without multiport: no guest agent\n"); out8(VIO_STATUS, 0x80); return; }
    out32(VIO_GUEST_FEAT, F_MULTIPORT);
    if (vq_setup(&g_crx, 2, g_areas[0]) < 0 || vq_setup(&g_ctx, 3, g_areas[1]) < 0) {
        kprintf("[qga] cannot set up the control queues\n");
        out8(VIO_STATUS, 0x80);
        return;
    }
    out8(VIO_STATUS, 1 | 2 | 4);                           // driver ok
    for (int i = 0; i < NBUF; i++) vq_put(&g_crx, g_crx_buf[i], sizeof(g_crx_buf[0]), 1);
    notify(2);
    g_present = 1;
    if (!task_spawn_kernel("qga", qga_task, 0)) { kprintf("[qga] cannot start its task\n"); return; }
    kprintf("[qga] virtio-serial at %u:%u.%u io 0x%x: waiting for the guest agent port\n", dev->bus, dev->slot, dev->fn, g_io);
}

int qga_requests(void) { return (int)g_requests; }

// from irq_dispatch (interrupts off) on the device's line: reading the
// ISR clears the device's interrupt (the task finds the work by polling)
int qga_irq(void) { return g_isr_on && g_irq < 16 ? g_irq : -1; }
void qga_isr(void) { if (g_isr_on) (void)in8(VIO_ISR); }
