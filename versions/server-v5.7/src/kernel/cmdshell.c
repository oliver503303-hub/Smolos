// SmolOS — the command interpreter (v5.1).
//
// The commands of the Terminal window (help, ls, cd, cat, cp, services,
// web, ...) live here so that the SSH server can offer the same shell:
// the Terminal calls cmd_run() on the WM task, and SYS_SHELL calls it on
// the task of the sshd process for a remote session. Output goes to the
// context's line callback, one line at a time.
//
// Commands run one at a time under a small task lock: several of them
// keep large buffers in file statics (off the 16 KiB kernel stacks), and
// the kernel heap dump reports through a static sink. A remote session
// (c->remote) cannot use the commands that open desktop windows.

#include "kernel.h"
#include "vfs.h"
#include "tcp.h"
#include "net.h"
#include "io.h"
#include "services.h"
#include "httpd.h"
#include "wm.h"
#include "cmdshell.h"
#include "users.h"
#include "netcfg.h"
#include "smolos/version.h"

extern int system_shutdown(int reboot);                 // shutdown.c (v5.5)
extern int64_t klog_read(uint64_t *pos, char *out, uint64_t cap);   // klog.c
#ifdef SERVER_BUILD
#define EDITION_NAME "Server"
extern int srv_desktop_running(void);                   // srv_console.c (v5.6)
#else
#define EDITION_NAME SMOLOS_EDITION_DESKTOP
#endif

#define CMD_COLS 96

void cmd_out(cmd_ctx_t *c, const char *text) {
    // split on newlines; the sink gets one line at a time
    char buf[256];
    int n = 0;
    for (const char *p = text; ; p++) {
        if (*p == '\r') continue;                     // CR LF files (logs, Notepad) print as LF
        if (*p == '\n' || *p == 0 || n == (int)sizeof(buf) - 1) {
            buf[n] = 0;
            if (c->line) c->line(c, buf);
            n = 0;
            if (*p == 0) break;
            if (*p != '\n') buf[n++] = *p;
            continue;
        }
        buf[n++] = *p;
    }
}

// v5.0: paths typed at the prompt are relative to the working directory.
static int t_path(cmd_ctx_t *c, const char *arg, char *canon) {
    return vfs_normalize(c->cwd[0] ? c->cwd : "/", arg, canon, VFS_PATH_MAX);
}
// Commands run one at a time (some keep big buffers in statics).
static volatile int g_cmd_locked;
static task_t *g_cmd_owner;                   // v5.6: the task holding it, and its id
static int     g_cmd_owner_id;
static void cmd_lock(void) {
    for (;;) {
        uint64_t fl = irq_save_cli();
        if (!g_cmd_locked) {
            g_cmd_locked = 1;
            g_cmd_owner = task_current(); g_cmd_owner_id = task_id(g_cmd_owner);
            irq_restore(fl);
            return;
        }
        // v5.6: a command whose task died inside it (a fault in the
        // kernel ends that program) never unlocks: every shell (web
        // admin, SSH, serial console) waited for good. Its task is gone:
        // the lock is taken over.
        if (g_cmd_owner && (task_is_dead(g_cmd_owner) || task_id(g_cmd_owner) != g_cmd_owner_id)) {
            g_cmd_owner = task_current(); g_cmd_owner_id = task_id(g_cmd_owner);
            irq_restore(fl);
            kprintf("[shell] a command ended with its task: the shell lock was freed\n");
            return;
        }
        irq_restore(fl);
        sched_yield();
    }
}
static void cmd_unlock(void) { g_cmd_owner = 0; g_cmd_locked = 0; }

// Streaming copy through the VFS (any size). Returns bytes or -errno.
// v5.5: the copy itself runs without the shell lock (its buffer is its
// own): a Standard user copying a big file held up every other shell
// before, the web admin's power buttons and settings, the serial
// console, the desktop's Terminal, even the "kill" that could stop it.
static int64_t t_copy(const char *from, const char *to) {
    vfs_stat_t st;
    if (vfs_stat(from, &st) < 0) return -VFS_ENOENT;
    if (st.is_dir) return -VFS_EISDIR;
    char dst[VFS_PATH_MAX];
    strncpy(dst, to, VFS_PATH_MAX - 1); dst[VFS_PATH_MAX - 1] = 0;
    vfs_stat_t dst_st;
    if (vfs_stat(to, &dst_st) == 0 && dst_st.is_dir) {
        // copy into a folder: keep the file name
        const char *base = from; for (const char *p = from; *p; p++) if (*p == '/') base = p + 1;
        ksnprintf(dst, sizeof(dst), "%s%s%s", to, strcmp(to, "/") ? "/" : "", base);
    }
    uint8_t *buf = (uint8_t *)kmalloc(8192);
    if (!buf) return -VFS_ENOMEM;
    int in = vfs_open(from, VFS_O_RDONLY);
    if (in < 0) { kfree(buf); return in; }
    int out = vfs_open(dst, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC);
    if (out < 0) { vfs_close(in); kfree(buf); return out; }
    int64_t total = 0, rc = 0;
    cmd_unlock();
    for (;;) {
        int64_t n = vfs_read(in, buf, 8192);
        if (n < 0) { rc = n; break; }
        if (n == 0) break;
        int64_t w = vfs_write(out, buf, (uint64_t)n);
        if (w != n) { rc = w < 0 ? w : -VFS_ENOSPC; break; }
        total += n;
    }
    cmd_lock();
    vfs_close(in); vfs_close(out);
    kfree(buf);
    return rc < 0 ? rc : total;
}

// kheap_dump() wants a context-free line sink. Commands run one at a
// time under the shell lock, so a file static is safe.
static cmd_ctx_t *g_heap_sink;
static void t_heap_line(const char *line) { if (g_heap_sink) cmd_out(g_heap_sink, line); }

// v5.5: "2026-09-23" / "20:15[:00]": up to max numbers split by sep;
// returns how many, or -1 when something else is in the text.
static int t_nums(const char *q, char sep, int *v, int max) {
    int k = 0;
    while (*q && k < max) {
        int d = 0, x = 0;
        while (*q >= '0' && *q <= '9' && d < 4) { x = x * 10 + (*q++ - '0'); d++; }
        if (!d) return -1;
        v[k++] = x;
        if (*q == sep) q++;
        else if (*q) return -1;
    }
    return *q ? -1 : k;
}

// bounded strcat (the kernel has no strncat)
static void t_cat(char *dst, size_t cap, const char *src) {
    size_t l = strlen(dst);
    while (*src && l + 1 < cap) dst[l++] = *src++;
    dst[l] = 0;
}

// v5.4: commands run as the user of the task that runs them (the
// logged-on user in the Terminal, the SSH user over the network): file
// commands are held to that user's rights by vfs.c, and the commands
// that change the system say so when a Standard user tries them.
static const char *DENIED = "Access is denied: only an Administrator can do that.";
static void who_name(char *out, int cap) {
    user_info_t u;
    uint32_t me = cred_current();
    if (me == ACC_UID_SYSTEM) strncpy(out, "SYSTEM", (size_t)cap);
    else if (users_get(me, &u) == 0) strncpy(out, u.name, (size_t)cap);
    else strncpy(out, "nobody", (size_t)cap);
    out[cap - 1] = 0;
}

