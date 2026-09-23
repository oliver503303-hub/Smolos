// SmolOS — Terminal app: window-hosted version of the original shell.
// v5.1: the commands themselves live in cmdshell.c (shared with SSH).

#include "kernel.h"
#include "wm.h"
#include "cmdshell.h"
#include "users.h"
#include "session.h"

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
    cmd_ctx_t ctx;               // v5.1: working directory and output sink for cmdshell.c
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

static void t_line(cmd_ctx_t *c, const char *text) { t_print((term_state_t *)c->user, text); }

static void t_run(term_state_t *s, char *line) {
    while (*line == ' ') line++;
    if (!*line) return;
    char echo[MAX_COLS + 16];
    ksnprintf(echo, sizeof(echo), "%s%s", PROMPT_PFX, line);
    t_push(s, echo);
    s->ctx.line = t_line;
    s->ctx.user = s;
    s->ctx.remote = 0;
    s->ctx.clear = 0;
    cmd_run(&s->ctx, line);
    if (s->ctx.clear) s->top = s->used = 0;
}

static int term_event(window_t *w, wm_msg_t *m) {
    term_state_t *s = (term_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);

    switch (m->type) {
        case WM_EVT_PAINT: {
            // v5.1: the sunken frame fills with the face colour, so draw it
            // first and the black console area inside it (it was beige).
            wm_draw_panel_sunken(cx, cy, cw, ch);
            gfx_fill(cx + 2, cy + 2, cw - 3, ch - 3, COL_BLACK);
            // v5.1: clip every line to the window (it was drawn past the
            // right edge when the window was narrower than 96 columns)
            int fit = (cw - 12) / 8;
            if (fit < 1) fit = 1;
            if (fit > MAX_COLS + 15) fit = MAX_COLS + 15;
            char clip[MAX_COLS + 16];
            int y = cy + 6;
            for (int i = 0; i < s->used; i++) {
                int idx = (s->top + i) % MAX_LINES;
                strncpy(clip, s->con[idx], (size_t)fit); clip[fit] = 0;
                gfx_text(cx + 6, y, clip, COL_GREEN, COL_BLACK, 1);
                y += LINE_H;
            }
            char prompt[MAX_COLS + 16];
            ksnprintf(prompt, sizeof(prompt), "%s%s_", PROMPT_PFX, s->line);
            int pl = (int)strlen(prompt);
            // keep the end of a long command line (where the cursor is) in view
            gfx_text(cx + 6, y, pl > fit ? prompt + (pl - fit) : prompt, COL_WHITE, COL_BLACK, 1);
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
    // v5.4: start in the user's home folder (C:\Users\<name>)
    if (users_home(session_uid(), s->ctx.cwd, sizeof(s->ctx.cwd)) < 0) strcpy(s->ctx.cwd, "/");
    int W = (int)gfx_w(), H = (int)gfx_h();
    // v5.1: wide enough for the 96 columns the lines are wrapped at
    int tw = MAX_COLS * 8 + 12 + 2 * WM_BORDER + 4;
    if (tw > W - 20) tw = W - 20;
    if (!wm_create("Terminal", (W - tw) / 2 - 30 > 0 ? (W - tw) / 2 - 30 : 0, (H - 360) / 2 + 30,
              tw, 360, COL_BLACK, term_event, s)) kfree(s);   // 17th window: no slot
}
