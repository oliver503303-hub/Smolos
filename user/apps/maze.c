// SmolOS — Maze. Random recursive-backtracker maze with a marker the
// player moves with WASD to reach the goal.

#include "kernel.h"
#include "wm.h"

#define MZ_W 41
#define MZ_H 25
#define CL   16

typedef struct { int16_t x, y; } mz_cell_t;

typedef struct {
    uint8_t   cells[MZ_H][MZ_W];   // 1 = wall, 0 = floor
    int       px, py;
    int       gx, gy;
    int       won;
    uint32_t  rng;
    int       grid_x, grid_y;      // screen origin of the grid
    mz_cell_t stack[MZ_W * MZ_H];  // explicit carve stack (no recursion)
    int       sp;
} mz_state_t;

static uint32_t mz_rand(mz_state_t *s) { s->rng = s->rng * 1664525 + 1013904223; return s->rng >> 16; }

// Randomised depth-first carve driven by an explicit stack kept in the
// (heap-allocated) state, so a big maze can't blow the 32 KiB task stack.
static void mz_carve(mz_state_t *s, int x, int y) {
    static const int dx[4] = { 0, 0, -2, 2 };
    static const int dy[4] = { -2, 2, 0, 0 };
    const int cap = (int)(sizeof(s->stack) / sizeof(s->stack[0]));
    s->sp = 0;
    s->cells[y][x] = 0;
    s->stack[s->sp].x = (int16_t)x;
    s->stack[s->sp].y = (int16_t)y;
    s->sp++;
    while (s->sp > 0) {
        int px = s->stack[s->sp - 1].x, py = s->stack[s->sp - 1].y;
        int cand[4], nc = 0;
        for (int d = 0; d < 4; d++) {
            int nx = px + dx[d], ny = py + dy[d];
            if (nx <= 0 || ny <= 0 || nx >= MZ_W - 1 || ny >= MZ_H - 1) continue;
            if (s->cells[ny][nx] == 0) continue;
            cand[nc++] = d;
        }
        if (nc == 0) { s->sp--; continue; }
        int d = cand[mz_rand(s) % (uint32_t)nc];
        int nx = px + dx[d], ny = py + dy[d];
        s->cells[py + dy[d] / 2][px + dx[d] / 2] = 0;
        s->cells[ny][nx] = 0;
        if (s->sp < cap) {
            s->stack[s->sp].x = (int16_t)nx;
            s->stack[s->sp].y = (int16_t)ny;
            s->sp++;
        }
    }
}

static void mz_new(mz_state_t *s) {
    for (int y = 0; y < MZ_H; y++) for (int x = 0; x < MZ_W; x++) s->cells[y][x] = 1;
    mz_carve(s, 1, 1);
    s->px = 1; s->py = 1;
    s->gx = MZ_W - 2; s->gy = MZ_H - 2;
    s->cells[s->gy][s->gx] = 0;
    s->won = 0;
}

static void mz_draw(window_t *w, mz_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
    wm_draw_panel_sunken(s->grid_x - 2, s->grid_y - 2, MZ_W * CL + 4, MZ_H * CL + 4);
    for (int y = 0; y < MZ_H; y++)
        for (int x = 0; x < MZ_W; x++) {
            color_t c = s->cells[y][x] ? COL_DARK_GRAY : COL_WHITE;
            gfx_fill(s->grid_x + x * CL, s->grid_y + y * CL, CL, CL, c);
        }
    gfx_fill(s->grid_x + s->gx * CL + 2, s->grid_y + s->gy * CL + 2, CL - 4, CL - 4, COL_GREEN);
    gfx_fill(s->grid_x + s->px * CL + 2, s->grid_y + s->py * CL + 2, CL - 4, CL - 4, COL_RED);
    gfx_text(cx + 8, cy + ch - 16,
             "WASD to move; reach the green tile. N for new maze.",
             COL_BLACK, COL_LIGHT_GRAY, 1);
    if (s->won) {
        gfx_fill(cx + cw / 2 - 60, cy + ch / 2 - 14, 120, 28, COL_YELLOW);
        gfx_text(cx + cw / 2 - 30, cy + ch / 2 - 4, "YOU WIN", COL_BLACK, COL_YELLOW, 2);
    }
}

static int mz_event(window_t *w, wm_msg_t *m) {
    mz_state_t *s = (mz_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    (void)cw; (void)ch;
    s->grid_x = cx + 8;
    s->grid_y = cy + 8;

    switch (m->type) {
        case WM_EVT_PAINT: mz_draw(w, s); return 0;
        case WM_EVT_KEY: {
            int dx = 0, dy = 0;
            if (m->ch == 'w' || m->ch == 'W') dy = -1;
            else if (m->ch == 's' || m->ch == 'S') dy = 1;
            else if (m->ch == 'a' || m->ch == 'A') dx = -1;
            else if (m->ch == 'd' || m->ch == 'D') dx = 1;
            else if (m->ch == 'n' || m->ch == 'N') {
                mz_new(s); wm_invalidate(w); return 0;
            }
            int nx = s->px + dx, ny = s->py + dy;
            if (nx >= 0 && ny >= 0 && nx < MZ_W && ny < MZ_H && !s->cells[ny][nx]) {
                s->px = nx; s->py = ny;
                if (s->px == s->gx && s->py == s->gy) s->won = 1;
                wm_invalidate(w);
            }
            return 0;
        }
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void maze_launch(void) {
    mz_state_t *s = (mz_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    s->rng = (uint32_t)pit_ticks() ^ 0xFEEDFACE;
    mz_new(s);
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = MZ_W * CL + 24;
    int h = MZ_H * CL + 50 + WM_TITLE_H;
    if (h > H - WM_TASKBAR_H - 40) h = H - WM_TASKBAR_H - 40;
    if (!wm_create("Maze", (W - w) / 2, (H - h) / 2 - 20,
                   w, h, COL_LIGHT_GRAY, mz_event, s)) { kfree(s); return; }
}
