// SmolOS — Terminal app: window-hosted version of the original shell.

#include "kernel.h"
#include "vfs.h"
#include "tcp.h"
#include "net.h"
#include "services.h"
#include "wm.h"
#include "smolos/version.h"

#define LINE_H   12
#define MAX_COLS 96
#define MAX_LINES 22
#define PROMPT_PFX "smolos$ "

typedef struct {
    char    con[MAX_LINES][MAX_COLS + 1];
    int     top;
    int     used;
    char    line[MAX_COLS + 1];
    int     n;
    char    cwd[VFS_PATH_MAX];   // v5.0 working directory (canonical)
} term_state_t;

static void t_push(term_state_t *s, const char *line) {
    int idx;
    if (s->used < MAX_LINES) {
        idx = (s->top + s->used) % MAX_LINES;
        s->used++;
    } else {
        idx = s->top;
        s->top = (s->top + 1) % MAX_LINES;
    }
    int n = 0;
    while (line[n] && n < MAX_COLS) { s->con[idx][n] = line[n]; n++; }
    s->con[idx][n] = 0;
}

static void t_print(term_state_t *s, const char *txt) {
    char buf[MAX_COLS + 1];
    int n = 0;
    while (*txt) {
        if (*txt == '\n' || n == MAX_COLS) {
            buf[n] = 0; t_push(s, buf); n = 0;
            if (*txt == '\n') { txt++; continue; }
        }
        buf[n++] = *txt++;
    }
    if (n) { buf[n] = 0; t_push(s, buf); }
}

