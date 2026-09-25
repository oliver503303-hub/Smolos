// SmolOS Server v5.6 Phase 6: memory settings and commands.
//
// C:\system\memory.cfg, read once C: is up (a line each, all optional):
//   cache=on        the disk cache (srv_bcache.c): on (the default) ...
//   cache=off       ... off ...
//   cache=N         ... or at most N MiB
//   swap=auto       the swap file (srv_swap.c): its size from the memory
//                   and C:'s free space (the default) ...
//   swap=off        ... none ...
//   swap=N          ... or N MiB
// Terminal: `mem` (where the memory is), `cache` (what the disk cache
// holds and how often it helped), `cache drop` (Administrators: forget it
// all), `swap` (the swap file), `swap tamper PID` (a test, Administrators).
#include "kernel.h"
#include "cmdshell.h"
#include "vfs.h"
#include "users.h"
#include "bcache.h"
#include "mm.h"
#include "proc_int.h"

static const char *DENIED = "Access is denied: only an Administrator can do that.";

// "key=value" lines of a small settings file: the value of key, or 0
static const char *cfg_value(const char *buf, const char *key, char *out, int cap) {
    int kl = (int)strlen(key);
    for (const char *p = buf; *p; ) {
        const char *e = p;
        while (*e && *e != '\n') e++;
        int len = (int)(e - p);
        if (len > 0 && p[len - 1] == '\r') len--;
        if (len > kl && !strncmp(p, key, kl) && p[kl] == '=') {
            int n = len - kl - 1;
            if (n >= cap) n = cap - 1;
            memcpy(out, p + kl + 1, n);
            out[n] = 0;
            return out;
        }
        p = *e ? e + 1 : e;
    }
    return 0;
}

static long strtol_k(const char *s) {
    long v = 0;
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return v;
}

static int parse_mib(const char *s, uint64_t *out) {
    uint64_t v = 0;
    if (!*s) return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || v > 1000000) return -1;
        v = v * 10 + (uint64_t)(*s - '0');
    }
    *out = v;
    return 0;
}

void mem_apply_config(void) {
    char buf[256], v[32];
    int64_t n = vfs_read_file("/system/memory.cfg", buf, sizeof(buf) - 1);
    if (n <= 0) return;
    buf[n] = 0;
    uint64_t mib;
    if (cfg_value(buf, "cache", v, sizeof(v))) {
        if (!strcmp(v, "off")) {
            bcache_set_limit(0, 0);
            kprintf("[cache] memory.cfg: the disk cache is off\n");
        } else if (!strcmp(v, "on")) {
            bcache_set_limit(1, 0);
        } else if (!parse_mib(v, &mib) && mib > 0) {
            bcache_set_limit(1, mib << 8);
            kprintf("[cache] memory.cfg: the disk cache holds at most %lu MiB\n", (unsigned long)mib);
        } else {
            kprintf("[cache] memory.cfg: cache=%s is not on, off or a number of MiB: left as it was\n", v);
        }
    }
    extern void swap_set_config(int mib);
    if (cfg_value(buf, "swap", v, sizeof(v))) {
        if (!strcmp(v, "off")) swap_set_config(0);
        else if (!strcmp(v, "auto")) swap_set_config(-1);
        else if (!parse_mib(v, &mib) && mib >= 64 && mib <= 1024) swap_set_config((int)mib);
        else kprintf("[swap] memory.cfg: swap=%s is not auto, off or 64 to 1024 (MiB): auto\n", v);
    }
}

static unsigned long kib(uint64_t frames) { return (unsigned long)(frames * 4); }

void mem_cache_cmd(cmd_ctx_t *c, int argc, char **argv) {
    char b[200];
    if (argc >= 2 && !strcmp(argv[1], "drop")) {
        if (!users_caller_is_admin()) { cmd_out(c, DENIED); return; }
        uint64_t had = bcache_frames();
        bcache_drop_all();
        ksnprintf(b, sizeof(b), "the disk cache forgot %lu KiB", kib(had));
        cmd_out(c, b);
        return;
    }
    if (argc >= 2) { cmd_out(c, "usage: cache [drop]"); return; }
    bcache_stats_t s;
    bcache_stats(&s);
    if (!s.on) { cmd_out(c, ata_present() ? "disk cache: off" : "disk cache: off (no IDE disk)"); return; }
    ksnprintf(b, sizeof(b), "disk cache: %lu KiB (at most %lu MiB; it grows only while more than %lu MiB of memory is free)",
              kib(s.frames), (unsigned long)(s.max_frames >> 8), (unsigned long)(s.floor_frames >> 8));
    cmd_out(c, b);
    uint64_t all = s.hit_secs + s.miss_secs;
    ksnprintf(b, sizeof(b), "  sectors read from the cache: %lu, from the disk: %lu (%lu%% from the cache), in %lu disk reads",
              (unsigned long)s.hit_secs, (unsigned long)s.miss_secs,
              (unsigned long)(all ? s.hit_secs * 100 / all : 0), (unsigned long)s.disk_reads);
    cmd_out(c, b);
    ksnprintf(b, sizeof(b), "  blocks given back for memory: %lu; forgotten (written around the cache): %lu",
              (unsigned long)s.evictions, (unsigned long)s.forgets);
    cmd_out(c, b);
}

