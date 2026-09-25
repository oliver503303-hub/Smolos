// Hello — the smallest SmolOS user program: one window, a counter that
// ticks on the 10 Hz timer, a button, and the keys you type. Doubles as
// the smoke test for the process runtime.

#include "kernel.h"
#include "wm.h"

typedef struct {
    int ticks;
    int clicks;
    char last[40];
    int pressed;
} hello_state_t;

static int hello_event(window_t *w, wm_msg_t *m) {
    hello_state_t *s = (hello_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int bx = cx + 20, by = cy + ch - 40, bw = 120, bh = 26;
    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_XP_FACE);
            gfx_text_bold(cx + 20, cy + 16, "Hello from ring 3!", 0x1F3C8C, 2);
            char b[80];
            ksnprintf(b, sizeof(b), "This window is drawn by a user-space process (pid %d).",
                      (int)0);
            gfx_text_t(cx + 20, cy + 50, "This window is drawn by a user-space process.", COL_BLACK, 1);
            gfx_text_t(cx + 20, cy + 64, "The kernel only blits the back-buffer.", COL_BLACK, 1);
            ksnprintf(b, sizeof(b), "Timer ticks: %d   Button clicks: %d", s->ticks, s->clicks);
            gfx_text_t(cx + 20, cy + 92, b, COL_BLACK, 1);
            ksnprintf(b, sizeof(b), "Last keys: %s", s->last);
            gfx_text_t(cx + 20, cy + 108, b, COL_BLACK, 1);
            wm_draw_button(bx, by, bw, bh, "Click me", s->pressed);
            return 0;
        }
        case WM_EVT_TIMER:
            s->ticks++;
            if (s->ticks % 10 == 0) wm_invalidate(w);
            return 0;
        case WM_EVT_MOUSE_DOWN:
            if (m->button == 1 && m->x >= bx && m->x < bx + bw && m->y >= by && m->y < by + bh) {
                s->pressed = 1; s->clicks++; wm_invalidate(w);
            }
            return 0;
        case WM_EVT_MOUSE_UP:
        case WM_EVT_BLUR:
            if (s->pressed) { s->pressed = 0; wm_invalidate(w); }
            return 0;
        case WM_EVT_KEY: {
            int n = (int)strlen(s->last);
            if (m->ch == KEY_BACKSPACE) { if (n) s->last[n - 1] = 0; }
            else if (m->ch >= 0x20 && m->ch <= 0x7E && n < (int)sizeof(s->last) - 1) { s->last[n] = m->ch; s->last[n + 1] = 0; }
            wm_invalidate(w);
            return 0;
        }
        case WM_EVT_CLOSE:
            kfree(s);
            return 0;
        default:
            return 0;
    }
}

void hello_launch(void) {
    hello_state_t *s = (hello_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = 420, h = 220;
    if (!wm_create("Hello (user process)", (W - w) / 2, (H - h) / 2, w, h,
                   COL_LIGHT_GRAY, hello_event, s)) kfree(s);
}