// v5.0: paths typed in the Terminal are relative to its working directory.
static int t_path(term_state_t *s, const char *arg, char *canon) {
    return vfs_normalize(s->cwd[0] ? s->cwd : "/", arg, canon, VFS_PATH_MAX);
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

// kheap_dump() wants a context-free line sink; the Terminal runs on the
// WM task only, so a file static pointing at the current window is safe.
static term_state_t *g_heap_sink;
static void t_heap_line(const char *line) { if (g_heap_sink) t_print(g_heap_sink, line); }

// bounded strcat (the kernel has no strncat)
static void t_cat(char *dst, size_t cap, const char *src) {
    size_t l = strlen(dst);
    while (*src && l + 1 < cap) dst[l++] = *src++;
    dst[l] = 0;
}

static void t_run(term_state_t *s, char *line) {
    while (*line == ' ') line++;
    if (!*line) return;

    char echo[MAX_COLS + 16];
    ksnprintf(echo, sizeof(echo), "%s%s", PROMPT_PFX, line);
    t_push(s, echo);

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
        t_print(s,
                "commands: help clear ls dir cd pwd cat type cp copy mv ren\n"
                "          write touch rm del mkdir rmdir stat hexdump df\n"
                "          ps uptime ver echo free heap date open run [list]\n"
                "          netstat services ntp ntpserver\n"
                "heap [classes|leaks|check]  kernel heap stats\n");
    } else if (!strcmp(argv[0], "clear")) {
        s->top = s->used = 0;
    } else if (!strcmp(argv[0], "ls") || !strcmp(argv[0], "dir")) {
        char canon[VFS_PATH_MAX];
        if (t_path(s, argc >= 2 ? argv[1] : ".", canon) < 0) { t_print(s, "bad path"); return; }
        vfs_dirent_t d; int n = 0; uint64_t total = 0;
        char disp[VFS_PATH_MAX + 4]; vfs_display(canon, disp, sizeof(disp));
        char hb[VFS_PATH_MAX + 20]; ksnprintf(hb, sizeof(hb), " Directory of %s", disp); t_push(s, hb);
        for (uint32_t i = 0; ; i++) {
            int r = vfs_readdir(canon, i, &d);
            if (r == 1) break;
            if (r < 0) { t_print(s, i == 0 ? "not found" : "read error"); return; }
            char b[VFS_PATH_MAX + 40];
            if (d.is_dir) ksnprintf(b, sizeof(b), "  <DIR>          %s", d.name);
            else { ksnprintf(b, sizeof(b), "  %12lu   %s", (unsigned long)d.size, d.name); total += d.size; }
            t_push(s, b); n++;
        }
        char fb[96];
        ksnprintf(fb, sizeof(fb), "  %d item(s), %lu bytes, %lu MiB free", n, (unsigned long)total,
                  (unsigned long)(vfs_free_bytes() >> 20));
        t_push(s, fb);
    } else if (!strcmp(argv[0], "cd") && argc >= 2) {
        char canon[VFS_PATH_MAX]; vfs_stat_t st;
        if (t_path(s, argv[1], canon) < 0 || vfs_stat(canon, &st) < 0) { t_print(s, "no such directory"); return; }
        if (!st.is_dir) { t_print(s, "not a directory"); return; }
        strncpy(s->cwd, canon, sizeof(s->cwd) - 1);
    } else if (!strcmp(argv[0], "pwd")) {
        char disp[VFS_PATH_MAX + 4]; vfs_display(s->cwd, disp, sizeof(disp)); t_print(s, disp);
    } else if ((!strcmp(argv[0], "cat") || !strcmp(argv[0], "type")) && argc >= 2) {
        static char buf[FS_MAX_SIZE + 1];      // off the WM task stack
        char canon[VFS_PATH_MAX];
        if (t_path(s, argv[1], canon) < 0) { t_print(s, "bad path"); return; }
        int64_t n = vfs_read_file(canon, buf, FS_MAX_SIZE);
        if (n < 0) { t_print(s, vfs_strerror((int)n)); return; }
        buf[n] = 0; t_print(s, buf);
        if (n == FS_MAX_SIZE) t_print(s, "[... first 4 KiB shown; open it in Notepad for the rest]");
    } else if ((!strcmp(argv[0], "cp") || !strcmp(argv[0], "copy")) && argc >= 3) {
        char a[VFS_PATH_MAX], b[VFS_PATH_MAX];
        if (t_path(s, argv[1], a) < 0 || t_path(s, argv[2], b) < 0) { t_print(s, "bad path"); return; }
        int r = t_copy(a, b);
        if (r < 0) t_print(s, vfs_strerror(r));
        else { char m[64]; ksnprintf(m, sizeof(m), "copied %d bytes", r); t_print(s, m); }
    } else if ((!strcmp(argv[0], "mv") || !strcmp(argv[0], "ren") || !strcmp(argv[0], "move")) && argc >= 3) {
        char a[VFS_PATH_MAX], b[VFS_PATH_MAX];
        if (t_path(s, argv[1], a) < 0 || t_path(s, argv[2], b) < 0) { t_print(s, "bad path"); return; }
        int r = vfs_rename(a, b);
        if (r < 0) t_print(s, vfs_strerror(r));
    } else if (!strcmp(argv[0], "stat") && argc >= 2) {
        char canon[VFS_PATH_MAX]; vfs_stat_t st;
        if (t_path(s, argv[1], canon) < 0 || vfs_stat(canon, &st) < 0) { t_print(s, "stat: not found"); return; }
        char b[VFS_PATH_MAX + 40], disp[VFS_PATH_MAX + 4]; vfs_display(canon, disp, sizeof(disp));
        ksnprintf(b, sizeof(b), "  path : %s", disp); t_push(s, b);
        ksnprintf(b, sizeof(b), "  type : %s", st.is_dir ? "folder" : "file"); t_push(s, b);
        ksnprintf(b, sizeof(b), "  size : %lu B", (unsigned long)st.size); t_push(s, b);
        ksnprintf(b, sizeof(b), "  mtime: %lu (unix)", (unsigned long)st.mtime); t_push(s, b);
        ksnprintf(b, sizeof(b), "  store: %s", vfs_volume_name()); t_push(s, b);
    } else if (!strcmp(argv[0], "hexdump") && argc >= 2) {
        char canon[VFS_PATH_MAX];
        if (t_path(s, argv[1], canon) < 0) { t_print(s, "bad path"); return; }
        fs_file_t *f = fs_find(canon);
        if (!f || f->is_dir) { t_print(s, "hexdump: not found"); return; }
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
                uint8_t c = f->data[off + i];
                row[p++] = (c >= 0x20 && c <= 0x7E) ? (char)c : '.';
                if ((size_t)p >= sizeof(row) - 2) break;
            }
            if ((size_t)p < sizeof(row) - 1) row[p++] = '|';
            row[p] = 0;
            t_push(s, row);
            if (off >= 512) { t_print(s, "[... first 528 bytes shown]"); break; }
        }
    } else if ((!strcmp(argv[0], "rm") || !strcmp(argv[0], "del")) && argc >= 2) {
        char canon[VFS_PATH_MAX];
        if (t_path(s, argv[1], canon) < 0) { t_print(s, "bad path"); return; }
        int r = vfs_unlink(canon);
        if (r < 0) t_print(s, vfs_strerror(r));
    } else if (!strcmp(argv[0], "rmdir") && argc >= 2) {
        char canon[VFS_PATH_MAX];
        if (t_path(s, argv[1], canon) < 0) { t_print(s, "bad path"); return; }
        int r = vfs_rmdir(canon);
        if (r < 0) t_print(s, vfs_strerror(r));
    } else if (!strcmp(argv[0], "mkdir") && argc >= 2) {
        char canon[VFS_PATH_MAX];
        if (t_path(s, argv[1], canon) < 0) { t_print(s, "bad path"); return; }
        int r = vfs_mkdir(canon);
        if (r < 0) t_print(s, vfs_strerror(r));
    } else if (!strcmp(argv[0], "netstat")) {
        char b[110]; int n = 0;
        t_push(s, "  Proto  Local  Remote  State  queues");
        for (int i = 0; i < TCP_MAX_LISTEN; i++) {
            uint16_t port; int q;
            if (tcp_listen_info(i, &port, &q) == 0) { ksnprintf(b, sizeof(b), "  tcp    *:%u  *  LISTEN  (%d queued)", port, q); t_push(s, b); n++; }
        }
        for (int i = 0; i < TCP_MAX_CONNS; i++) {
            int cid, st; uint32_t rip, rxq, txq; uint16_t rport, lport;
            if (tcp_info(i, &cid, &st, &rip, &rport, &lport, &rxq, &txq) == 0) {
                char ip[20]; net_ip_str(rip, ip, sizeof(ip));
                ksnprintf(b, sizeof(b), "  tcp    *:%u  %s:%u  %s  rx %u  tx %u", lport, ip, rport, tcp_state_name(st), rxq, txq);
                t_push(s, b); n++;
            }
        }
        if (!n) t_push(s, "  (no listeners or connections)");
    } else if (!strcmp(argv[0], "services")) {
        static const char *names[] = { "icmp", "http", "ntp", "smb", "ssh" };
        if (argc >= 3 && !strcmp(argv[1], "ntpserver")) {
            if (services_set_ntp_server(argv[2]) < 0) t_print(s, "bad server name"); else t_print(s, "saved");
        } else if (argc >= 3) {
            int on = !strcmp(argv[2], "on") || !strcmp(argv[2], "1");
            int r = services_set(argv[1], on);
            if (r == -2) t_print(s, "that service is not included in this version");
            else if (r < 0) t_print(s, "unknown service (icmp, http, ntp, smb, ssh)");
            else t_print(s, "saved to C:\\system\\services.cfg");
        } else if (argc == 2 && !strcmp(argv[1], "ntpserver")) {
            t_print(s, "usage: services ntpserver <host[:port]>");
        } else {
            for (int i = 0; i < 5; i++) {
                char b[160];
                int v = services_get(names[i]);
                ksnprintf(b, sizeof(b), "  %s%s %s  %s", names[i], strlen(names[i]) < 4 ? " " : "", v ? "on " : "off", services_status(names[i]));
                t_push(s, b);
            }
            t_push(s, "  usage: services <name> on|off   |   ntp sync   |   ntpserver <host>");
        }
    } else if (!strcmp(argv[0], "ntpserver") && argc >= 2) {
        if (services_set_ntp_server(argv[1]) < 0) t_print(s, "bad server name"); else t_print(s, "saved");
    } else if (!strcmp(argv[0], "ntp")) {
        extern void ntp_sync_now(void);
        if (argc >= 2 && !strcmp(argv[1], "sync")) { ntp_sync_now(); t_print(s, "sync requested (see 'services')"); }
        else t_print(s, services_status("ntp"));
    } else if (!strcmp(argv[0], "df")) {
        char b[96];
        ksnprintf(b, sizeof(b), "C:  %s  %lu MiB free of %lu MiB", vfs_volume_name(),
                  (unsigned long)(vfs_free_bytes() >> 20), (unsigned long)(vfs_total_bytes() >> 20));
        t_print(s, b);
    } else if (!strcmp(argv[0], "write") && argc >= 3) {
        static char buf[FS_MAX_SIZE]; int n = 0;   // off the WM task stack
        for (int i = 2; i < argc; i++) {
            const char *p = argv[i];
            while (*p && n < FS_MAX_SIZE - 1) buf[n++] = *p++;
            if (i + 1 < argc && n < FS_MAX_SIZE - 1) buf[n++] = ' ';
        }
        char canon[VFS_PATH_MAX];
        if (t_path(s, argv[1], canon) < 0 || fs_write(canon, buf, n) < 0) { t_print(s, "write failed"); return; }
        char b[64];
        ksnprintf(b, sizeof(b), "wrote %d bytes to %s", n, argv[1]);
        t_print(s, b);
    } else if (!strcmp(argv[0], "touch") && argc >= 2) {
        char canon[VFS_PATH_MAX];
        if (t_path(s, argv[1], canon) < 0 || !fs_create(canon)) t_print(s, "touch failed");
    } else if (!strcmp(argv[0], "ps")) {
        int ids[16]; const char *names[16];
        task_list_snapshot(ids, names, 16);
        t_push(s, " PID  NAME");
        for (int j = 0; j < 16 && ids[j]; j++) {
            char b[64];
            ksnprintf(b, sizeof(b), " %3d  %s", ids[j], names[j]);
            t_push(s, b);
        }
    } else if (!strcmp(argv[0], "uptime")) {
        char b[64];
        ksnprintf(b, sizeof(b), "up %lu seconds", (unsigned long)(pit_ticks() / 100));
        t_print(s, b);
    } else if (!strcmp(argv[0], "ver")) {
        char vb[96];
        ksnprintf(vb, sizeof(vb),
                  "%s %s %s (build %s)",
                  SMOLOS_NAME, SMOLOS_EDITION_DESKTOP, SMOLOS_VERSION_TAG,
                  SMOLOS_BUILD_DATE);
        t_print(s, vb);
    } else if (!strcmp(argv[0], "echo")) {
        char buf[MAX_COLS + 1]; int n = 0;
        for (int i = 1; i < argc; i++) {
            const char *p = argv[i];
            while (*p && n < MAX_COLS - 1) buf[n++] = *p++;
            if (i + 1 < argc && n < MAX_COLS - 1) buf[n++] = ' ';
        }
        buf[n] = 0; t_print(s, buf);
    } else if (!strcmp(argv[0], "free")) {
        char b[80];
        ksnprintf(b, sizeof(b), "free=%lu  total=%lu",
                  (unsigned long)pmm_free_count_frames(),
                  (unsigned long)pmm_total_frames());
        t_print(s, b);
    } else if (!strcmp(argv[0], "heap")) {
        const char *sub = argc > 1 ? argv[1] : "";
        g_heap_sink = s;
        if (!strcmp(sub, "check")) {
            char b[80];
            ksnprintf(b, sizeof(b), "heap check: %d fault(s) found (details on serial)",
                      kheap_check(1));
            t_print(s, b);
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
        t_print(s, b);
    } else if (!strcmp(argv[0], "open") && argc >= 2) {
        extern void notepad_open_file(const char *);
        notepad_open_file(argv[1]);
    } else if (!strcmp(argv[0], "run") && argc >= 2) {
        const wm_app_t *app = wm_app_find(argv[1]);
        if (app && wm_app_launch(app) == 0) { t_print(s, "started"); return; }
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
            int pid = proc_spawn(argv[1], args, 0);
            char b[80];
            if (pid > 0) ksnprintf(b, sizeof(b), "started %s (pid %d)", argv[1], pid);
            else ksnprintf(b, sizeof(b), "could not start %s", argv[1]);
            t_print(s, b);
        } else if (!strcmp(argv[1], "list")) {
            t_print(s, "programs in the app pack:");
            char row[MAX_COLS + 1]; row[0] = 0;
            for (int i = 0; i < pak_count(); i++) {
                const char *nm = pak_name_at(i);
                if (strlen(row) + strlen(nm) + 2 > 70) { t_print(s, row); row[0] = 0; }
                t_cat(row, sizeof(row), "  ");
                t_cat(row, sizeof(row), nm);
            }
            if (row[0]) t_print(s, row);
        } else {
            t_print(s, "unknown app (try 'run list')");
        }
    } else {
        char b[80];
        ksnprintf(b, sizeof(b), "unknown command: %s (try 'help')", argv[0]);
        t_print(s, b);
    }
}

