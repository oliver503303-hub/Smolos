// SmolOS — Conway's Game of Life.

#include "kernel.h"
#include "wm.h"

#define GW 80
#define GH 50
#define CL 10

typedef struct {
    uint8_t  grid[GH][GW];
    uint8_t  next[GH][GW];
    int      gen;
    int      paused;
    uint64_t step_tick;
    uint32_t rng;
    int      grid_x, grid_y;   // screen origin of the grid
} lf_state_t;

static uint32_t lf_rand(lf_state_t *s) { s->rng = s->rng * 1103515245 + 12345; return s->rng >> 16; }

static void lf_randomize(lf_state_t *s) {
    for (int y = 0; y < GH; y++)
        for (int x = 0; x < GW; x++)
            s->grid[y][x] = (lf_rand(s) % 4 == 0) ? 1 : 0;
    s->gen = 0;
}

static void lf_step(lf_state_t *s) {
    for (int y = 0; y < GH; y++)
        for (int x = 0; x < GW; x++) {
            int n = 0;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    if (!dx && !dy) continue;
                    int nx = (x + dx + GW) % GW;
                    int ny = (y + dy + GH) % GH;
                    n += s->grid[ny][nx];
                }
            int alive = s->grid[y][x];
            s->next[y][x] = (alive ? (n == 2 || n == 3) : (n == 3));
        }
    for (int y = 0; y < GH; y++)
        for (int x = 0; x < GW; x++) s->grid[y][x] = s->next[y][x];
    s->gen++;
}

static void lf_draw(window_t *w, lf_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
    wm_draw_panel_sunken(s->grid_x - 2, s->grid_y - 2, GW * CL + 4, GH * CL + 4);
    gfx_fill(s->grid_x, s->grid_y, GW * CL, GH * CL, COL_BLACK);
    int alive = 0;
    for (int y = 0; y < GH; y++)
        for (int x = 0; x < GW; x++)
            if (s->grid[y][x]) {
                gfx_fill(s->grid_x + x * CL + 1, s->grid_y + y * CL + 1, CL - 2, CL - 2, COL_GREEN);
                alive++;
            }
    char buf[60];
    ksnprintf(buf, sizeof(buf),
              "Gen %d   Alive %d   Space=pause  R=randomize  C=clear",
              s->gen, alive);
    gfx_text(cx + 8, cy + ch - 16, buf, COL_BLACK, COL_LIGHT_GRAY, 1);
}

static int lf_event(window_t *w, wm_msg_t *m) {
    lf_state_t *s = (lf_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    (void)cw; (void)ch;
    s->grid_x = cx + 8;
    s->grid_y = cy + 8;

    switch (m->type) {
        case WM_EVT_PAINT: lf_draw(w, s); return 0;
        case WM_EVT_TIMER: {
            uint64_t now = pit_ticks();
            if (!s->paused && now - s->step_tick > 8) {
                s->step_tick = now;
                lf_step(s);
                wm_invalidate(w);
            }
            return 0;
        }
        case WM_EVT_MOUSE_DOWN: {
            int ox = m->x - s->grid_x, oy = m->y - s->grid_y;
            if (ox < 0 || oy < 0) return 0;
            int gx = ox / CL, gy = oy / CL;
            if (gx < GW && gy < GH) {
                s->grid[gy][gx] = !s->grid[gy][gx];
                wm_invalidate(w);
            }
            return 0;
        }
        case WM_EVT_KEY:
            if (m->ch == ' ') s->paused = !s->paused;
            else if (m->ch == 'r' || m->ch == 'R') lf_randomize(s);
            else if (m->ch == 'c' || m->ch == 'C') {
                for (int y = 0; y < GH; y++) for (int x = 0; x < GW; x++) s->grid[y][x] = 0;
                s->gen = 0;
            }
            wm_invalidate(w);
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void life_launch(void) {
    lf_state_t *s = (lf_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    s->rng = (uint32_t)pit_ticks() ^ 0x42424242;
    lf_randomize(s);
    s->step_tick = pit_ticks();
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = GW * CL + 24;
    int h = GH * CL + 50 + WM_TITLE_H;
    if (h > H - WM_TASKBAR_H - 40) h = H - WM_TASKBAR_H - 40;
    if (!wm_create("Game of Life", (W - w) / 2, (H - h) / 2 - 30,
                   w, h, COL_LIGHT_GRAY, lf_event, s)) { kfree(s); return; }
}
