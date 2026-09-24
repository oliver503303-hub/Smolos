// SmolOS — the system log ring and the resource counters (v5.5).
//
// Everything the kernel and the programs print to the serial log
// (kprintf, and a program's stdout through SYS_WRITE) is also kept in a
// 64 KiB ring in memory, one line per message, each line starting with
// the PIT tick count when it began and a tab. SYS_KLOG reads whole lines
// from it (Administrators only: the log names accounts and files); the
// web admin's Log Center shows them and keeps a copy on the disk.
//
// SYS_STATS returns counters for the web admin's Resource Monitor: CPU
// (ticks the idle task had the CPU), network and disk traffic, memory,
// the address, what the network settings chose, and so on.
#include "kernel.h"
#include "io.h"
#include "net.h"
#include "tcp.h"
#include "vfs.h"
#include "smolos/abi.h"

#define KLOG_SIZE (64 * 1024)
static char     g_klog[KLOG_SIZE];
static uint64_t g_klog_head;                 // bytes ever written; the next byte goes to head % size
static int      g_klog_bol = 1;              // the next byte starts a line

static void klog_put(char c) { g_klog[g_klog_head % KLOG_SIZE] = c; g_klog_head++; }

void klog_putc(char c) {
    if (c == '\r') return;
    uint64_t fl = irq_save_cli();
    if (g_klog_bol) {
        char d[24]; int n = 0;
        uint64_t t = pit_ticks();
        do { d[n++] = (char)('0' + t % 10); t /= 10; } while (t && n < 20);
        while (n) klog_put(d[--n]);
        klog_put('\t');
        g_klog_bol = 0;
    }
    klog_put(c);
    if (c == '\n') g_klog_bol = 1;
    irq_restore(fl);
}

// Whole lines from *pos on (at most cap bytes); *pos moves past them.
// A position older than the ring starts at the oldest whole line.
int64_t klog_read(uint64_t *pos, char *out, uint64_t cap) {
    if (!cap) return 0;
    uint64_t fl = irq_save_cli();
    uint64_t head = g_klog_head, p = *pos;
    uint64_t oldest = head > KLOG_SIZE ? head - KLOG_SIZE : 0;
    if (p > head) p = head;                               // a position from before a restart
    if (p < oldest) {
        p = oldest;
        while (p < head && g_klog[p % KLOG_SIZE] != '\n') p++;   // skip the cut line
        if (p < head) p++;
    }
    uint64_t n = head - p;
    if (n > cap) n = cap;
    uint64_t whole = 0;
    for (uint64_t i = 0; i < n; i++) {
        char c = g_klog[(p + i) % KLOG_SIZE];
        out[i] = c;
        if (c == '\n') whole = i + 1;
    }
    *pos = p + whole;
    irq_restore(fl);
    return (int64_t)whole;
}

// ---- counters ----
static uint64_t g_idle_ticks;
static uint64_t g_disk_rd_sec, g_disk_wr_sec, g_disk_rd, g_disk_wr;

void sysstat_idle_tick(void) { g_idle_ticks++; }
void sysstat_disk(int write, uint32_t sectors) {
    if (write) { g_disk_wr++; g_disk_wr_sec += sectors; }
    else { g_disk_rd++; g_disk_rd_sec += sectors; }
}

extern uint32_t net_addr_source(void) __attribute__((weak));
extern int setup_desktop_on(void) __attribute__((weak));

void sysstat_fill(smol_stats_t *s) {
    memset(s, 0, sizeof(*s));
    s->ticks = pit_ticks();
    s->idle_ticks = g_idle_ticks;
    s->net_rx_bytes = net_rx_bytes(); s->net_tx_bytes = net_tx_bytes();
    s->net_rx_packets = net_rx_packets(); s->net_tx_packets = net_tx_packets();
    s->disk_read_sectors = g_disk_rd_sec; s->disk_write_sectors = g_disk_wr_sec;
    s->disk_reads = g_disk_rd; s->disk_writes = g_disk_wr;
    s->mem_total = (uint64_t)pmm_total_frames() * 4096;
    s->mem_free = (uint64_t)pmm_free_count_frames() * 4096;
    s->heap_used = kheap_used_bytes(); s->heap_total = kheap_total_bytes();
    s->vol_total = vfs_total_bytes(); s->vol_free = vfs_free_bytes();
    s->vol_on_disk = (uint32_t)vfs_uses_disk();
    s->procs = (uint32_t)proc_count();
    int ids[16]; const char *names[16];
    task_list_snapshot(ids, names, 16);
    for (int i = 0; i < 16 && ids[i]; i++) s->tasks++;
    for (int i = 0; i < TCP_MAX_CONNS; i++) {
        int cid, st; uint32_t rip, rxq, txq; uint16_t rport, lport;
        if (tcp_info(i, &cid, &st, &rip, &rport, &lport, &rxq, &txq) == 0) s->tcp_conns++;
    }
    for (int i = 0; i < TCP_MAX_LISTEN; i++) { uint16_t port; int q; if (tcp_listen_info(i, &port, &q) == 0) s->tcp_listen++; }
    s->ip = net_local_ip(); s->mask = net_subnet(); s->gateway = net_gateway_ip(); s->dns = net_dns_ip();
    s->addr_source = net_addr_source ? net_addr_source() : (s->ip ? 1 : 0);
    s->link_up = net_present() && net_link_up();
    s->desktop = setup_desktop_on ? (uint32_t)setup_desktop_on() : 1;
#ifdef SERVER_BUILD
    s->edition = 1;
#endif
    uint64_t now = rtc_unix_now(), up = s->ticks / 100;
    s->boot_unix = now > up ? now - up : 0;
    const char *b = cpu_brand();
    strncpy(s->cpu, b ? b : "", sizeof(s->cpu) - 1);
}
