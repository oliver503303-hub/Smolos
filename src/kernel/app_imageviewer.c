// SmolOS — Image Viewer.
//
// Shows the small built-in 64x64 sample images plus a few procedurally
// generated patterns. Useful as an icon-set browser in lieu of a real
// raster format reader.

#include "kernel.h"
#include "wm.h"

#define IMG_SIZE 64

typedef struct {
    color_t pixels[IMG_SIZE][IMG_SIZE];
    int     idx;
} iv_state_t;

static void make_pattern(iv_state_t *s, int kind) {
    for (int y = 0; y < IMG_SIZE; y++)
        for (int x = 0; x < IMG_SIZE; x++) {
            color_t c;
            switch (kind) {
                case 0: c = ((x ^ y) & 7) ? COL_TEAL : COL_WHITE; break;
                case 1: c = (x / 4 + y / 4) & 1 ? COL_BLACK : COL_LIGHT_GRAY; break;
                case 2: c = (x * 4) << 16 | (y * 4) << 8 | (x ^ y); break;
                case 3: c = (x % 8 < 2 || y % 8 < 2) ? COL_BLUE : COL_YELLOW; break;
                case 4: {
                    int r = (x - 32) * (x - 32) + (y - 32) * (y - 32);
                    c = (r < 800) ? COL_RED : COL_WHITE;
                    if (r < 200) c = COL_YELLOW;
                    break;
                }
                default: c = COL_BLACK;
            }
            s->pixels[y][x] = c;
        }
}

static int iv_event(window_t *w, wm_msg_t *m) {
    iv_state_t *s = (iv_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int img_x = cx + (cw - IMG_SIZE * 4) / 2;
    int img_y = cy + 16;
    int btn_y = img_y + IMG_SIZE * 4 + 16;

    switch (m->type) {
        case WM_EVT_PAINT:
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
            wm_draw_panel_sunken(img_x - 4, img_y - 4, IMG_SIZE * 4 + 8, IMG_SIZE * 4 + 8);
            // 4x scale the image
            for (int y = 0; y < IMG_SIZE; y++)
                for (int x = 0; x < IMG_SIZE; x++)
                    for (int sy = 0; sy < 4; sy++)
                        for (int sx = 0; sx < 4; sx++)
                            gfx_put_px(img_x + x * 4 + sx, img_y + y * 4 + sy,
                                       s->pixels[y][x]);
            wm_draw_button(cx + 16, btn_y, 80, 26, "< Prev", 0);
            wm_draw_button(cx + cw - 96, btn_y, 80, 26, "Next >", 0);
            char info[40];
            ksnprintf(info, sizeof(info), "Pattern %d / 5", s->idx + 1);
            gfx_text(cx + cw / 2 - 30, btn_y + 8, info, COL_BLACK, COL_LIGHT_GRAY, 1);
            return 0;
        case WM_EVT_MOUSE_DOWN:
            if (m->y >= btn_y && m->y < btn_y + 26) {
                if (m->x >= cx + 16 && m->x < cx + 96) {
                    s->idx = (s->idx + 4) % 5;
                    make_pattern(s, s->idx);
                    wm_invalidate(w);
                } else if (m->x >= cx + cw - 96 && m->x < cx + cw - 16) {
                    s->idx = (s->idx + 1) % 5;
                    make_pattern(s, s->idx);
                    wm_invalidate(w);
                }
            }
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void imageviewer_launch(void) {
    iv_state_t *s = (iv_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    s->idx = 0;
    make_pattern(s, 0);
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("Image Viewer", (W - 320) / 2, (H - 360) / 2,
              320, 360, COL_LIGHT_GRAY, iv_event, s)) kfree(s);   // 17th window: no slot
}
