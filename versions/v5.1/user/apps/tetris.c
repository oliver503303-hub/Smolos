// SmolOS — Tetris.

#include "kernel.h"
#include "wm.h"

#define BW 10
#define BH 20
#define BLOCK 22

typedef struct {
    int      board[BH][BW];   // 0 empty, else color index
    int      piece[4][4];     // current piece grid
    int      px, py;          // position
    int      type;
    int      next_type;
    int      score;
    int      lines;
    int      level;
    int      paused;
    int      gameover;
    uint64_t fall_tick;
    uint32_t rng;
} tt_state_t;

static const color_t piece_colors[8] = {
    0x000000, 0x00FFFF, 0xFFFF00, 0x800080,
    0x00FF00, 0xFF0000, 0x0000FF, 0xFFA500,
};

// I, O, T, S, Z, J, L (encoded as 4x4)
static const int pieces[7][4][4] = {
    { {0,0,0,0},{1,1,1,1},{0,0,0,0},{0,0,0,0} }, // I
    { {0,2,2,0},{0,2,2,0},{0,0,0,0},{0,0,0,0} }, // O
    { {0,3,0,0},{3,3,3,0},{0,0,0,0},{0,0,0,0} }, // T
    { {0,4,4,0},{4,4,0,0},{0,0,0,0},{0,0,0,0} }, // S
    { {5,5,0,0},{0,5,5,0},{0,0,0,0},{0,0,0,0} }, // Z
    { {6,0,0,0},{6,6,6,0},{0,0,0,0},{0,0,0,0} }, // J
    { {0,0,7,0},{7,7,7,0},{0,0,0,0},{0,0,0,0} }, // L
};

static uint32_t tt_rand(tt_state_t *s) { s->rng = s->rng * 1664525 + 1013904223; return s->rng >> 16; }

static void tt_load(tt_state_t *s, int t) {
    s->type = t;
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++)
            s->piece[j][i] = pieces[t][j][i];
    s->px = BW / 2 - 2;
    s->py = 0;
}

static int tt_collide(tt_state_t *s, int dx, int dy, int piece[4][4]) {
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++) {
            if (!piece[j][i]) continue;
            int nx = s->px + i + dx;
            int ny = s->py + j + dy;
            if (nx < 0 || nx >= BW || ny >= BH) return 1;
            if (ny >= 0 && s->board[ny][nx]) return 1;
        }
    return 0;
}

static void tt_lock(tt_state_t *s) {
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++)
            if (s->piece[j][i]) {
                int x = s->px + i, y = s->py + j;
                if (x >= 0 && y >= 0 && x < BW && y < BH)
                    s->board[y][x] = s->piece[j][i];
            }
    // clear lines
    int cleared = 0;
    for (int y = BH - 1; y >= 0; y--) {
        int full = 1;
        for (int x = 0; x < BW; x++) if (!s->board[y][x]) { full = 0; break; }
        if (full) {
            cleared++;
            for (int yy = y; yy > 0; yy--)
                for (int x = 0; x < BW; x++) s->board[yy][x] = s->board[yy - 1][x];
            for (int x = 0; x < BW; x++) s->board[0][x] = 0;
            y++;
        }
    }
    static const int line_score[5] = {0, 40, 100, 300, 1200};
    s->score += line_score[cleared] * (s->level + 1);
    s->lines += cleared;
    if (s->lines / 10 + 1 > s->level + 1) s->level++;
    tt_load(s, s->next_type);
    s->next_type = tt_rand(s) % 7;
    if (tt_collide(s, 0, 0, s->piece)) s->gameover = 1;
}

static void tt_rotate(tt_state_t *s) {
    int r[4][4] = {{0}};
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++)
            r[i][3 - j] = s->piece[j][i];
    int saved[4][4];
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++) { saved[j][i] = s->piece[j][i]; s->piece[j][i] = r[j][i]; }
    if (tt_collide(s, 0, 0, s->piece)) {
        for (int j = 0; j < 4; j++)
            for (int i = 0; i < 4; i++) s->piece[j][i] = saved[j][i];
    }
}

static void tt_step(tt_state_t *s) {
    if (s->gameover || s->paused) return;
    if (!tt_collide(s, 0, 1, s->piece)) s->py++;
    else tt_lock(s);
}

static int g_board_x, g_board_y;

