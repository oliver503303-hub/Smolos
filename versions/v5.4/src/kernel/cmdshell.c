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
#include "smolos/version.h"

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
// Streaming copy through the VFS (any size). Returns bytes or -errno.
static int t_copy(const char *from, const char *to) {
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
    int in = vfs_open(from, VFS_O_RDONLY);
    if (in < 0) return in;
    int out = vfs_open(dst, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC);
    if (out < 0) { vfs_close(in); return out; }
    static uint8_t buf[8192]; int total = 0, rc = 0;
    for (;;) {
        int64_t n = vfs_read(in, buf, sizeof(buf));
        if (n < 0) { rc = (int)n; break; }
        if (n == 0) break;
        int64_t w = vfs_write(out, buf, (uint64_t)n);
        if (w != n) { rc = w < 0 ? (int)w : -VFS_ENOSPC; break; }
        total += (int)n;
    }
    vfs_close(in); vfs_close(out);
    return rc < 0 ? rc : total;
}

// kheap_dump() wants a context-free line sink. Commands run one at a
// time under the shell lock, so a file static is safe.
static cmd_ctx_t *g_heap_sink;
static void t_heap_line(const char *line) { if (g_heap_sink) cmd_out(g_heap_sink, line); }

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

static void run_locked(cmd_ctx_t *c, char *line) {
    while (*line == ' ') line++;
    if (!*line) return;

    // v5.0: split on spaces; double quotes group words ("Long Folder Name").
    char *argv[12];
    int argc = 0;
    {
        char *p = line;
        while (*p && argc < 11) {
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
    }
    argv[argc] = 0;
    if (argc == 0) return;

    if (!strcmp(argv[0], "help")) {
        cmd_out(c,
                "commands: help clear ls dir cd pwd cat type cp copy mv ren\n"
                "          write touch rm del mkdir rmdir stat hexdump df\n"
                "          ps kill uptime ver echo free heap date whoami hostname\n"
                "          users netstat services ntp ntpserver web [restart]");
        if (c->remote) cmd_out(c, "          exit (ends this session)");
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
        cmd_out(c, setup_computer_name());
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
        int r = t_copy(a, b);
        if (r < 0) cmd_out(c, vfs_strerror(r));
        else { char m[64]; ksnprintf(m, sizeof(m), "copied %d bytes", r); cmd_out(c, m); }
    } else if ((!strcmp(argv[0], "mv") || !strcmp(argv[0], "ren") || !strcmp(argv[0], "move")) && argc >= 3) {
        char a[VFS_PATH_MAX], b[VFS_PATH_MAX];
        if (t_path(c, argv[1], a) < 0 || t_path(c, argv[2], b) < 0) { cmd_out(c, "bad path"); return; }
        int r = vfs_rename(a, b);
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
        static const char *names[] = { "icmp", "http", "https", "ntp", "smb", "ssh" };
        if (argc >= 3 && !strcmp(argv[1], "ntpserver")) {
            int r = services_set_ntp_server(argv[2]);
            cmd_out(c, r == SERVICES_EDENIED ? DENIED : r < 0 ? "bad server name" : "saved");
        } else if (argc >= 3) {
            int on = !strcmp(argv[2], "on") || !strcmp(argv[2], "1");
            int r = services_set(argv[1], on);
            if (r == SERVICES_EDENIED) cmd_out(c, DENIED);
            else if (r == -2) cmd_out(c, "that service is not included in this version");
            else if (r < 0) cmd_out(c, "unknown service (icmp, http, https, ntp, smb, ssh)");
            else cmd_out(c, "saved to C:\\system\\services.cfg");
        } else if (argc == 2 && !strcmp(argv[1], "ntpserver")) {
            cmd_out(c, "usage: services ntpserver <host[:port]>");
        } else {
            for (int i = 0; i < 6; i++) {
                char b[160];
                int v = services_get(names[i]);
                ksnprintf(b, sizeof(b), "  %s%s %s  %s", names[i], strlen(names[i]) < 4 ? " " : "", v ? "on " : "off", services_status(names[i]));
                cmd_out(c, b);
            }
            cmd_out(c, "  usage: services <name> on|off   |   ntp sync   |   ntpserver <host>");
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
                  SMOLOS_NAME, SMOLOS_EDITION_DESKTOP, SMOLOS_VERSION_TAG,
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
        ksnprintf(b, sizeof(b), "free=%lu  total=%lu",
                  (unsigned long)pmm_free_count_frames(),
                  (unsigned long)pmm_total_frames());
        cmd_out(c, b);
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
    } else if (!strcmp(argv[0], "date")) {
        uint64_t sec = pit_ticks() / 100;
        char b[64];
        ksnprintf(b, sizeof(b), "%02u:%02u:%02u",
                  (uint32_t)((sec / 3600) % 24),
                  (uint32_t)((sec / 60) % 60),
                  (uint32_t)(sec % 60));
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
        // Not a registered app: any program in the app pack (the C
        // programs from user/progs) runs as a process with the rest of
        // the line as its arguments.
        const uint8_t *pd; uint32_t psz;
        if (pak_find(argv[1], &pd, &psz) == 0) {
            char args[160]; args[0] = 0;
            for (int i = 2; i < argc; i++) {
                if (i > 2) t_cat(args, sizeof(args), " ");
                t_cat(args, sizeof(args), argv[i]);
            }
            int pid = proc_spawn_as(argv[1], args, 0, cred_current(), c->cwd);   // v5.4: as you, in this folder
            char b[80];
            if (pid > 0) ksnprintf(b, sizeof(b), "started %s (pid %d)", argv[1], pid);
            else ksnprintf(b, sizeof(b), "could not start %s", argv[1]);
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
    } else {
        char b[80];
        ksnprintf(b, sizeof(b), "unknown command: %s (try 'help')", argv[0]);
        cmd_out(c, b);
    }
}


static volatile int g_cmd_locked;

void cmd_run(cmd_ctx_t *c, char *line) {
    for (;;) {
        uint64_t fl = irq_save_cli();
        if (!g_cmd_locked) { g_cmd_locked = 1; irq_restore(fl); break; }
        irq_restore(fl);
        sched_yield();
    }
    if (!c->cwd[0]) strcpy(c->cwd, "/");
    run_locked(c, line);
    g_cmd_locked = 0;
}
