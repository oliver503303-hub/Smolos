// SmolOS — Character Map.
//
// Shows every printable character in the 8x8 font. Click a glyph to
// "select" it (just shows it bigger in the preview area). Useful as a
// font sample.

#include "kernel.h"
#include "wm.h"

typedef struct {
    int sel;
} cm_state_t;

#define COLS 16
#define ROWS 6
#define CELL_W 24
#define CELL_H 24

static int cm_event(window_t *w, wm_msg_t *m) {
    cm_state_t *s = (cm_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int gx = cx + 12, gy = cy + 12;

    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
            wm_draw_panel_sunken(gx - 2, gy - 2, COLS * CELL_W + 4, ROWS * CELL_H + 4);
            for (int r = 0; r < ROWS; r++)
                for (int c = 0; c < COLS; c++) {
                    int ch_ = 0x20 + r * COLS + c;
                    if (ch_ > 0x7E) continue;
                    int x = gx + c * CELL_W;
                    int y = gy + r * CELL_H;
                    color_t bg = (s->sel == ch_) ? 0x000080 : COL_WHITE;
                    color_t fg = (s->sel == ch_) ? COL_WHITE : COL_BLACK;
                    gfx_fill(x, y, CELL_W - 1, CELL_H - 1, bg);
                    gfx_char(x + 8, y + 8, (char)ch_, fg, bg, 1);
                }

            // preview box
            int px = gx + COLS * CELL_W + 16;
            int py = gy;
            int pw = cw - (COLS * CELL_W) - 40;
            int ph = ROWS * CELL_H + 4;
            wm_draw_panel_sunken(px, py, pw, ph);
            gfx_fill(px + 2, py + 2, pw - 4, ph - 4, COL_WHITE);
            char buf[8] = { (char)s->sel, 0 };
            gfx_text(px + 16, py + 30, buf, COL_BLACK, COL_WHITE, 6);
            char info[48];
            ksnprintf(info, sizeof(info), "Code: 0x%02X (%d)", s->sel, s->sel);
            gfx_text(px + 16, py + 100, info, COL_BLACK, COL_WHITE, 1);
            return 0;
        }
        case WM_EVT_MOUSE_DOWN: {
            int c = (m->x - gx) / CELL_W;
            int r = (m->y - gy) / CELL_H;
            if (c >= 0 && c < COLS && r >= 0 && r < ROWS) {
                int ch_ = 0x20 + r * COLS + c;
                if (ch_ <= 0x7E) {
                    s->sel = ch_;
                    wm_invalidate(w);
                }
            }
            return 0;
        }
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void charmap_launch(void) {
    cm_state_t *s = (cm_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    s->sel = 'A';
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("Character Map", (W - 600) / 2, (H - 240) / 2,
              600, 240, COL_LIGHT_GRAY, cm_event, s)) kfree(s);   // 17th window: no slot
}
