// SmolOS — the resource counters (v5.5).
//
// SYS_STATS returns counters for the web admin's Resource Monitor: CPU
// (ticks the idle task had the CPU), network and disk traffic, memory,
// the address, what the network settings chose, and so on. (The system
// log ring that used to live here is klog.c.)
#include "kernel.h"
#include "io.h"
#include "net.h"
#include "tcp.h"
#include "vfs.h"
#include "smolos/abi.h"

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
    s->mem_free = (uint64_t)mem_available_frames() * 4096;   // v5.6 Phase 6: the disk cache counts as free
#ifdef SERVER_BUILD
    {
        extern uint64_t bcache_frames(void), mm_program_frames(void), swap_total_slots(void), swap_used_slots(void);
        s->mem_cache = bcache_frames() * 4096;
        s->mem_programs = mm_program_frames() * 4096;
        s->swap_total = swap_total_slots() * 4096;
        s->swap_used = swap_used_slots() * 4096;
    }
#endif
    s->heap_used = kheap_used_bytes(); s->heap_total = kheap_total_bytes();
    s->vol_total = vfs_total_bytes(); s->vol_free = vfs_free_bytes();
    s->vol_on_disk = (uint32_t)vfs_uses_disk();
    s->procs = (uint32_t)proc_count();
    int ids[16]; const char *names[16];
    task_list_snapshot(ids, names, 16);
    for (int i = 0; i < 16 && ids[i]; i++) s->tasks++;
    int conns, listens;
    tcp_counts(&conns, &listens);                   // v5.6 Phase 4: one visit to the network's core
    s->tcp_conns = (uint32_t)conns; s->tcp_listen = (uint32_t)listens;
    s->ip = net_local_ip(); s->mask = net_subnet(); s->gateway = net_gateway_ip(); s->dns = net_dns_ip();
    s->addr_source = net_addr_source ? net_addr_source() : (s->ip ? 1 : 0);
    s->link_up = net_present() && net_link_up();
    s->desktop = setup_desktop_on ? (uint32_t)setup_desktop_on() : 1;
#ifdef SERVER_BUILD
    s->edition = 1;
    extern int smp_cores(void);
    s->cores = (uint32_t)smp_cores();       // v5.6
    for (int n = 0; n < (int)s->cores && n < 8; n++) {      // v5.6 Phase 5: each core's busy time
        uint64_t sw, busy, idle;
        sched_core_stats(n, &sw, &busy, &idle);
        s->core_busy[n] = busy; s->core_all[n] = busy + idle;
    }
#else
    s->cores = 1;
#endif
    uint64_t now = rtc_unix_now(), up = s->ticks / 100;
    s->boot_unix = now > up ? now - up : 0;
    const char *b = cpu_brand();
    strncpy(s->cpu, b ? b : "", sizeof(s->cpu) - 1);
}
