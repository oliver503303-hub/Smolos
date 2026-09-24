// SmolOS Pi-hole Edition v2.0 — audit log.
//
// Every state-changing operation goes through pihole2_audit_log().
// Records are appended to a 128-entry RAM ring + persisted to
// SmolFS `audit.log` on a 30-second timer (and from
// pihole2_audit_flush() on demand). Each line is timestamped with
// the wall-clock unix time from rtc_unix().
//
// The audit_task also drives the qdb flush so we have one persistent
// background sink rather than two.

#include "kernel.h"
#include "io.h"
#include "pihole2.h"

#define AUDIT_RING 128
#define AUDIT_LINE 160

typedef struct {
    char     line[AUDIT_LINE];
    uint8_t  used;
} audit_entry_t;

static audit_entry_t g_ring[AUDIT_RING];
static int           g_head;
static int           g_filled;
static int           g_inited;

void pihole2_audit_init(void) {
    g_head = g_filled = 0;
    for (int i = 0; i < AUDIT_RING; i++) g_ring[i].used = 0;
    g_inited = 1;
    pihole2_audit_log("system", "init", "pihole2 audit log online");
}

void pihole2_audit_log(const char *actor, const char *action,
                       const char *detail) {
    if (!g_inited) return;
    cli();
    audit_entry_t *e = &g_ring[g_head];
    uint64_t now = rtc_unix_now();
    ksnprintf(e->line, sizeof(e->line), "%lu %s %s %s",
              (unsigned long)now,
              actor ? actor : "-", action ? action : "-",
              detail ? detail : "");
    e->used = 1;
    g_head = (g_head + 1) % AUDIT_RING;
    if (g_filled < AUDIT_RING) g_filled++;
    sti();

    // Tee to serial so the operator sees admin actions live.
    kprintf("[audit] %s\n", e->line);
}

int pihole2_audit_recent_count(void) { return g_filled; }

int pihole2_audit_recent_at(int idx, char *out, int cap) {
    if (idx < 0 || idx >= g_filled || !out || cap <= 0) return 0;
    cli();
    int start = (g_head - g_filled + AUDIT_RING) % AUDIT_RING;
    int real  = (start + idx) % AUDIT_RING;
    int n = 0;
    while (n < cap - 1 && g_ring[real].line[n]) {
        out[n] = g_ring[real].line[n];
        n++;
    }
    out[n] = 0;
    sti();
    return 1;
}

int pihole2_audit_flush(void) {
    if (!g_inited) return -1;
    if (!fs_uses_disk()) return -1;
    static char buf[AUDIT_RING * AUDIT_LINE + 64];
    int p = 0;
    for (int i = 0; i < g_filled; i++) {
        char line[AUDIT_LINE];
        if (!pihole2_audit_recent_at(i, line, sizeof(line))) break;
        int rem = (int)sizeof(buf) - p - 1;
        if (rem < AUDIT_LINE + 2) break;
        p += ksnprintf(buf + p, rem, "%s\n", line);
    }
    if (p == 0) return 0;
    return fs_write("audit.log", buf, (uint32_t)p);
}

// Background task: every 5 s tick, every 30 s do a full flush. Also
// observes the qdb so an admin doesn't need a separate audit_task /
// querydb_task. Spawned by kmain.
void pihole2_audit_task(void *arg) {
    (void)arg;
    uint64_t last_flush = 0;
    for (;;) {
        task_sleep_ms(5000);
        uint64_t now = pit_ticks();
        if (now - last_flush > 3000) {       // 30 s @ 100 Hz
            pihole2_audit_flush();
            pihole2_querydb_flush();
            last_flush = now;
        }
    }
}