// v5.6: the Server's shells over the network and on the serial console
// may start programs from the app pack (Administrators): without the
// desktop they run without a window, their output going to the log. The
// desktop's own apps and "open" still need the desktop.
#ifdef SERVER_BUILD
#define SERVER_RUN_REMOTE 1
#else
#define SERVER_RUN_REMOTE 0
#endif

// "run <program> [arguments]": any program in the app pack (the C
// programs from user/progs) runs as a process with the rest of the line
// as its arguments; "run list" names them.
static void run_program(cmd_ctx_t *c, int argc, char **argv) {
    const uint8_t *pd; uint32_t psz;
    if (pak_find(argv[1], &pd, &psz) == 0) {
        char args[160]; args[0] = 0;
        for (int i = 2; i < argc; i++) {
            if (i > 2) t_cat(args, sizeof(args), " ");
            // v5.6: an argument that was quoted ("two words", "") stays one
            int q = !argv[i][0] || strchr(argv[i], ' ');
            if (q) t_cat(args, sizeof(args), "\"");
            t_cat(args, sizeof(args), argv[i]);
            if (q) t_cat(args, sizeof(args), "\"");
        }
        int pid = proc_spawn_as(argv[1], args, 0, cred_current(), c->cwd);   // v5.4: as you, in this folder
        char b[120];
        if (pid <= 0) ksnprintf(b, sizeof(b), "could not start %s", argv[1]);
#ifdef SERVER_BUILD
        else if (!srv_desktop_running())
            ksnprintf(b, sizeof(b), "started %s (pid %d): no window here, its output goes to the log ('log')", argv[1], pid);
#endif
        else ksnprintf(b, sizeof(b), "started %s (pid %d)", argv[1], pid);
        cmd_out(c, b);
    } else if (!strcmp(argv[1], "list")) {
        cmd_out(c, "programs in the app pack:");
        char row[CMD_COLS + 1]; row[0] = 0;
        for (int i = 0; i < pak_count(); i++) {
            const char *nm = pak_name_at(i);
            if (strlen(row) + strlen(nm) + 2 > 70) { cmd_out(c, row); row[0] = 0; }
            t_cat(row, sizeof(row), "  ");
            t_cat(row, sizeof(row), nm);
        }
        if (row[0]) cmd_out(c, row);
    } else {
        cmd_out(c, "unknown app (try 'run list')");
    }
}

#ifdef SERVER_BUILD
// ----------------------------------------------------------------------
// v5.6 Phase 6, measured before anything changes (tools/bench_srv.py
// reads both): `disk stats`, what the disk did since the start (ata.c's
// counters) and how busy core 0 was (it moves every byte); `disk bench`
// (Administrators), how fast the disk is now: raw reads of C: (nothing is
// written), then 4 MiB through the file system in 32 KiB calls, as a
// program writes: C:\system\bench.tmp, read back and deleted.
// ----------------------------------------------------------------------
static inline uint64_t cmd_tsc(void) {
    uint32_t lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}
static unsigned long ms_of(uint64_t tsc) { return (unsigned long)(smp_tsc_us(tsc) / 1000); }
static unsigned long us_each(uint64_t tsc, uint64_t n) { return n ? (unsigned long)smp_tsc_us(tsc / n) : 0; }

static void disk_stats(cmd_ctx_t *c) {
    char b[200];
    ata_stats_t s;
    sysdisk_stats(&s);
    uint64_t khz = smp_tsc_khz();
    char m[140];
    sysdisk_mode(m, sizeof(m));                         // (step 2: how the disk is driven)
    ksnprintf(b, sizeof(b), "the disk: %s", m);
    cmd_out(c, b);
    if (khz) ksnprintf(b, sizeof(b), "disk commands since the start (timed with the TSC, %lu MHz):", (unsigned long)(khz / 1000));
    else ksnprintf(b, sizeof(b), "disk commands since the start (the TSC's rate is not known yet: no times):");
    cmd_out(c, b);
    static const char *const kind[ATA_ST_KINDS] = { "read ", "write", "flush" };
    for (int k = 0; k < ATA_ST_KINDS; k++) {
        uint64_t n = s.cmds[k], per = n ? s.sectors[k] * 10 / n : 0;     // sectors a command, in tenths
        if (k == ATA_ST_FLUSH)
            ksnprintf(b, sizeof(b), "  %s %8lu commands, %lu ms in all, %lu us each", kind[k], (unsigned long)n,
                      ms_of(s.tsc[k]), us_each(s.tsc[k], n));
        else
            ksnprintf(b, sizeof(b), "  %s %8lu commands, %lu sectors (%lu.%lu a command), %lu ms in all, %lu us each", kind[k],
                      (unsigned long)n, (unsigned long)s.sectors[k], (unsigned long)(per / 10), (unsigned long)(per % 10),
                      ms_of(s.tsc[k]), us_each(s.tsc[k], n));
        cmd_out(c, b);
    }
    for (int k = 0; k < 2; k++) {
        int p = ksnprintf(b, sizeof(b), "  %s by sectors a command:", k ? "writes" : "reads ");
        for (int i = 0; i < ATA_ST_SIZES; i++) {
            uint32_t lo = 1u << i, hi = i == ATA_ST_SIZES - 1 ? ATA_MAX_SECTORS : (2u << i) - 1;
            if (lo == hi) p += ksnprintf(b + p, sizeof(b) - p, " %u: %lu", lo, (unsigned long)s.sizes[k][i]);
            else p += ksnprintf(b + p, sizeof(b) - p, " %u-%u: %lu", lo, hi, (unsigned long)s.sizes[k][i]);
        }
        cmd_out(c, b);
    }
    ksnprintf(b, sizeof(b), "  failed commands %lu; callers that waited for the disk %lu, %lu ms in all",
              (unsigned long)s.errors, (unsigned long)s.waits, ms_of(s.wait_tsc));
    cmd_out(c, b);
    uint64_t sw, busy, idle;
    sched_core_stats(0, &sw, &busy, &idle);
    ksnprintf(b, sizeof(b), "  core 0 (it moves every byte): busy %lu ms, idle %lu ms since the start", ms_of(busy), ms_of(idle));
    cmd_out(c, b);
}

#define BENCH_FILE  "/system/bench.tmp"
#define BENCH_CALL  (32 * 1024)
#define BENCH_CALLS 128                         // 4 MiB
static uint64_t bench_word(uint32_t call, uint32_t i) { return ((uint64_t)call << 32 | i) * 0x9E3779B97F4A7C15ull; }
static unsigned long hundredths(uint64_t bytes, uint64_t us) { return us ? (unsigned long)(bytes * 100 / us) : 0; }   // MB/s x 100

