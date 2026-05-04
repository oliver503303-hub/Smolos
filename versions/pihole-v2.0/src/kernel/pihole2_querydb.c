// SmolOS Pi-hole Edition v2.0 — query database.
//
// Ring buffer of recent queries, always-on. Persisted to SmolFS file
// `qdb.log` on a 30-second timer + on graceful shutdown. The on-disk
// format is one line per entry, fixed-width-ish so it can be tailed
// from a host that pulls qdb.log via mkfs.smolfs export.
//
// Format on disk:
//   <unix_ts> <client_ip> <qtype> <blocked> <rcode> <reason> <name>\n
//
// Ring is 256 entries. Each entry is ~160 bytes — total ~40 KiB, fits
// comfortably in PMM. The 30-second flush window means a crash loses
// at most 30 s of queries (acceptable for a hobby box; v2.x bumps the
// flush cadence under load).

#include "kernel.h"
#include "io.h"
#include "pihole2.h"

static pihole2_querydb_entry_t g_ring[PIHOLE2_QDB_RING];
static int                     g_head;
static int                     g_filled;
static volatile uint64_t       g_total_logged;
static uint64_t                g_last_flush_tick;
static int                     g_inited;

void pihole2_querydb_init(void) {
    g_head = g_filled = 0;
    g_total_logged = 0;
    g_last_flush_tick = pit_ticks();
    g_inited = 1;
}

void pihole2_querydb_log(const pihole2_querydb_entry_t *e) {
    if (!e || !g_inited) return;
    cli();
    g_ring[g_head] = *e;
    g_head = (g_head + 1) % PIHOLE2_QDB_RING;
    if (g_filled < PIHOLE2_QDB_RING) g_filled++;
    g_total_logged++;
    sti();
}

int pihole2_querydb_count(void) { return g_filled; }

int pihole2_querydb_at(int idx, pihole2_querydb_entry_t *out) {
    if (idx < 0 || idx >= g_filled || !out) return 0;
    cli();
    int start = (g_head - g_filled + PIHOLE2_QDB_RING) % PIHOLE2_QDB_RING;
    int real  = (start + idx) % PIHOLE2_QDB_RING;
    *out = g_ring[real];
    sti();
    return 1;
}

uint64_t pihole2_querydb_total_logged(void) { return g_total_logged; }

// Render the ring as a UTF-8 text blob and write it to SmolFS. Best
// effort: if the FS isn't mounted (no disk), just return -1 without
// noise so a NIC-only / RAM-only boot doesn't spam the serial.
int pihole2_querydb_flush(void) {
    if (!g_inited) return -1;
    if (!sfs_mounted()) return -1;

    static char buf[64 * 1024];     // 64 KiB scratch — must NOT live on the stack.
    int p = 0;
    int n = pihole2_querydb_count();
    for (int i = 0; i < n; i++) {
        pihole2_querydb_entry_t e;
        if (!pihole2_querydb_at(i, &e)) break;
        int rem = (int)sizeof(buf) - p - 1;
        if (rem < 200) break;
        p += ksnprintf(buf + p, rem,
            "%lu %u.%u.%u.%u %u %u %u %s %s\n",
            (unsigned long)e.when_unix,
            (unsigned)((e.client_ip >> 24) & 0xFF),
            (unsigned)((e.client_ip >> 16) & 0xFF),
            (unsigned)((e.client_ip >>  8) & 0xFF),
            (unsigned)( e.client_ip        & 0xFF),
            (unsigned)e.qtype,
            (unsigned)e.blocked,
            (unsigned)e.rcode,
            e.reason[0] ? e.reason : "-",
            e.name[0]   ? e.name   : "-");
    }
    if (p == 0) return 0;
    return sfs_write("qdb.log", buf, (uint32_t)p);
}

// Background flush is driven by pihole2_audit_task() which sweeps
// every 5 s and flushes both the audit log and the qdb when 30 s
// have passed since the last flush.
