// SmolOS — Breakout / Brick-out.

#include "kernel.h"
#include "wm.h"

#define BO_W      560
#define BO_H      400
#define BR_COLS   12
#define BR_ROWS   6
#define BR_W      ((BO_W - 40) / BR_COLS)
#define BR_H      18
#define PAD_W     80
#define PAD_H     12
#define BALL      8

typedef struct {
    int8_t bricks[BR_ROWS][BR_COLS];
    int    pad_x;
    int    bx, by;
    int    vx, vy;
    int    score;
    int    lives;
    int    paused;
    int    won;
    int    lost;
} bo_state_t;

static color_t row_color(int r) {
    static const color_t cols[6] = { COL_RED, 0xFF8000, COL_YELLOW, COL_GREEN, 0x00FFFF, COL_BLUE };
    return cols[r % 6];
}

static void bo_new(bo_state_t *s) {
    for (int r = 0; r < BR_ROWS; r++)
        for (int c = 0; c < BR_COLS; c++) s->bricks[r][c] = 1;
    s->pad_x = (BO_W - PAD_W) / 2;
    s->bx = BO_W / 2;
    s->by = BO_H - PAD_H - 30;
    s->vx = 3;
    s->vy = -3;
    s->score = 0;
    s->lives = 3;
    s->won = s->lost = 0;
}

static int g_field_x, g_field_y;

static void bo_step(bo_state_t *s) {
    if (s->paused || s->won || s->lost) return;
    s->bx += s->vx;
    s->by += s->vy;
    if (s->bx < 0) { s->bx = 0; s->vx = -s->vx; }
    if (s->bx + BALL > BO_W) { s->bx = BO_W - BALL; s->vx = -s->vx; }
    if (s->by < 0) { s->by = 0; s->vy = -s->vy; }

    // paddle
    if (s->by + BALL >= BO_H - PAD_H && s->bx + BALL > s->pad_x &&
        s->bx < s->pad_x + PAD_W && s->vy > 0) {
        s->vy = -s->vy;
        int hit = (s->bx + BALL / 2) - (s->pad_x + PAD_W / 2);
        s->vx = hit / 8;
        // Preserve direction when the ball lands almost dead-centre on
        // the paddle. The previous code always pushed the ball to the
        // right (vx = 1), which made it impossible to bounce a
        // centre-line hit back to the left half of the screen.
        if (s->vx == 0) s->vx = (hit < 0) ? -1 : 1;
    }
    if (s->by > BO_H) {
        s->lives--;
        if (s->lives <= 0) { s->lost = 1; return; }
        s->bx = BO_W / 2; s->by = BO_H - PAD_H - 30;
        s->vx = 3; s->vy = -3;
    }

    // bricks
    int bx = (s->bx - 20) / BR_W;
    int by = s->by / BR_H;
    if (bx >= 0 && bx < BR_COLS && by >= 0 && by < BR_ROWS && s->bricks[by][bx]) {
        s->bricks[by][bx] = 0;
        s->score += 10;
        s->vy = -s->vy;
    }

    int alive = 0;
    for (int r = 0; r < BR_ROWS; r++)
        for (int c = 0; c < BR_COLS; c++) if (s->bricks[r][c]) alive = 1;
    if (!alive) s->won = 1;
}

static void bo_draw(window_t *w, bo_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
    g_field_x = cx + (cw - BO_W) / 2;
    g_field_y = cy + 12;
    wm_draw_panel_sunken(g_field_x - 2, g_field_y - 2, BO_W + 4, BO_H + 4);
    gfx_fill(g_field_x, g_field_y, BO_W, BO_H, COL_BLACK);
    for (int r = 0; r < BR_ROWS; r++)
        for (int c = 0; c < BR_COLS; c++) {
            if (!s->bricks[r][c]) continue;
            int x = g_field_x + 20 + c * BR_W;
            int y = g_field_y + 8 + r * BR_H;
            gfx_fill(x, y, BR_W - 2, BR_H - 2, row_color(r));
            gfx_rect(x, y, BR_W - 2, BR_H - 2, COL_BLACK);
        }
    gfx_fill(g_field_x + s->pad_x, g_field_y + BO_H - PAD_H, PAD_W, PAD_H, COL_WHITE);
    gfx_fill(g_field_x + s->bx, g_field_y + s->by, BALL, BALL, COL_WHITE);
    char buf[40];
    ksnprintf(buf, sizeof(buf), "Score: %d   Lives: %d", s->score, s->lives);
    gfx_text(cx + 8, cy + ch - 16, buf, COL_BLACK, COL_LIGHT_GRAY, 1);
    if (s->won)  gfx_text(cx + cw / 2 - 30, cy + ch / 2 - 8, "YOU WIN", COL_GREEN, COL_BLACK, 3);
    if (s->lost) gfx_text(cx + cw / 2 - 50, cy + ch / 2 - 8, "GAME OVER", COL_RED, COL_BLACK, 3);
}

static int bo_event(window_t *w, wm_msg_t *m) {
    bo_state_t *s = (bo_state_t *)w->user;
    switch (m->type) {
        case WM_EVT_PAINT: bo_draw(w, s); return 0;
        case WM_EVT_TIMER: bo_step(s); wm_invalidate(w); return 0;
        case WM_EVT_KEY:
            if (m->ch == 'a' || m->ch == 'A') s->pad_x -= 30;
            else if (m->ch == 'd' || m->ch == 'D') s->pad_x += 30;
            else if (m->ch == 'p' || m->ch == 'P') s->paused = !s->paused;
            else if (m->ch == 'n' || m->ch == 'N') bo_new(s);
            if (s->pad_x < 0) s->pad_x = 0;
            if (s->pad_x + PAD_W > BO_W) s->pad_x = BO_W - PAD_W;
            wm_invalidate(w);
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void breakout_launch(void) {
    bo_state_t *s = (bo_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    bo_new(s);
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = BO_W + 24;
    int h = BO_H + 32 + WM_TITLE_H;
    wm_create("Breakout", (W - w) / 2, (H - h) / 2 - 30,
              w, h, COL_LIGHT_GRAY, bo_event, s);
}
