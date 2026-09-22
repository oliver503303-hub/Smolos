// SmolOS — Terminal app: window-hosted version of the original shell.

#include "kernel.h"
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

    char *argv[12];
    int argc = 0;
    char *save = 0;
    char *t = strtok_r(line, " \t", &save);
    while (t && argc < 11) { argv[argc++] = t; t = strtok_r(0, " \t", &save); }
    argv[argc] = 0;
    if (argc == 0) return;

    if (!strcmp(argv[0], "help")) {
        t_print(s,
                "commands: help clear ls dir cat type cp copy write rm del\n"
                "          touch mkdir cd pwd stat hexdump ps uptime ver\n"
                "          echo free heap date open run\n"
                "heap [classes|leaks|check]  kernel heap stats\n");
    } else if (!strcmp(argv[0], "clear")) {
        s->top = s->used = 0;
    } else if (!strcmp(argv[0], "ls") || !strcmp(argv[0], "dir")) {
        fs_file_t *f[FS_MAX_FILES];
        int n = fs_list(f, FS_MAX_FILES);
        for (int i = 0; i < n; i++) {
            char b[80];
            ksnprintf(b, sizeof(b), "  %5u  %s", f[i]->size, f[i]->name);
            t_push(s, b);
        }
    } else if ((!strcmp(argv[0], "cat") || !strcmp(argv[0], "type")) && argc >= 2) {
        static char buf[FS_MAX_SIZE + 1];      // off the WM task stack
        int n = fs_read(argv[1], buf, FS_MAX_SIZE);
        if (n < 0) { t_print(s, "no such file"); return; }
        buf[n] = 0; t_print(s, buf);
    } else if ((!strcmp(argv[0], "cp") || !strcmp(argv[0], "copy")) && argc >= 3) {
        fs_file_t *src = fs_find(argv[1]);
        if (!src) { t_print(s, "cp: source not found"); return; }
        if (fs_write(argv[2], src->data, src->size) < 0)
            t_print(s, "cp: write failed");
    } else if (!strcmp(argv[0], "stat") && argc >= 2) {
        fs_file_t *f = fs_find(argv[1]);
        if (!f) { t_print(s, "stat: not found"); return; }
        char b[120];
        ksnprintf(b, sizeof(b), "  name : %s",   f->name); t_push(s, b);
        ksnprintf(b, sizeof(b), "  size : %u B", f->size); t_push(s, b);
        ksnprintf(b, sizeof(b), "  store: %s",
                  fs_uses_disk() ? "SmolFS on IDE disk" : "ramfs (volatile)");
        t_push(s, b);
    } else if (!strcmp(argv[0], "hexdump") && argc >= 2) {
        fs_file_t *f = fs_find(argv[1]);
        if (!f) { t_print(s, "hexdump: not found"); return; }
        char row[80];
        for (uint32_t off = 0; off < f->size; off += 16) {
            int p = ksnprintf(row, sizeof(row), "%08x  ", off);
            for (uint32_t i = 0; i < 16; i++) {
                if (off + i < f->size)
                    p += ksnprintf(row + p, sizeof(row) - p, "%02x ", f->data[off + i]);
                else
                    p += ksnprintf(row + p, sizeof(row) - p, "   ");
                if (i == 7) p += ksnprintf(row + p, sizeof(row) - p, " ");
            }
            p += ksnprintf(row + p, sizeof(row) - p, " |");
            for (uint32_t i = 0; i < 16 && off + i < f->size; i++) {
                uint8_t c = f->data[off + i];
                row[p++] = (c >= 0x20 && c <= 0x7E) ? (char)c : '.';
                if ((size_t)p >= sizeof(row) - 2) break;
            }
            if ((size_t)p < sizeof(row) - 1) row[p++] = '|';
            row[p] = 0;
            t_push(s, row);
        }
    } else if ((!strcmp(argv[0], "rm") || !strcmp(argv[0], "del")) && argc >= 2) {
        if (fs_unlink(argv[1]) < 0) t_print(s, "no such file");
    } else if (!strcmp(argv[0], "mkdir") && argc >= 2) {
        char marker[FS_MAX_NAME];
        int n = 0;
        while (argv[1][n] && n < FS_MAX_NAME - 2) { marker[n] = argv[1][n]; n++; }
        if (n > 0 && marker[n - 1] != '/') marker[n++] = '/';
        marker[n] = 0;
        if (!fs_create(marker)) t_print(s, "mkdir failed");
        else fs_write(marker, "", 0);
    } else if (!strcmp(argv[0], "pwd")) {
        t_print(s, "/");
    } else if (!strcmp(argv[0], "write") && argc >= 3) {
        static char buf[FS_MAX_SIZE]; int n = 0;   // off the WM task stack
        for (int i = 2; i < argc; i++) {
            const char *p = argv[i];
            while (*p && n < FS_MAX_SIZE - 1) buf[n++] = *p++;
            if (i + 1 < argc && n < FS_MAX_SIZE - 1) buf[n++] = ' ';
        }
        fs_write(argv[1], buf, n);
        char b[64];
        ksnprintf(b, sizeof(b), "wrote %d bytes to %s", n, argv[1]);
        t_print(s, b);
    } else if (!strcmp(argv[0], "touch") && argc >= 2) {
        if (!fs_create(argv[1])) t_print(s, "touch failed");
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
