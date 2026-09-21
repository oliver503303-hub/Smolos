// SmolOS — Command Prompt theme. A black-box shell that looks like a
// classic DOS box, intentionally branded as our own SmolOS Command
// Prompt rather than impersonating any vendor.

#include "kernel.h"
#include "wm.h"
#include "smolos/version.h"

#define LINE_H   12
#define MAX_COLS 80
#define MAX_LINES 22
#define PROMPT_PFX "C:\\> "

typedef struct {
    char    con[MAX_LINES][MAX_COLS + 1];
    int     top, used;
    char    line[MAX_COLS + 1];
    int     n;
} dos_state_t;

static void d_push(dos_state_t *s, const char *line) {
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

static void d_print(dos_state_t *s, const char *txt) {
    char buf[MAX_COLS + 1];
    int n = 0;
    while (*txt) {
        if (*txt == '\n' || n == MAX_COLS) {
            buf[n] = 0; d_push(s, buf); n = 0;
            if (*txt == '\n') { txt++; continue; }
        }
        buf[n++] = *txt++;
    }
    if (n) { buf[n] = 0; d_push(s, buf); }
}

static void d_run(dos_state_t *s, char *line) {
    while (*line == ' ') line++;
    if (!*line) return;
    char echo[MAX_COLS + 16];
    ksnprintf(echo, sizeof(echo), "%s%s", PROMPT_PFX, line);
    d_push(s, echo);

    if (!strncmp(line, "dir", 3)) {
        d_print(s, " Volume in drive C is SMOLOS");
        d_print(s, " Volume Serial Number is BEEF-CAFE\n");
        d_print(s, " Directory of C:\\\n");
        fs_file_t *f[FS_MAX_FILES];
        int n = fs_list(f, FS_MAX_FILES);
        for (int i = 0; i < n; i++) {
            char b[80];
            ksnprintf(b, sizeof(b), " %-30s %8u  04-30-26 12:00",
                      f[i]->name, f[i]->size);
            d_push(s, b);
        }
        char b[64];
        ksnprintf(b, sizeof(b), " %d File(s)", n);
        d_push(s, b);
    } else if (!strncmp(line, "cls", 3)) {
        s->top = s->used = 0;
    } else if (!strncmp(line, "ver", 3)) {
        char vb[80];
        ksnprintf(vb, sizeof(vb), "SmolOS [Version %s]", SMOLOS_VERSION_STR);
        d_print(s, vb);
        d_print(s, "(C) 2026 Oliver");
    } else if (!strncmp(line, "type ", 5)) {
        // Static, not on the stack: every app handler runs on the WM
        // task's stack and a 4 KiB frame here was a quarter of it.
        static char buf[FS_MAX_SIZE + 1];
        int n = fs_read(line + 5, buf, FS_MAX_SIZE);
        if (n < 0) d_print(s, "File not found");
        else { buf[n] = 0; d_print(s, buf); }
    } else if (!strncmp(line, "echo ", 5)) {
        d_print(s, line + 5);
    } else if (!strncmp(line, "exit", 4)) {
        // close window (handled by event)
        d_print(s, "(Close the window to exit.)");
    } else if (!strncmp(line, "help", 4)) {
        d_print(s, "Commands: dir, cls, ver, type FILE, echo TEXT, exit, help");
    } else {
        d_print(s, "Bad command or file name");
    }
}

static int d_event(window_t *w, wm_msg_t *m) {
    dos_state_t *s = (dos_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_BLACK);
            int y = cy + 6;
            for (int i = 0; i < s->used; i++) {
                int idx = (s->top + i) % MAX_LINES;
                gfx_text(cx + 6, y, s->con[idx], COL_LIGHT_GRAY, COL_BLACK, 1);
                y += LINE_H;
            }
            char prompt[MAX_COLS + 16];
            ksnprintf(prompt, sizeof(prompt), "%s%s_", PROMPT_PFX, s->line);
            gfx_text(cx + 6, y, prompt, COL_WHITE, COL_BLACK, 1);
            return 0;
        }
        case WM_EVT_KEY:
            if (m->ch == KEY_ENTER) {
                s->line[s->n] = 0;
                char copy[MAX_COLS + 1];
                for (int i = 0; i <= s->n; i++) copy[i] = s->line[i];
                d_run(s, copy);
                s->n = 0; s->line[0] = 0;
            } else if (m->ch == KEY_BACKSPACE) {
                if (s->n > 0) { s->n--; s->line[s->n] = 0; }
            } else if (m->ch >= 0x20 && m->ch <= 0x7E && s->n < MAX_COLS) {
                s->line[s->n++] = m->ch; s->line[s->n] = 0;
            }
            wm_invalidate(w);
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void dosprompt_launch(void) {
    dos_state_t *s = (dos_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    char banner[64];
    ksnprintf(banner, sizeof(banner),
              "SmolOS Command Prompt [Version %s]", SMOLOS_VERSION_STR);
    d_push(s, banner);
    d_push(s, "(C) 2026 Oliver");
    d_push(s, "");
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("Command Prompt", (W - 540) / 2 + 20, (H - 320) / 2 + 30,
              540, 320, COL_BLACK, d_event, s)) kfree(s);   // 17th window: no slot
}