static int term_event(window_t *w, wm_msg_t *m) {
    term_state_t *s = (term_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);

    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_BLACK);
            wm_draw_panel_sunken(cx, cy, cw, ch);
            int y = cy + 6;
            for (int i = 0; i < s->used; i++) {
                int idx = (s->top + i) % MAX_LINES;
                gfx_text(cx + 6, y, s->con[idx], COL_GREEN, COL_BLACK, 1);
                y += LINE_H;
            }
            char prompt[MAX_COLS + 16];
            ksnprintf(prompt, sizeof(prompt), "%s%s_", PROMPT_PFX, s->line);
            gfx_text(cx + 6, y, prompt, COL_WHITE, COL_BLACK, 1);
            return 0;
        }
        case WM_EVT_KEY: {
            if (m->ch == KEY_ENTER) {
                s->line[s->n] = 0;
                char copy[MAX_COLS + 1];
                for (int i = 0; i <= s->n; i++) copy[i] = s->line[i];
                t_run(s, copy);
                s->n = 0; s->line[0] = 0;
            } else if (m->ch == KEY_BACKSPACE) {
                if (s->n > 0) { s->n--; s->line[s->n] = 0; }
            } else if (m->ch >= 0x20 && m->ch <= 0x7E && s->n < MAX_COLS) {
                s->line[s->n++] = m->ch; s->line[s->n] = 0;
            }
            wm_invalidate(w);
            return 0;
        }
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void terminal_launch(void) {
    term_state_t *s = (term_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    t_push(s, "SmolOS terminal - type 'help' for commands.");
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("Terminal", (W - 600) / 2 - 30, (H - 360) / 2 + 30,
              600, 360, COL_BLACK, term_event, s)) kfree(s);   // 17th window: no slot
}