void mem_swap_cmd(cmd_ctx_t *c, int argc, char **argv) {
    extern void swap_status(char *out, int cap);
    extern int swap_tamper(int pid);
    char b[240];
    if (argc >= 3 && !strcmp(argv[1], "tamper")) {
        if (!users_caller_is_admin()) { cmd_out(c, DENIED); return; }
        int r = swap_tamper((int)strtol_k(argv[2]));
        char t[120];
        ksnprintf(t, sizeof(t), "the tags of %d of its pages in the swap file were changed: it ends when it touches one", r);
        cmd_out(c, r > 0 ? t : r == 0 ? "none of its pages is in the swap file" : "no such program");
        return;
    }
    if (argc >= 2) { cmd_out(c, "usage: swap [tamper PID]"); return; }
    swap_status(b, sizeof(b));
    cmd_out(c, b);
}

// `mem`: where the memory is
void mem_cmd(cmd_ctx_t *c, int argc, char **argv) {
    (void)argc; (void)argv;
    extern uint64_t pak_shared_kib(void);
    extern int pak_verify(void);
    char b[240];
    if (argc >= 2 && !strcmp(argv[1], "verify")) {
        int bad = pak_verify();
        cmd_out(c, bad < 0 ? "shared code: off (each program has its own copy)" : bad ? "shared code: CHANGED (see the log)" : "shared code: every program as in the app pack");
        return;
    }
    uint64_t total = pmm_total_frames(), free = pmm_free_count_frames(), cache = bcache_frames();
    mm_counts_t m;
    mm_counts(&m);
    extern uint64_t vm_ram_frames(void);                   // VM Station (srv_vm.c)
    uint64_t vms = vm_ram_frames();
    uint64_t used = free + cache + m.program_frames + vms;
    uint64_t kern = total > used ? total - used : 0;
    ksnprintf(b, sizeof(b), "memory: %lu MiB; free %lu MiB, disk cache %lu MiB, programs %lu MiB, virtual machines %lu MiB, kernel %lu MiB",
              (unsigned long)(total >> 8), (unsigned long)(free >> 8), (unsigned long)(cache >> 8),
              (unsigned long)(m.program_frames >> 8), (unsigned long)(vms >> 8), (unsigned long)(kern >> 8));
    cmd_out(c, b);
    ksnprintf(b, sizeof(b), "  promised to programs: %lu MiB of at most %lu MiB (memory and swap, less what the kernel keeps); refused %lu times",
              (unsigned long)(m.committed >> 8), (unsigned long)(m.commit_limit >> 8), (unsigned long)m.commit_refused);
    cmd_out(c, b);
    ksnprintf(b, sizeof(b), "  pages given on first use: %lu; back from the swap file: %lu; shared code: %lu KiB",
              (unsigned long)m.faults_zero, (unsigned long)m.faults_swap, (unsigned long)pak_shared_kib());
    cmd_out(c, b);
    extern void swap_status(char *out, int cap);
    swap_status(b, sizeof(b));
    char line[260];
    ksnprintf(line, sizeof(line), "  %s", b);
    cmd_out(c, line);
    cmd_out(c, "  pid  program          memory   swapped   shared");
    for (int i = 0; i < PROC_MAX; i++) {
        proc_t *p = proc_slot(i);
        if (!p || p->state != P_RUNNING) continue;
        ksnprintf(b, sizeof(b), "  %-4d %-16s %5lu KiB %5lu KiB %5lu KiB", p->pid, p->name,
                  (unsigned long)(p->frames * 4), (unsigned long)(p->swapped * 4), (unsigned long)(p->shared * 4));
        cmd_out(c, b);
    }
}
