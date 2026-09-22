// SmolOS — Task Manager. Mimics Win98's "Close Program" dialog.

#include "kernel.h"
#include "wm.h"

typedef struct {
    int    sel;
    int    end_pressed;
    int    new_pressed;
} tm_state_t;

static int tm_event(window_t *w, wm_msg_t *m) {
    tm_state_t *s = (tm_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int list_x = cx + 12, list_y = cy + 28;
    int list_w = cw - 24,  list_h = ch - 80;
    int btn_w = 90, btn_h = 26;
    int btn_y = cy + ch - 40;
    int end_x   = cx + 12;
    int new_x   = cx + 12 + btn_w + 12;
    int close_x = cx + cw - btn_w - 12;

    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
            gfx_text(cx + 12, cy + 8,
                     "These programs are running:",
                     COL_BLACK, COL_LIGHT_GRAY, 1);
            wm_draw_field(list_x, list_y, list_w, list_h);
            int n = wm_window_count();
            for (int i = 0; i < n; i++) {
                window_t *win = wm_window_at(i);
                int yy = list_y + 4 + i * 16;
                if (i == s->sel) gfx_fill(list_x + 2, yy, list_w - 4, 14, 0x000080);
                gfx_text(list_x + 8, yy + 3, win->title,
                         (i == s->sel) ? COL_WHITE : COL_BLACK,
                         (i == s->sel) ? 0x000080 : COL_WHITE, 1);
            }
            wm_draw_button(end_x,   btn_y, btn_w, btn_h, "End Task",   s->end_pressed);
            wm_draw_button(new_x,   btn_y, btn_w, btn_h, "New Task",   s->new_pressed);
            wm_draw_button(close_x, btn_y, btn_w, btn_h, "Cancel",     0);
            return 0;
        }
        case WM_EVT_MOUSE_DOWN:
            if (m->y >= list_y && m->y < list_y + list_h) {
                int i = (m->y - list_y - 4) / 16;
                if (i >= 0 && i < wm_window_count()) {
                    s->sel = i;
                    wm_invalidate(w);
                }
            } else if (m->x >= end_x && m->x < end_x + btn_w &&
                       m->y >= btn_y && m->y < btn_y + btn_h) {
                window_t *win = wm_window_at(s->sel);
                if (win == w) { wm_close(w); return 0; }   // ending ourselves: state is gone
                if (win) {
                    // v4.0: a user program's window — end the whole
                    // process, even if it is stuck in a loop.
                    proc_t *p = proc_window_owner(win);
                    if (p) proc_kill(proc_pid(p));
                    else wm_close(win);
                }
                wm_invalidate(w);
            } else if (m->x >= new_x && m->x < new_x + btn_w &&
                       m->y >= btn_y && m->y < btn_y + btn_h) {
                wm_prompt("New Task", "Open program:", "Notepad", 0, 0);
            } else if (m->x >= close_x && m->x < close_x + btn_w &&
                       m->y >= btn_y && m->y < btn_y + btn_h) {
                wm_close(w);
            }
            return 0;
        case WM_EVT_KEY:
            if (m->ch == KEY_ESC) wm_close(w);
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void taskman_launch(void) {
    tm_state_t *s = (tm_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("Close Program", (W - 360) / 2, (H - 240) / 2,
              360, 240, COL_LIGHT_GRAY, tm_event, s)) kfree(s);   // 17th window: no slot
}
