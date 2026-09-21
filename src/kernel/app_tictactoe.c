// SmolOS — Tic-Tac-Toe vs CPU.

#include "kernel.h"
#include "wm.h"

typedef struct {
    int8_t  board[9];   // 0 empty, 1 X (player), 2 O (cpu)
    int     turn;       // 1 or 2
    int     winner;     // 0 ongoing, 1 X, 2 O, 3 draw
    int     score_x;
    int     score_o;
    int     bx, by;     // board origin, recomputed per event
} t3_state_t;

static int t3_check(t3_state_t *s) {
    static const int lines[8][3] = {
        {0,1,2},{3,4,5},{6,7,8},
        {0,3,6},{1,4,7},{2,5,8},
        {0,4,8},{2,4,6},
    };
    for (int i = 0; i < 8; i++) {
        int a = s->board[lines[i][0]], b = s->board[lines[i][1]], c = s->board[lines[i][2]];
        if (a && a == b && b == c) return a;
    }
    int full = 1;
    for (int i = 0; i < 9; i++) if (!s->board[i]) full = 0;
    return full ? 3 : 0;
}

static int t3_minimax(t3_state_t *s, int depth, int player) {
    int w = t3_check(s);
    if (w == 2) return 10 - depth;
    if (w == 1) return depth - 10;
    if (w == 3) return 0;

    int best = (player == 2) ? -100 : 100;
    for (int i = 0; i < 9; i++) {
        if (s->board[i]) continue;
        s->board[i] = (int8_t)player;
        int v = t3_minimax(s, depth + 1, 3 - player);
        s->board[i] = 0;
        if (player == 2) { if (v > best) best = v; }
        else             { if (v < best) best = v; }
    }
    return best;
}

static int t3_best_move(t3_state_t *s) {
    int best = -100, bi = -1;
    for (int i = 0; i < 9; i++) {
        if (s->board[i]) continue;
        s->board[i] = 2;
        int v = t3_minimax(s, 0, 1);
        s->board[i] = 0;
        if (v > best) { best = v; bi = i; }
    }
    return bi;
}

static void t3_new(t3_state_t *s) {
    for (int i = 0; i < 9; i++) s->board[i] = 0;
    s->turn = 1;
    s->winner = 0;
}

#define T3CELL 80

// Board origin for the current window geometry. Paint and hit test both
// go through this so two instances can't confuse each other.
static void t3_layout(window_t *w, t3_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    (void)ch;
    s->bx = cx + (cw - 3 * T3CELL) / 2;
    s->by = cy + 12;
}

static void t3_draw(window_t *w, t3_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
    wm_draw_panel_sunken(s->bx - 2, s->by - 2, 3 * T3CELL + 4, 3 * T3CELL + 4);
    gfx_fill(s->bx, s->by, 3 * T3CELL, 3 * T3CELL, COL_WHITE);
    for (int i = 1; i < 3; i++) {
        gfx_vline(s->bx + i * T3CELL, s->by, 3 * T3CELL, COL_BLACK);
        gfx_hline(s->bx, s->by + i * T3CELL, 3 * T3CELL, COL_BLACK);
    }
    for (int i = 0; i < 9; i++) {
        int xx = s->bx + (i % 3) * T3CELL;
        int yy = s->by + (i / 3) * T3CELL;
        if (s->board[i] == 1) {
            gfx_text(xx + T3CELL / 2 - 14, yy + T3CELL / 2 - 14, "X", COL_BLUE, COL_WHITE, 4);
        } else if (s->board[i] == 2) {
            gfx_text(xx + T3CELL / 2 - 14, yy + T3CELL / 2 - 14, "O", COL_RED, COL_WHITE, 4);
        }
    }
    char buf[40];
    ksnprintf(buf, sizeof(buf), "You (X): %d   CPU (O): %d", s->score_x, s->score_o);
    gfx_text(cx + 16, cy + ch - 32, buf, COL_BLACK, COL_LIGHT_GRAY, 1);
    if (s->winner) {
        const char *msg = (s->winner == 1) ? "You win!" :
                          (s->winner == 2) ? "CPU wins" : "Draw";
        gfx_fill(cx + cw / 2 - 60, cy + ch - 18, 120, 14, COL_YELLOW);
        gfx_text(cx + cw / 2 - 30, cy + ch - 16, msg, COL_BLACK, COL_YELLOW, 1);
    }
}

static int t3_event(window_t *w, wm_msg_t *m) {
    t3_state_t *s = (t3_state_t *)w->user;
    t3_layout(w, s);
    switch (m->type) {
        case WM_EVT_PAINT: t3_draw(w, s); return 0;
        case WM_EVT_MOUSE_DOWN: {
            if (s->winner) { t3_new(s); wm_invalidate(w); return 0; }
            if (s->turn != 1) return 0;
            int ox = m->x - s->bx, oy = m->y - s->by;
            if (ox < 0 || oy < 0) return 0;      // margin left of / above board
            int gx = ox / T3CELL, gy = oy / T3CELL;
            if (gx >= 3 || gy >= 3) return 0;
            int i = gy * 3 + gx;
            if (s->board[i]) return 0;
            s->board[i] = 1;
            s->turn = 2;
            int w2 = t3_check(s);
            if (w2) {
                s->winner = w2;
                if (w2 == 1) s->score_x++;
                if (w2 == 2) s->score_o++;
                wm_invalidate(w);
                return 0;
            }
            // CPU
            int bi = t3_best_move(s);
            if (bi >= 0) s->board[bi] = 2;
            int w3 = t3_check(s);
            if (w3) {
                s->winner = w3;
                if (w3 == 1) s->score_x++;
                if (w3 == 2) s->score_o++;
            }
            s->turn = 1;
            wm_invalidate(w);
            return 0;
        }
        case WM_EVT_KEY:
            if (m->ch == 'n' || m->ch == 'N') { t3_new(s); wm_invalidate(w); }
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void tictactoe_launch(void) {
    t3_state_t *s = (t3_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    t3_new(s);
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("Tic-Tac-Toe", (W - 280) / 2, (H - 320) / 2,
                   280, 320, COL_LIGHT_GRAY, t3_event, s)) { kfree(s); return; }
}