static void disk_bench(cmd_ctx_t *c) {
    static volatile int running;
    char b[200];
    if (!users_caller_is_admin()) { cmd_out(c, DENIED); return; }
    uint32_t lba = 0, len = 0;
    vfs_partition(&lba, &len);
    if (!sysdisk_present() || !vfs_uses_disk() || !lba || len < 4096) { cmd_out(c, "C: is not on a disk: nothing to measure"); return; }
    if (!smp_tsc_khz()) { cmd_out(c, "the TSC's rate is not known yet: try again in a moment"); return; }
    if (__atomic_exchange_n(&running, 1, __ATOMIC_ACQUIRE)) { cmd_out(c, "a disk bench is running already"); return; }
    uint8_t *buf = (uint8_t *)kmalloc(128 * 512);
    if (!buf) { cmd_out(c, "no memory for the bench"); __atomic_store_n(&running, 0, __ATOMIC_RELEASE); return; }

    // 1. the same 2 MiB at the start of C: in commands of 1, 8, 64 and 128 sectors
    cmd_out(c, "raw reads of C: (nothing is written), 2 MiB for each size:");
    static const uint32_t sizes[] = { 1, 8, 64, 128 };
    for (int i = 0; i < 4; i++) {
        uint32_t n = sizes[i], cmds = 0;
        int bad = 0;
        uint64_t t0 = cmd_tsc();
        for (uint32_t s = 0; s + n <= 4096; s += n, cmds++)
            if (sysdisk_read_sectors(lba + s, n, buf) < 0) { bad = 1; break; }
        uint64_t us = smp_tsc_us(cmd_tsc() - t0);
        unsigned long r = hundredths((uint64_t)cmds * n * 512, us);
        ksnprintf(b, sizeof(b), "  %3u sector%s a command: %4u commands, %lu us each, %lu.%02lu MB/s%s", n, n == 1 ? " " : "s",
                  cmds, (unsigned long)(cmds ? us / cmds : 0), r / 100, r % 100, bad ? "; a read FAILED" : "");
        cmd_out(c, b);
    }

    // 2. through the file system (C:\system is the kernel's: as SYSTEM).
    // It takes a while: the shell lock is let go meanwhile (the other
    // shells go on; the buffer is this call's own), nothing is printed.
    cmd_out(c, "C:\\system\\bench.tmp through the file system, 4 MiB in 32 KiB calls:");
    if (vfs_free_bytes() < (5ull << 20)) {
        cmd_out(c, "  not enough free space on C: (the bench needs 5 MiB)");
        kfree(buf);
        __atomic_store_n(&running, 0, __ATOMIC_RELEASE);
        return;
    }
    ata_stats_t a0, a1, a2, a3;
    uint64_t wt = 0, rt = 0;
    int wcalls = 0, rcalls = 0, wrong = 0, gone;
    uint32_t old = cred_enter_system();
    cmd_unlock();
    int h = vfs_open(BENCH_FILE, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC);
    sysdisk_stats(&a0);
    for (int i = 0; h >= 0 && i < BENCH_CALLS; i++) {
        uint64_t *w = (uint64_t *)buf;
        for (uint32_t k = 0; k < BENCH_CALL / 8; k++) w[k] = bench_word((uint32_t)i, k);
        uint64_t t = cmd_tsc();
        int64_t r = vfs_write(h, buf, BENCH_CALL);
        wt += cmd_tsc() - t;
        if (r != BENCH_CALL) break;
        wcalls++;
    }
    sysdisk_stats(&a1);
    if (h >= 0) vfs_close(h);
    h = wcalls == BENCH_CALLS ? vfs_open(BENCH_FILE, VFS_O_RDONLY) : -1;
    sysdisk_stats(&a2);
    for (int i = 0; h >= 0 && i < BENCH_CALLS; i++) {
        uint64_t t = cmd_tsc();
        int64_t r = vfs_read(h, buf, BENCH_CALL);
        rt += cmd_tsc() - t;
        if (r != BENCH_CALL) break;
        rcalls++;
        const uint64_t *w = (const uint64_t *)buf;
        for (uint32_t k = 0; k < BENCH_CALL / 8; k++) if (w[k] != bench_word((uint32_t)i, k)) { wrong++; break; }
    }
    sysdisk_stats(&a3);
    if (h >= 0) vfs_close(h);
    gone = vfs_unlink(BENCH_FILE) == 0;
    cmd_lock();
    cred_leave(old);

    // what it cost (a call's commands and their times, from ata.c's counters)
    uint64_t wus = smp_tsc_us(wt), rus = smp_tsc_us(rt);
    uint64_t nw = a1.cmds[ATA_ST_WRITE] - a0.cmds[ATA_ST_WRITE], nf = a1.cmds[ATA_ST_FLUSH] - a0.cmds[ATA_ST_FLUSH];
    uint64_t tw = a1.tsc[ATA_ST_WRITE] - a0.tsc[ATA_ST_WRITE], tf = a1.tsc[ATA_ST_FLUSH] - a0.tsc[ATA_ST_FLUSH];
    uint64_t tdisk = tw + tf + a1.tsc[ATA_ST_READ] - a0.tsc[ATA_ST_READ];
    if (wcalls) {
        unsigned long each = (unsigned long)(wus / (uint64_t)wcalls), r = hundredths((uint64_t)wcalls * BENCH_CALL, wus);
        ksnprintf(b, sizeof(b), "  write: %d calls, %lu.%lu ms each, %lu.%02lu MB/s; the disk %lu%% of the time, flushes %lu%%", wcalls,
                  each / 1000, each % 1000 / 100, r / 100, r % 100, (unsigned long)(wt ? tdisk * 100 / wt : 0),
                  (unsigned long)(wt ? tf * 100 / wt : 0));
        cmd_out(c, b);
        ksnprintf(b, sizeof(b), "    a call: %lu.%lu write commands (%lu us each), %lu.%lu flushes (%lu us each)",
                  (unsigned long)(nw * 10 / (uint64_t)wcalls / 10), (unsigned long)(nw * 10 / (uint64_t)wcalls % 10), us_each(tw, nw),
                  (unsigned long)(nf * 10 / (uint64_t)wcalls / 10), (unsigned long)(nf * 10 / (uint64_t)wcalls % 10), us_each(tf, nf));
        cmd_out(c, b);
    }
    if (wcalls < BENCH_CALLS) {
        ksnprintf(b, sizeof(b), "  the write FAILED after %d calls", wcalls);
        cmd_out(c, b);
    }
    if (rcalls) {
        uint64_t nr = a3.cmds[ATA_ST_READ] - a2.cmds[ATA_ST_READ], tr = a3.tsc[ATA_ST_READ] - a2.tsc[ATA_ST_READ];
        unsigned long each = (unsigned long)(rus / (uint64_t)rcalls), r = hundredths((uint64_t)rcalls * BENCH_CALL, rus);
        ksnprintf(b, sizeof(b), "  read: %d calls, %lu.%lu ms each, %lu.%02lu MB/s; the disk %lu%% of the time", rcalls,
                  each / 1000, each % 1000 / 100, r / 100, r % 100, (unsigned long)(rt ? tr * 100 / rt : 0));
        cmd_out(c, b);
        ksnprintf(b, sizeof(b), "    a call: %lu.%lu read commands (%lu us each); %s", (unsigned long)(nr * 10 / (uint64_t)rcalls / 10),
                  (unsigned long)(nr * 10 / (uint64_t)rcalls % 10), us_each(tr, nr),
                  wrong ? "WRONG data read back" : rcalls == BENCH_CALLS ? "every byte read back" : "the read FAILED");
        cmd_out(c, b);
    }
    cmd_out(c, gone ? "  C:\\system\\bench.tmp deleted" : "  could not delete C:\\system\\bench.tmp");
    kfree(buf);
    __atomic_store_n(&running, 0, __ATOMIC_RELEASE);
}
#endif