static void tt_draw(window_t *w, tt_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);

    g_board_x = cx + 12;
    g_board_y = cy + 12;
    int board_w = BW * BLOCK, board_h = BH * BLOCK;
    wm_draw_panel_sunken(g_board_x - 4, g_board_y - 4, board_w + 8, board_h + 8);
    gfx_fill(g_board_x, g_board_y, board_w, board_h, COL_BLACK);

    for (int y = 0; y < BH; y++)
        for (int x = 0; x < BW; x++) {
            int v = s->board[y][x];
            if (!v) continue;
            int sx = g_board_x + x * BLOCK;
            int sy = g_board_y + y * BLOCK;
            gfx_fill(sx, sy, BLOCK - 1, BLOCK - 1, piece_colors[v]);
            gfx_rect(sx, sy, BLOCK - 1, BLOCK - 1, COL_BLACK);
        }
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++) {
            int v = s->piece[j][i];
            if (!v) continue;
            int x = s->px + i, y = s->py + j;
            if (x < 0 || y < 0 || x >= BW || y >= BH) continue;
            int sx = g_board_x + x * BLOCK;
            int sy = g_board_y + y * BLOCK;
            gfx_fill(sx, sy, BLOCK - 1, BLOCK - 1, piece_colors[v]);
            gfx_rect(sx, sy, BLOCK - 1, BLOCK - 1, COL_BLACK);
        }

    // side panel
    int px = g_board_x + board_w + 16;
    char buf[40];
    ksnprintf(buf, sizeof(buf), "Score: %d", s->score);
    gfx_text(px, cy + 24, buf, COL_BLACK, COL_LIGHT_GRAY, 2);
    ksnprintf(buf, sizeof(buf), "Lines: %d", s->lines);
    gfx_text(px, cy + 56, buf, COL_BLACK, COL_LIGHT_GRAY, 1);
    ksnprintf(buf, sizeof(buf), "Level: %d", s->level);
    gfx_text(px, cy + 72, buf, COL_BLACK, COL_LIGHT_GRAY, 1);

    gfx_text(px, cy + 100, "Next:", COL_BLACK, COL_LIGHT_GRAY, 1);
    int qx = px, qy = cy + 116;
    wm_draw_panel_sunken(qx, qy, 4 * BLOCK + 4, 4 * BLOCK + 4);
    gfx_fill(qx + 2, qy + 2, 4 * BLOCK, 4 * BLOCK, COL_BLACK);
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++) {
            int v = pieces[s->next_type][j][i];
            if (!v) continue;
            gfx_fill(qx + 2 + i * BLOCK, qy + 2 + j * BLOCK, BLOCK - 1, BLOCK - 1,
                     piece_colors[v]);
            gfx_rect(qx + 2 + i * BLOCK, qy + 2 + j * BLOCK, BLOCK - 1, BLOCK - 1,
                     COL_BLACK);
        }

    gfx_text(px, cy + 240,
             "Move: arrows/asd\n"
             "Rotate: w/up\n"
             "Drop: space\n"
             "Pause: p\n"
             "New: n",
             COL_BLACK, COL_LIGHT_GRAY, 1);
    if (s->gameover) {
        gfx_fill(px, cy + 320, 200, 30, COL_RED);
        gfx_text(px + 30, cy + 328, "GAME OVER", COL_WHITE, COL_RED, 2);
    } else if (s->paused) {
        gfx_fill(px, cy + 320, 200, 30, COL_YELLOW);
        gfx_text(px + 50, cy + 328, "PAUSED", COL_BLACK, COL_YELLOW, 2);
    }
}

static int tt_event(window_t *w, wm_msg_t *m) {
    tt_state_t *s = (tt_state_t *)w->user;
    switch (m->type) {
        case WM_EVT_PAINT: tt_draw(w, s); return 0;
        case WM_EVT_TIMER: {
            uint64_t now = pit_ticks();
            int iv = 50 - 4 * s->level;
            if (iv < 5) iv = 5;
            uint64_t drop_interval = (uint64_t)iv;
            if (now - s->fall_tick >= drop_interval) {
                s->fall_tick = now;
                tt_step(s);
                wm_invalidate(w);
            }
            return 0;
        }
        case WM_EVT_KEY: {
            if (s->gameover && (m->ch == 'n' || m->ch == 'N')) {
                for (int y = 0; y < BH; y++)
                    for (int x = 0; x < BW; x++) s->board[y][x] = 0;
                s->score = s->lines = s->level = 0;
                s->gameover = 0;
                s->paused   = 0;
                tt_load(s, tt_rand(s) % 7);
                s->next_type = tt_rand(s) % 7;
            } else if (m->ch == 'a' || m->ch == 'A') {
                if (!tt_collide(s, -1, 0, s->piece)) s->px--;
            } else if (m->ch == 'd' || m->ch == 'D') {
                if (!tt_collide(s, 1, 0, s->piece)) s->px++;
            } else if (m->ch == 's' || m->ch == 'S') {
                if (!tt_collide(s, 0, 1, s->piece)) s->py++;
            } else if (m->ch == 'w' || m->ch == 'W') {
                tt_rotate(s);
            } else if (m->ch == ' ') {
                while (!tt_collide(s, 0, 1, s->piece)) s->py++;
                tt_lock(s);
            } else if (m->ch == 'p' || m->ch == 'P') {
                s->paused = !s->paused;
            }
            wm_invalidate(w);
            return 0;
        }
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void tetris_launch(void) {
    tt_state_t *s = (tt_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    s->rng = (uint32_t)pit_ticks() ^ 0x12345;
    s->next_type = tt_rand(s) % 7;
    tt_load(s, tt_rand(s) % 7);
    s->fall_tick = pit_ticks();
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = BW * BLOCK + 250;
    int h = BH * BLOCK + 50 + WM_TITLE_H;
    if (h > H - WM_TASKBAR_H - 40) h = H - WM_TASKBAR_H - 40;
    if (!wm_create("Tetris", (W - w) / 2, (H - h) / 2 - 30,
                   w, h, COL_LIGHT_GRAY, tt_event, s)) { kfree(s); return; }
}
