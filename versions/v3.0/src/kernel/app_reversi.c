// SmolOS — Reversi (Othello). Player vs lazy AI.

#include "kernel.h"
#include "wm.h"

#define BD 8
#define CELL 44

typedef struct {
    int8_t  board[BD][BD];   // 0 empty, 1 black (you), 2 white (cpu)
    int     turn;            // 1 or 2
    int     cpu_thinking;
    int     game_over;
    int     bx, by;          // board origin, recomputed per event
} rv_state_t;

static const int dxs[8] = {-1,-1,-1, 0, 0, 1, 1, 1};
static const int dys[8] = {-1, 0, 1,-1, 1,-1, 0, 1};

static int rv_count_flips(rv_state_t *s, int x, int y, int p, int do_flip) {
    if (s->board[y][x] != 0) return 0;
    int total = 0;
    for (int d = 0; d < 8; d++) {
        int nx = x + dxs[d], ny = y + dys[d];
        int found = 0;
        while (nx >= 0 && ny >= 0 && nx < BD && ny < BD &&
               s->board[ny][nx] == 3 - p) {
            nx += dxs[d]; ny += dys[d]; found++;
        }
        if (!found) continue;
        if (nx < 0 || ny < 0 || nx >= BD || ny >= BD || s->board[ny][nx] != p) continue;
        total += found;
        if (do_flip) {
            int fx = x + dxs[d], fy = y + dys[d];
            for (int k = 0; k < found; k++) {
                s->board[fy][fx] = (int8_t)p;
                fx += dxs[d]; fy += dys[d];
            }
        }
    }
    if (do_flip && total > 0) s->board[y][x] = (int8_t)p;
    return total;
}

static int rv_has_move(rv_state_t *s, int p) {
    for (int y = 0; y < BD; y++)
        for (int x = 0; x < BD; x++)
            if (s->board[y][x] == 0 && rv_count_flips(s, x, y, p, 0) > 0) return 1;
    return 0;
}

static void rv_new(rv_state_t *s) {
    for (int y = 0; y < BD; y++)
        for (int x = 0; x < BD; x++) s->board[y][x] = 0;
    s->board[3][3] = 2; s->board[4][4] = 2;
    s->board[3][4] = 1; s->board[4][3] = 1;
    s->turn = 1;
    s->game_over = 0;
}

static void rv_cpu_move(rv_state_t *s) {
    int best = -1, bx = -1, by = -1;
    for (int y = 0; y < BD; y++)
        for (int x = 0; x < BD; x++) {
            int n = rv_count_flips(s, x, y, 2, 0);
            // small bonus for corners
            int bonus = 0;
            if ((x == 0 || x == 7) && (y == 0 || y == 7)) bonus = 50;
            int score = n + bonus;
            if (n > 0 && score > best) { best = score; bx = x; by = y; }
        }
    if (bx < 0) return;
    rv_count_flips(s, bx, by, 2, 1);
}

// Board origin for the current window geometry. Paint and hit test both
// go through this so two instances can't confuse each other.
static void rv_layout(window_t *w, rv_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    (void)ch;
    s->bx = cx + (cw - BD * CELL) / 2;
    s->by = cy + 12;
}

static void rv_draw(window_t *w, rv_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
    wm_draw_panel_sunken(s->bx - 4, s->by - 4, BD * CELL + 8, BD * CELL + 8);
    gfx_fill(s->bx, s->by, BD * CELL, BD * CELL, 0x008000);

    for (int y = 0; y <= BD; y++) gfx_hline(s->bx, s->by + y * CELL, BD * CELL, COL_BLACK);
    for (int x = 0; x <= BD; x++) gfx_vline(s->bx + x * CELL, s->by, BD * CELL, COL_BLACK);

    int cnt_b = 0, cnt_w = 0;
    for (int y = 0; y < BD; y++)
        for (int x = 0; x < BD; x++) {
            int v = s->board[y][x];
            if (!v) continue;
            int sx = s->bx + x * CELL + CELL / 2;
            int sy = s->by + y * CELL + CELL / 2;
            color_t c = (v == 1) ? COL_BLACK : COL_WHITE;
            for (int j = -CELL / 2 + 4; j <= CELL / 2 - 4; j++)
                for (int i = -CELL / 2 + 4; i <= CELL / 2 - 4; i++)
                    if (i * i + j * j <= (CELL / 2 - 4) * (CELL / 2 - 4))
                        gfx_put_px(sx + i, sy + j, c);
            if (v == 1) cnt_b++; else cnt_w++;
        }

    char buf[40];
    ksnprintf(buf, sizeof(buf), "Black (you): %d   White (CPU): %d", cnt_b, cnt_w);
    gfx_text(cx + 16, cy + ch - 18, buf, COL_BLACK, COL_LIGHT_GRAY, 1);
}

static int rv_event(window_t *w, wm_msg_t *m) {
    rv_state_t *s = (rv_state_t *)w->user;
    rv_layout(w, s);
    switch (m->type) {
        case WM_EVT_PAINT: rv_draw(w, s); return 0;
        case WM_EVT_MOUSE_DOWN: {
            if (s->turn != 1 || s->game_over) return 0;
            int ox = m->x - s->bx, oy = m->y - s->by;
            if (ox < 0 || oy < 0) return 0;      // margin left of / above board
            int gx = ox / CELL, gy = oy / CELL;
            if (gx >= BD || gy >= BD) return 0;
            if (rv_count_flips(s, gx, gy, 1, 0) <= 0) return 0;
            rv_count_flips(s, gx, gy, 1, 1);
            s->turn = 2;
            wm_invalidate(w);
            return 0;
        }
        case WM_EVT_TIMER:
            if (s->turn == 2 && !s->game_over) {
                if (rv_has_move(s, 2)) rv_cpu_move(s);
                s->turn = 1;
                if (!rv_has_move(s, 1) && !rv_has_move(s, 2)) s->game_over = 1;
                wm_invalidate(w);
            }
            return 0;
        case WM_EVT_KEY:
            if (m->ch == 'n' || m->ch == 'N') { rv_new(s); wm_invalidate(w); }
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void reversi_launch(void) {
    rv_state_t *s = (rv_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    rv_new(s);
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = BD * CELL + 28;
    int h = BD * CELL + 56 + WM_TITLE_H;
    if (!wm_create("Reversi", (W - w) / 2, (H - h) / 2 - 30,
                   w, h, COL_LIGHT_GRAY, rv_event, s)) { kfree(s); return; }
}