static void run_locked(cmd_ctx_t *c, char *line) {
    while (*line == ' ') line++;
    if (!*line) return;

    // v5.0: split on spaces; double quotes group words ("Long Folder Name").
#ifdef SERVER_BUILD
#define CMD_WORDS 32                    // v5.7: `write FILE TEXT` kept only 9 words of a longer text
#else
#define CMD_WORDS 11
#endif
    char *argv[CMD_WORDS + 1];
    int argc = 0;
    {
        char *p = line;
        while (*p && argc < CMD_WORDS) {
            while (*p == ' ' || *p == '\t') p++;
            if (!*p) break;
            if (*p == '"') {
                argv[argc++] = ++p;
                while (*p && *p != '"') p++;
            } else {
                argv[argc++] = p;
                while (*p && *p != ' ' && *p != '\t') p++;
            }
            if (*p) *p++ = 0;
        }
#ifdef SERVER_BUILD
        // (words past the last one it keeps were dropped without a word)
        while (*p == ' ' || *p == '\t') p++;
        if (*p) { cmd_out(c, "too many words: put a long text in quotes (\"...\")"); return; }
#endif
    }
    argv[argc] = 0;
    if (argc == 0) return;

    if (!strcmp(argv[0], "help")) {
        cmd_out(c,
                "commands: help clear ls dir cd pwd cat type cp copy mv ren\n"
                "          write touch rm del mkdir rmdir stat hexdump df\n"
                "          ps kill uptime ver echo free heap date whoami hostname\n"
                "          users netstat services ntp ntpserver web [restart]\n"
                "          net timezone log shutdown restart update disk"
#ifdef SERVER_BUILD
                " desktop cpu volume"
#endif
                );
        if (c->remote && SERVER_RUN_REMOTE) cmd_out(c, "          run <program> [arguments], run list, exit (ends this session)");
        else if (c->remote) cmd_out(c, "          exit (ends this session)");
        else cmd_out(c, "          open run [list]");
        cmd_out(c, "heap [classes|leaks|check]  kernel heap stats");
    } else if (!strcmp(argv[0], "clear") || !strcmp(argv[0], "cls")) {
        c->clear = 1;
    } else if (!strcmp(argv[0], "whoami")) {
        char n[USER_NAME_MAX + 8]; who_name(n, sizeof(n));
        user_info_t u;
        if (users_get(cred_current(), &u) == 0) {
            char b[80]; ksnprintf(b, sizeof(b), "%s (%s)", n, u.admin ? "Administrator" : "Standard user");
            cmd_out(c, b);
        } else cmd_out(c, n);
    } else if (!strcmp(argv[0], "users")) {
        // v5.4: the accounts (Control Panel > User Accounts changes them)
        user_info_t u;
        cmd_out(c, "  NAME                  TYPE            PASSWORD  SHARING  HOME");
        for (int i = 0; users_at(i, &u); i++) {
            char b[140];
            ksnprintf(b, sizeof(b), "  %-20s  %-14s  %-8s  %-7s  C:\\Users\\%s", u.name, u.admin ? "Administrator" : "Standard user",
                      u.has_password ? "yes" : "none", u.has_share_password ? "yes" : "no", u.name);
            cmd_out(c, b);
        }
        if (users_demo()) cmd_out(c, "  (no accounts made yet: this is the built-in one)");
    } else if (!strcmp(argv[0], "hostname")) {
        // v5.5: `hostname <name>` renames the computer (Administrators)
        if (argc >= 2) {
            int r = setup_set_computer_name(argv[1]);
            if (r == USERS_EDENIED) cmd_out(c, DENIED);
            else if (r == USERS_EINVAL) cmd_out(c, "use 1 to 15 letters, digits or '-' (not first or last)");
            else if (r < 0) cmd_out(c, "could not save C:\\system\\setup.cfg");
            else cmd_out(c, "saved: the new name is used from now on");
        } else cmd_out(c, setup_computer_name());
    } else if (!strcmp(argv[0], "net")) {
        netcfg_command(c, argc, argv);                    // v5.5 (netcfg.c)
    } else if (!strcmp(argv[0], "shutdown") || !strcmp(argv[0], "restart")) {
        // v5.5: stops the services and programs, then turns off / restarts
        int r = system_shutdown(argv[0][0] == 'r');
        cmd_out(c, r < 0 ? DENIED : argv[0][0] == 'r' ? "restarting..." : "shutting down...");
#ifdef SERVER_BUILD
    } else if (!strcmp(argv[0], "cpu")) {
        // v5.6: the cores (srv_smp.c)
        extern void smp_cmd(cmd_ctx_t *c, int argc, char **argv);
        smp_cmd(c, argc, argv);
    } else if (!strcmp(argv[0], "vm")) {
        // VM Station: virtual machines (srv_vm.c)
        extern void vm_cmd(cmd_ctx_t *c, int argc, char **argv);
        vm_cmd(c, argc, argv);
#endif
    } else if (!strcmp(argv[0], "desktop")) {
#ifdef SERVER_BUILD
        // v5.5: the desktop on this computer's own screen (off by default)
        if (argc >= 2) {
            int on = !strcmp(argv[1], "on") || !strcmp(argv[1], "1");
            int r = setup_set_desktop(on);
            if (r == USERS_EDENIED) { cmd_out(c, DENIED); return; }
            if (r < 0) { cmd_out(c, "could not save C:\\system\\setup.cfg"); return; }
            extern int srv_console_desktop_now(void);
            if (on && srv_console_desktop_now() == 0) cmd_out(c, "the desktop is starting on the computer's screen");
            else cmd_out(c, on ? "saved: the desktop is on" : "saved: the status page replaces the desktop after a restart");
        } else cmd_out(c, setup_desktop_on() ? "the desktop is on (desktop off: after a restart only the status page)" : "the desktop is off (desktop on)");
#else
        cmd_out(c, "the Desktop Edition always shows its desktop");
#endif
    } else if (!strcmp(argv[0], "timezone")) {
        // v5.5: minutes east of UTC; the clock keeps local time, NTP adds this
        if (argc >= 2) {
            const char *v = argv[1];
            int m = 0, neg = 0, ok = 1;
            if (!strcmp(v, "UTC") || !strcmp(v, "utc") || !strcmp(v, "0")) m = 0;
            else {
                if (*v == '+' || *v == '-') { neg = *v == '-'; v++; } else ok = 0;
                int h = 0, mm = 0, d = 0;
                while (*v >= '0' && *v <= '9' && d < 2) { h = h * 10 + (*v++ - '0'); d++; }
                if (!d) ok = 0;
                if (*v == ':') { v++; d = 0; while (*v >= '0' && *v <= '9' && d < 2) { mm = mm * 10 + (*v++ - '0'); d++; } if (d != 2 || mm > 59) ok = 0; }
                if (*v) ok = 0;
                m = h * 60 + mm;
                if (neg) m = -m;
            }
            int r = ok ? services_set_tz(m) : -1;
            if (r == SERVICES_EDENIED) cmd_out(c, DENIED);
            else if (r < 0) cmd_out(c, "usage: timezone UTC | timezone +HH:MM | timezone -HH:MM  (-12:00 to +14:00)");
            else cmd_out(c, "saved: the next time sync uses it");
        } else {
            int m = services_tz(); char b[48];
            ksnprintf(b, sizeof(b), "UTC%c%02d:%02d", m < 0 ? '-' : '+', (m < 0 ? -m : m) / 60, (m < 0 ? -m : m) % 60);
            cmd_out(c, b);
        }
    } else if (!strcmp(argv[0], "log")) {
        // v5.5: the end of the system log (Administrators)
        if (!users_caller_is_admin()) { cmd_out(c, DENIED); return; }
        int want = 20;
        if (argc >= 2) { want = 0; for (const char *q = argv[1]; *q >= '0' && *q <= '9' && want < 1000; q++) want = want * 10 + (*q - '0'); }
        if (want < 1) want = 1;
        if (want > 200) want = 200;
        static char lb[65 * 1024];                        // the whole ring (64 KiB)
        uint64_t pos = 0;
        int64_t n = klog_read(&pos, lb, sizeof(lb) - 1);
        if (n < 0) n = 0;
        lb[n] = 0;
        int64_t start = n;
        for (int lines = 0; start > 0; start--)
            if (lb[start - 1] == '\n' && start != n && ++lines >= want) break;
        char *p = lb + start;
        while (*p) {                                      // each line: ticks TAB text
            char *nl = strchr(p, '\n');
            if (nl) *nl = 0;
            char *tab = strchr(p, '\t');
            cmd_out(c, tab ? tab + 1 : p);
            if (!nl) break;
            p = nl + 1;
        }
    } else if (c->remote && !strcmp(argv[0], "run") && argc >= 2 && !wm_app_find(argv[1]) && SERVER_RUN_REMOTE) {
        // v5.6 (Server): a program from the app pack, run below. Without
        // the desktop it has no window: its output goes to the log.
        if (!users_caller_is_admin()) { cmd_out(c, DENIED); return; }
        run_program(c, argc, argv);
    } else if (c->remote && (!strcmp(argv[0], "open") || !strcmp(argv[0], "run"))) {
        cmd_out(c, "not available over the network: it starts a program on the desktop");
    } else if (!strcmp(argv[0], "ls") || !strcmp(argv[0], "dir")) {
        char canon[VFS_PATH_MAX];
        if (t_path(c, argc >= 2 ? argv[1] : ".", canon) < 0) { cmd_out(c, "bad path"); return; }
        vfs_dirent_t d; int n = 0; uint64_t total = 0;
        char disp[VFS_PATH_MAX + 4]; vfs_display(canon, disp, sizeof(disp));
        char hb[VFS_PATH_MAX + 20]; ksnprintf(hb, sizeof(hb), " Directory of %s", disp); cmd_out(c, hb);
        for (uint32_t i = 0; ; i++) {
            int r = vfs_readdir(canon, i, &d);
            if (r == 1) break;
            if (r == -VFS_EACCES) { cmd_out(c, "access is denied"); return; }
            if (r < 0) { cmd_out(c, i == 0 ? "not found" : "read error"); return; }
            char b[VFS_PATH_MAX + 40];
            if (d.is_dir) ksnprintf(b, sizeof(b), "  <DIR>          %s", d.name);
            else { ksnprintf(b, sizeof(b), "  %12lu   %s", (unsigned long)d.size, d.name); total += d.size; }
            cmd_out(c, b); n++;
        }
        char fb[96];
        ksnprintf(fb, sizeof(fb), "  %d item(s), %lu bytes, %lu MiB free", n, (unsigned long)total,
                  (unsigned long)(vfs_free_bytes() >> 20));
        cmd_out(c, fb);
    } else if (!strcmp(argv[0], "cd") && argc >= 2) {
        char canon[VFS_PATH_MAX]; vfs_stat_t st;
        int r = t_path(c, argv[1], canon) < 0 ? -VFS_ENOENT : vfs_stat(canon, &st);
        if (r == -VFS_EACCES) { cmd_out(c, "access is denied"); return; }
        if (r < 0) { cmd_out(c, "no such directory"); return; }
        if (!st.is_dir) { cmd_out(c, "not a directory"); return; }
        strncpy(c->cwd, canon, sizeof(c->cwd) - 1);
    } else if (!strcmp(argv[0], "pwd")) {
        char disp[VFS_PATH_MAX + 4]; vfs_display(c->cwd, disp, sizeof(disp)); cmd_out(c, disp);
    } else if ((!strcmp(argv[0], "cat") || !strcmp(argv[0], "type")) && argc >= 2) {
        static char buf[FS_MAX_SIZE + 1];      // off the WM task stack
        char canon[VFS_PATH_MAX];
        if (t_path(c, argv[1], canon) < 0) { cmd_out(c, "bad path"); return; }
        int64_t n = vfs_read_file(canon, buf, FS_MAX_SIZE);
        if (n < 0) { cmd_out(c, vfs_strerror((int)n)); return; }
        buf[n] = 0; cmd_out(c, buf);
        if (n == FS_MAX_SIZE) cmd_out(c, "[... first 4 KiB shown; open it in Notepad for the rest]");
    } else if ((!strcmp(argv[0], "cp") || !strcmp(argv[0], "copy")) && argc >= 3) {
        char a[VFS_PATH_MAX], b[VFS_PATH_MAX];
        if (t_path(c, argv[1], a) < 0 || t_path(c, argv[2], b) < 0) { cmd_out(c, "bad path"); return; }
        int64_t r = t_copy(a, b);
        if (r < 0) cmd_out(c, vfs_strerror((int)r));
        else { char m[64]; ksnprintf(m, sizeof(m), "copied %lu bytes", (unsigned long)r); cmd_out(c, m); }
    } else if ((!strcmp(argv[0], "mv") || !strcmp(argv[0], "ren") || !strcmp(argv[0], "move")) && argc >= 3) {
        char a[VFS_PATH_MAX], b[VFS_PATH_MAX];
        if (t_path(c, argv[1], a) < 0 || t_path(c, argv[2], b) < 0) { cmd_out(c, "bad path"); return; }
        int r = vfs_rename(a, b);
#ifdef SERVER_BUILD
        // v5.7: between two volumes a move is a copy, then the old file goes
        if (r == -VFS_EXDEV) {
            vfs_stat_t st;
            if (vfs_stat(a, &st) == 0 && st.is_dir) { cmd_out(c, "a folder cannot be moved to another volume: copy what is in it"); return; }
            int64_t n = t_copy(a, b);
            r = n < 0 ? (int)n : vfs_unlink(a);
            if (r == 0) { char m[64]; ksnprintf(m, sizeof(m), "moved %lu bytes to the other volume", (unsigned long)n); cmd_out(c, m); return; }
        }
#endif
        if (r < 0) cmd_out(c, vfs_strerror(r));
    } else if (!strcmp(argv[0], "stat") && argc >= 2) {
        char canon[VFS_PATH_MAX]; vfs_stat_t st;
        if (t_path(c, argv[1], canon) < 0 || vfs_stat(canon, &st) < 0) { cmd_out(c, "stat: not found"); return; }
        char b[VFS_PATH_MAX + 40], disp[VFS_PATH_MAX + 4]; vfs_display(canon, disp, sizeof(disp));
        ksnprintf(b, sizeof(b), "  path : %s", disp); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "  type : %s", st.is_dir ? "folder" : "file"); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "  size : %lu B", (unsigned long)st.size); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "  mtime: %lu (unix)", (unsigned long)st.mtime); cmd_out(c, b);
        ksnprintf(b, sizeof(b), "  store: %s", vfs_volume_name()); cmd_out(c, b);
    } else if (!strcmp(argv[0], "hexdump") && argc >= 2) {
        char canon[VFS_PATH_MAX];
        if (t_path(c, argv[1], canon) < 0) { cmd_out(c, "bad path"); return; }
        fs_file_t *f = fs_find(canon);
        if (!f || f->is_dir) { cmd_out(c, "hexdump: not found"); return; }
        uint32_t lim = f->size < FS_MAX_SIZE ? f->size : FS_MAX_SIZE;
        char row[80];
        for (uint32_t off = 0; off < lim; off += 16) {
            int p = ksnprintf(row, sizeof(row), "%08x  ", off);
            for (uint32_t i = 0; i < 16; i++) {
                if (off + i < lim)
                    p += ksnprintf(row + p, sizeof(row) - p, "%02x ", f->data[off + i]);
                else
                    p += ksnprintf(row + p, sizeof(row) - p, "   ");
                if (i == 7) p += ksnprintf(row + p, sizeof(row) - p, " ");
            }
            p += ksnprintf(row + p, sizeof(row) - p, " |");
            for (uint32_t i = 0; i < 16 && off + i < lim; i++) {
                uint8_t ch = f->data[off + i];
                row[p++] = (ch >= 0x20 && ch <= 0x7E) ? (char)ch : '.';
                if ((size_t)p >= sizeof(row) - 2) break;
            }
            if ((size_t)p < sizeof(row) - 1) row[p++] = '|';
            row[p] = 0;
            cmd_out(c, row);
            if (off >= 512) { cmd_out(c, "[... first 528 bytes shown]"); break; }
        }
    } else if ((!strcmp(argv[0], "rm") || !strcmp(argv[0], "del")) && argc >= 2) {
        char canon[VFS_PATH_MAX];
        if (t_path(c, argv[1], canon) < 0) { cmd_out(c, "bad path"); return; }
        int r = vfs_unlink(canon);
        if (r < 0) cmd_out(c, vfs_strerror(r));
    } else if (!strcmp(argv[0], "rmdir") && argc >= 2) {
        char canon[VFS_PATH_MAX];
        if (t_path(c, argv[1], canon) < 0) { cmd_out(c, "bad path"); return; }
        int r = vfs_rmdir(canon);
        if (r < 0) cmd_out(c, vfs_strerror(r));
    } else if (!strcmp(argv[0], "mkdir") && argc >= 2) {
        char canon[VFS_PATH_MAX];
        if (t_path(c, argv[1], canon) < 0) { cmd_out(c, "bad path"); return; }
        int r = vfs_mkdir(canon);
        if (r < 0) cmd_out(c, vfs_strerror(r));
    } else if (!strcmp(argv[0], "netstat")) {
        char b[110]; int n = 0;
        cmd_out(c, "  Proto  Local  Remote  State  queues");
        for (int i = 0; i < TCP_MAX_LISTEN; i++) {
            uint16_t port; int q;
            if (tcp_listen_info(i, &port, &q) == 0) { ksnprintf(b, sizeof(b), "  tcp    *:%u  *  LISTEN  (%d queued)", port, q); cmd_out(c, b); n++; }
        }
        for (int i = 0; i < TCP_MAX_CONNS; i++) {
            int cid, st; uint32_t rip, rxq, txq; uint16_t rport, lport;
            if (tcp_info(i, &cid, &st, &rip, &rport, &lport, &rxq, &txq) == 0) {
                char ip[20]; net_ip_str(rip, ip, sizeof(ip));
                ksnprintf(b, sizeof(b), "  tcp    *:%u  %s:%u  %s  rx %u  tx %u", lport, ip, rport, tcp_state_name(st), rxq, txq);
                cmd_out(c, b); n++;
            }
        }
        if (!n) cmd_out(c, "  (no listeners or connections)");
    } else if (!strcmp(argv[0], "services")) {
#ifdef SERVER_BUILD
        static const char *names[] = { "icmp", "http", "https", "ntp", "smb", "ssh", "webadmin", "serial", "qga" };
        const int nnames = 9;
#else
        static const char *names[] = { "icmp", "http", "https", "ntp", "smb", "ssh", "qga" };
        const int nnames = 7;
#endif
        if (argc == 2 && !strcmp(argv[1], "config")) {
            // v5.5: key=value lines for the web admin
            for (int i = 0; i < nnames; i++) {
                char b[200];
                ksnprintf(b, sizeof(b), "%s=%d", names[i], services_get(names[i]) == 1); cmd_out(c, b);
                ksnprintf(b, sizeof(b), "%s_status=%s", names[i], services_status(names[i])); cmd_out(c, b);
                ksnprintf(b, sizeof(b), "%s_available=%d", names[i], services_available(names[i]) ? 1 : 0); cmd_out(c, b);
            }
            char b[120];
            ksnprintf(b, sizeof(b), "ntp_server=%s", services_ntp_server()); cmd_out(c, b);
            ksnprintf(b, sizeof(b), "tz=%d", services_tz()); cmd_out(c, b);
            ksnprintf(b, sizeof(b), "www_editors=%d", users_www_editors()); cmd_out(c, b);
            ksnprintf(b, sizeof(b), "desktop=%d", setup_desktop_on()); cmd_out(c, b);
            return;
        }
        if (argc >= 3 && !strcmp(argv[1], "restart")) {
            // v5.5: read a program's settings again (sshd, smbd, httpsd, webadmind)
            if (!users_caller_is_admin()) { cmd_out(c, DENIED); return; }
            if (services_get(argv[2]) != 1) { cmd_out(c, "that service is off (or unknown)"); return; }
            services_restart(argv[2]);
            cmd_out(c, "restarted");
            return;
        }
        if (argc >= 3 && !strcmp(argv[1], "ntpserver")) {
            int r = services_set_ntp_server(argv[2]);
            cmd_out(c, r == SERVICES_EDENIED ? DENIED : r < 0 ? "bad server name" : "saved");
        } else if (argc >= 3) {
            int on = !strcmp(argv[2], "on") || !strcmp(argv[2], "1");
            int r = services_set(argv[1], on);
            if (r == SERVICES_EDENIED) cmd_out(c, DENIED);
            else if (r == -2) cmd_out(c, "that service is not included in this version");
            else if (r < 0) cmd_out(c, "unknown service (icmp, http, https, ntp, smb, ssh, qga"
#ifdef SERVER_BUILD
                                       ", webadmin, serial"
#endif
                                       ")");
            else cmd_out(c, "saved to C:\\system\\services.cfg");
        } else if (argc == 2 && !strcmp(argv[1], "ntpserver")) {
            cmd_out(c, "usage: services ntpserver <host[:port]>");
        } else {
            for (int i = 0; i < nnames; i++) {
                char b[180];
                int v = services_get(names[i]);
                ksnprintf(b, sizeof(b), "  %s%s %s  %s", names[i], strlen(names[i]) < 4 ? " " : "", v ? "on " : "off", services_status(names[i]));
                cmd_out(c, b);
            }
            cmd_out(c, "  usage: services <name> on|off | restart <name>  |  ntp sync  |  ntpserver <host>");
        }
    } else if (!strcmp(argv[0], "web")) {
        // v5.1: web hosting status / reload of C:\www\site.cfg
        if (argc >= 2 && !strcmp(argv[1], "restart")) {
            if (!users_caller_is_admin()) { cmd_out(c, DENIED); return; }
            httpd_restart();
            cmd_out(c, httpd_enabled() ? "site.cfg read again; web server restarted" : "site.cfg read (the web server is off: services http on)");
        } else {
            site_cfg_t sc; web_load_config(&sc);
            char b[160];
            ksnprintf(b, sizeof(b), "  %s", httpd_status()); cmd_out(c, b);
            ksnprintf(b, sizeof(b), "  site '%s', port %u, home %s, 404 %s, listing %d, log %d",
                      sc.name, (unsigned)sc.port, sc.home, sc.not_found[0] ? sc.not_found : "(built-in)", sc.listing, sc.log);
            cmd_out(c, b);
            cmd_out(c, "  files: C:\\www   settings: C:\\www\\site.cfg   usage: web restart");
        }
    } else if (!strcmp(argv[0], "ntpserver") && argc >= 2) {
        int r = services_set_ntp_server(argv[1]);
        cmd_out(c, r == SERVICES_EDENIED ? DENIED : r < 0 ? "bad server name" : "saved");
    } else if (!strcmp(argv[0], "ntp")) {
        extern void ntp_sync_now(void);
        if (argc >= 2 && !strcmp(argv[1], "sync")) {
            if (!users_caller_is_admin()) { cmd_out(c, DENIED); return; }     // it sets the clock
            ntp_sync_now(); cmd_out(c, "sync requested (see 'services')");
        }
        else cmd_out(c, services_status("ntp"));
    } else if (!strcmp(argv[0], "df")) {
        char b[96];
        ksnprintf(b, sizeof(b), "C:  %s  %lu MiB free of %lu MiB", vfs_volume_name(),
                  (unsigned long)(vfs_free_bytes() >> 20), (unsigned long)(vfs_total_bytes() >> 20));
        cmd_out(c, b);
#ifdef SERVER_BUILD
        extern void vol_df(cmd_ctx_t *c);
        vol_df(c);                                      // v5.7: the volumes under C:\Volumes
#endif
    } else if (!strcmp(argv[0], "write") && argc >= 3) {
        static char buf[FS_MAX_SIZE]; int n = 0;   // off the WM task stack
        for (int i = 2; i < argc; i++) {
            const char *p = argv[i];
            while (*p && n < FS_MAX_SIZE - 1) buf[n++] = *p++;
            if (i + 1 < argc && n < FS_MAX_SIZE - 1) buf[n++] = ' ';
        }
        char canon[VFS_PATH_MAX];
        if (t_path(c, argv[1], canon) < 0) { cmd_out(c, "bad path"); return; }
        int wr = vfs_write_file(canon, buf, (uint64_t)n);
        if (wr < 0) { cmd_out(c, vfs_strerror(wr)); return; }          // v5.4: say why ("access is denied")
        char b[64];
        ksnprintf(b, sizeof(b), "wrote %d bytes to %s", n, argv[1]);
        cmd_out(c, b);
    } else if (!strcmp(argv[0], "touch") && argc >= 2) {
        char canon[VFS_PATH_MAX];
        if (t_path(c, argv[1], canon) < 0 || !fs_create(canon)) cmd_out(c, "touch failed");
    } else if (!strcmp(argv[0], "ps")) {
        // v5.1: programs (processes, with the pid 'kill' takes), then kernel tasks
        proc_info_t pi;
        cmd_out(c, " PID  PROGRAM            USER          MEMORY   UPTIME  STATUS");
        for (int j = 0; proc_info_at(j, &pi); j++) {
            char b[120], owner[USER_NAME_MAX];
            user_info_t u;
            if (pi.uid == ACC_UID_SYSTEM) strcpy(owner, "SYSTEM");
            else if (users_get(pi.uid, &u) == 0) strcpy(owner, u.name);
            else strcpy(owner, "?");
            ksnprintf(b, sizeof(b), " %3d  %-17s  %-12s %5u KiB %6lus  %s", pi.pid, pi.name, owner, (unsigned)pi.mem_kib,
                      (unsigned long)(pi.uptime_ticks / 100), pi.zombie ? "ending" : "running");
            cmd_out(c, b);
        }
        int ids[16]; const char *names[16];
        task_list_snapshot(ids, names, 16);
        char row[CMD_COLS + 1]; row[0] = 0;
        t_cat(row, sizeof(row), " kernel tasks:");
        for (int j = 0; j < 16 && ids[j]; j++) {
            if (names[j][0] == 'p' && names[j][1] == ':') continue;          // the programs above
            if (strlen(row) + strlen(names[j]) + 2 > 76) { cmd_out(c, row); row[0] = 0; t_cat(row, sizeof(row), "              "); }
            t_cat(row, sizeof(row), " ");
            t_cat(row, sizeof(row), names[j]);
        }
        cmd_out(c, row);
    } else if (!strcmp(argv[0], "kill") && argc >= 2) {
        // v5.1: end a program by pid (see 'ps'); the network servers are
        // better stopped with 'services <name> off' (they would not restart)
        int pid = 0;
        for (const char *q = argv[1]; *q >= '0' && *q <= '9'; q++) pid = pid * 10 + (*q - '0');
        int r = pid > 0 ? proc_kill_by(cred_current(), pid) : -1;     // v5.4: your own, or any as an Administrator
        if (r == -2) cmd_out(c, "access is denied: that program belongs to another user");
        else if (r < 0) cmd_out(c, "no such program (see 'ps')");
        else cmd_out(c, "ending it");
    } else if (!strcmp(argv[0], "uptime")) {
        char b[64];
        ksnprintf(b, sizeof(b), "up %lu seconds", (unsigned long)(pit_ticks() / 100));
        cmd_out(c, b);
    } else if (!strcmp(argv[0], "ver")) {
        char vb[96];
        ksnprintf(vb, sizeof(vb),
                  "%s %s %s (build %s)",
                  SMOLOS_NAME, EDITION_NAME, SMOLOS_VERSION_TAG,
                  SMOLOS_BUILD_DATE);
        cmd_out(c, vb);
    } else if (!strcmp(argv[0], "echo")) {
        char buf[CMD_COLS + 1]; int n = 0;
        for (int i = 1; i < argc; i++) {
            const char *p = argv[i];
            while (*p && n < CMD_COLS - 1) buf[n++] = *p++;
            if (i + 1 < argc && n < CMD_COLS - 1) buf[n++] = ' ';
        }
        buf[n] = 0; cmd_out(c, buf);
    } else if (!strcmp(argv[0], "free")) {
        char b[80];
        // v5.6 Phase 6: free counts what the disk cache holds too (it gives
        // that back when memory is short)
        ksnprintf(b, sizeof(b), "free=%lu  total=%lu",
                  (unsigned long)mem_available_frames(),
                  (unsigned long)pmm_total_frames());
        cmd_out(c, b);
#ifdef SERVER_BUILD
    } else if (!strcmp(argv[0], "cache")) {
        extern void mem_cache_cmd(cmd_ctx_t *c, int argc, char **argv);   // v5.6 Phase 6: srv_mem.c
        mem_cache_cmd(c, argc, argv);
    } else if (!strcmp(argv[0], "swap")) {
        extern void mem_swap_cmd(cmd_ctx_t *c, int argc, char **argv);
        mem_swap_cmd(c, argc, argv);
    } else if (!strcmp(argv[0], "mem")) {
        extern void mem_cmd(cmd_ctx_t *c, int argc, char **argv);
        mem_cmd(c, argc, argv);
#endif
    } else if (!strcmp(argv[0], "heap")) {
        const char *sub = argc > 1 ? argv[1] : "";
        g_heap_sink = c;
        if (!strcmp(sub, "check")) {
            char b[80];
            ksnprintf(b, sizeof(b), "heap check: %d fault(s) found (details on serial)",
                      kheap_check(1));
            cmd_out(c, b);
        } else if (!strcmp(sub, "leaks"))   kheap_dump(t_heap_line, KHEAP_DUMP_SITES);
        else if (!strcmp(sub, "classes"))   kheap_dump(t_heap_line, KHEAP_DUMP_CLASSES);
        else                                kheap_dump(t_heap_line, KHEAP_DUMP_SUMMARY);
        g_heap_sink = 0;
    } else if (!strcmp(argv[0], "disk")) {
        // v5.5: the disk and C: (Storage Manager); "disk grow" (vfs_grow.c)
#ifdef SERVER_BUILD
        // v5.6 Phase 6: measuring (above)
        if (argc >= 2 && !strcmp(argv[1], "stats")) { disk_stats(c); return; }
        if (argc >= 2 && !strcmp(argv[1], "bench")) { disk_bench(c); return; }
#endif
        extern void disk_cmd(cmd_ctx_t *c, int argc, char **argv);
        disk_cmd(c, argc, argv);
#ifdef SERVER_BUILD
    } else if (!strcmp(argv[0], "volume")) {
        // v5.7: the volumes (Storage Manager): list, create, eject, mount, rename, check, erase
        extern void vol_cmd(struct cmd_ctx *c, int argc, char **argv);
        vol_cmd(c, argc, argv);
#endif
    } else if (!strcmp(argv[0], "update")) {
        // v5.5: check or install an update file (update.c)
        extern void update_cmd(cmd_ctx_t *c, int argc, char **argv);
        update_cmd(c, argc, argv);
    } else if (!strcmp(argv[0], "date")) {
        // v5.5: the clock (local time); `date set YYYY-MM-DD HH:MM[:SS]` sets it
        if (argc >= 4 && !strcmp(argv[1], "set")) {
            if (!users_caller_is_admin()) { cmd_out(c, DENIED); return; }
            int v[6] = { 0, 0, 0, 0, 0, 0 };
            int ok = t_nums(argv[2], '-', v, 3) == 3 && t_nums(argv[3], ':', v + 3, 3) >= 2;
            if (!ok || v[0] < 2000 || v[0] > 2099 || v[1] < 1 || v[1] > 12 || v[2] < 1 || v[2] > 31 || v[3] > 23 || v[4] > 59 || v[5] > 59) {
                cmd_out(c, "usage: date set YYYY-MM-DD HH:MM[:SS]"); return;
            }
            rtc_time_t t = { 0 };
            t.year = v[0]; t.month = v[1]; t.day = v[2]; t.hour = v[3]; t.minute = v[4]; t.second = v[5];
            rtc_set_unix(rtc_unix(&t));
            kprintf("[time] clock set by hand to %04d-%02d-%02d %02d:%02d:%02d\n", v[0], v[1], v[2], v[3], v[4], v[5]);
            cmd_out(c, "clock set");
            return;
        }
        rtc_time_t t; rtc_read(&t);
        int m = services_tz();
        char b[64];
        ksnprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d:%02d  (UTC%c%02d:%02d)", t.year, t.month, t.day, t.hour, t.minute, t.second,
                  m < 0 ? '-' : '+', (m < 0 ? -m : m) / 60, (m < 0 ? -m : m) % 60);
        cmd_out(c, b);
    } else if (!strcmp(argv[0], "open") && argc >= 2) {
        extern void notepad_open_file(const char *);
        extern void browser_open_file(const char *);
        // v5.2: addresses, web pages and pictures open in the Web Browser
        const char *a = argv[1], *dot = 0;
        for (const char *q = a; *q; q++) if (*q == '.') dot = q;
        int web = !strncmp(a, "http://", 7) || !strncmp(a, "https://", 8);
        static const char *const ext[] = { ".html", ".htm", ".png", ".jpg", ".jpeg", ".gif", ".bmp", 0 };
        for (int i = 0; !web && dot && ext[i]; i++) {
            const char *x = dot, *y = ext[i];
            while (*x && *y && (*x | 32) == *y) { x++; y++; }
            web = !*x && !*y;
        }
        // v5.4: programs start in the user's Documents: give them the
        // full path of a file named relative to the Terminal's folder
        char canon[VFS_PATH_MAX], disp[VFS_PATH_MAX + 4];
        int url = !strncmp(a, "http://", 7) || !strncmp(a, "https://", 8);
        if (!url && t_path(c, a, canon) == 0) { vfs_display(canon, disp, sizeof(disp)); a = disp; }
        if (web) browser_open_file(a);
        else notepad_open_file(a);
    } else if (!strcmp(argv[0], "run") && argc >= 2) {
        const wm_app_t *app = wm_app_find(argv[1]);
        if (app && wm_app_launch(app) == 0) { cmd_out(c, "started"); return; }
        run_program(c, argc, argv);
    } else {
        char b[80];
        ksnprintf(b, sizeof(b), "unknown command: %s (try 'help')", argv[0]);
        cmd_out(c, b);
    }
}


void cmd_run(cmd_ctx_t *c, char *line) {
    cmd_lock();
    if (!c->cwd[0]) strcpy(c->cwd, "/");
    run_locked(c, line);
    cmd_unlock();
}
