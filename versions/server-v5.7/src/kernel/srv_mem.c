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
//   wcache=on       v5.7: exFAT volumes' writes wait in the cache (the default) ...
//   wcache=off      ... or go to the disk at once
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
    // v5.7: the cache holds writes (exFAT volumes) unless wcache=off
    if (cfg_value(buf, "wcache", v, sizeof(v))) {
        if (!strcmp(v, "off")) { bcache_set_writeback(0); kprintf("[cache] memory.cfg: writes go to the disk at once (wcache=off)\n"); }
        else if (!strcmp(v, "on")) bcache_set_writeback(1);
        else kprintf("[cache] memory.cfg: wcache=%s is not on or off: left on\n", v);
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

// v5.7: key=value into C:\system\memory.cfg (that line replaced, or added;
// the others kept): 0, or -1
static int mem_cfg_set(const char *key, const char *val) {
    char *in = (char *)kmalloc(1024), *out = (char *)kmalloc(1100);
    if (!in || !out) { kfree(in); kfree(out); return -1; }
    uint32_t old = cred_enter_system();
    int64_t n = vfs_read_file("/system/memory.cfg", in, 1023);
    if (n < 0) n = 0;
    in[n] = 0;
    int kl = (int)strlen(key), o = 0, done = 0;
    for (const char *p = in; *p; ) {
        const char *e = p;
        while (*e && *e != '\n') e++;
        int len = (int)(e - p);
        if (len > kl && !strncmp(p, key, kl) && p[kl] == '=') {
            if (!done) o += ksnprintf(out + o, 1100 - o, "%s=%s\n", key, val);
            done = 1;
        } else if (len && o + len + 1 < 1100) { memcpy(out + o, p, len); o += len; out[o++] = '\n'; }
        p = *e ? e + 1 : e;
    }
    if (!done && o < 1100) o += ksnprintf(out + o, 1100 - o, "%s=%s\n", key, val);
    int r = vfs_write_file("/system/memory.cfg", out, (uint64_t)o) < 0 ? -1 : 0;
    cred_leave(old);
    kfree(in);
    kfree(out);
    return r;
}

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
    // v5.7: `cache write on|off`: exFAT volumes' writes wait in the cache or
    // go to the disk at once, from now on and after restarts (memory.cfg)
    if (argc >= 3 && !strcmp(argv[1], "write") && (!strcmp(argv[2], "on") || !strcmp(argv[2], "off"))) {
        if (!users_caller_is_admin()) { cmd_out(c, DENIED); return; }
        int on = !strcmp(argv[2], "on");
        extern int vfs_vol_lock(void);
        extern void vfs_vol_unlock(void);
        vfs_vol_lock();                                   // (off: what is held goes to the disk first, under the file lock)
        bcache_set_writeback(on);
        vfs_vol_unlock();
        if (mem_cfg_set("wcache", on ? "on" : "off") < 0) { cmd_out(c, "the setting is on now, but C:\\system\\memory.cfg could not be written"); return; }
        kprintf("[cache] an Administrator turned the write cache %s\n", on ? "on" : "off");
        cmd_out(c, on ? "write cache: on (exFAT volumes' writes wait in memory, at most 5 seconds)" : "write cache: off (writes go to the disk at once)");
        return;
    }
    bcache_stats_t s;
    bcache_stats(&s);
    if (argc >= 2 && !strcmp(argv[1], "config")) {        // v5.7: for Storage Manager (key=value)
        ksnprintf(b, sizeof(b), "on=%d", s.on); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "write=%s", s.wb_on ? "on" : "off"); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "bytes=%lu", (unsigned long)(s.frames * 4096)); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "max_bytes=%lu", (unsigned long)(s.max_frames * 4096)); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "held_bytes=%lu", (unsigned long)(s.dirty_secs * 512)); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "hit_percent=%lu", (unsigned long)(s.hit_secs + s.miss_secs ? s.hit_secs * 100 / (s.hit_secs + s.miss_secs) : 0));
        cmd_out(c, b);
        return;
    }
    if (argc >= 2) { cmd_out(c, "usage: cache [drop | write on|off | config]"); return; }
    if (!s.on) { cmd_out(c, sysdisk_present() ? "disk cache: off" : "disk cache: off (no disk)"); return; }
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
    // v5.7: write-back (exFAT volumes)
    if (s.wb_on)
        ksnprintf(b, sizeof(b), "  writes held for the disk (exFAT volumes): %lu KiB now; %lu KiB written into the cache, %lu KiB to the disk in %lu rounds, %lu failed",
                  (unsigned long)(s.dirty_secs / 2), (unsigned long)(s.wb_secs / 2), (unsigned long)(s.flushed_secs / 2),
                  (unsigned long)s.rounds, (unsigned long)s.flush_errors);
    else
        ksnprintf(b, sizeof(b), "  writes go to the disk at once (memory.cfg wcache=off)");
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
