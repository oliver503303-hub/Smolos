// SmolOS — Minesweeper. 16x16 grid, 40 mines (intermediate).
// Left click reveals; right click flags. First click never blows up.

#include "kernel.h"
#include "wm.h"

#define MS_COLS  16
#define MS_ROWS  16
#define MS_MINES 40
#define CELL     22
#define HEADER   54

typedef struct {
    uint8_t mine;
    uint8_t open;
    uint8_t flag;
    uint8_t neigh;
} ms_cell_t;

// Worst case: every cell pushes its 8 neighbours once, plus the seed.
#define MS_FLOOD_CAP (MS_ROWS * MS_COLS * 8 + 1)

typedef struct { int8_t x, y; } ms_pt_t;

typedef struct {
    ms_cell_t cells[MS_ROWS][MS_COLS];
    ms_pt_t   stack[MS_FLOOD_CAP];   // explicit flood stack (no recursion)
    int       sp;
    int       grid_x, grid_y;        // screen origin of the grid
    int       mines_left;
    int       opened;
    int       state;        // 0 playing, 1 won, 2 lost
    uint64_t  start_tick;
    uint64_t  end_tick;
    int       first_click;
    uint32_t  rng;
} ms_state_t;

static uint32_t ms_rand(ms_state_t *s) {
    s->rng = s->rng * 1103515245 + 12345;
    return s->rng >> 16;
}

static void ms_count(ms_state_t *s) {
    for (int y = 0; y < MS_ROWS; y++) {
        for (int x = 0; x < MS_COLS; x++) {
            int n = 0;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    if (!dx && !dy) continue;
                    int nx = x + dx, ny = y + dy;
                    if (nx < 0 || ny < 0 || nx >= MS_COLS || ny >= MS_ROWS) continue;
                    if (s->cells[ny][nx].mine) n++;
                }
            s->cells[y][x].neigh = (uint8_t)n;
        }
    }
}

static void ms_lay_mines(ms_state_t *s, int avoid_x, int avoid_y) {
    int placed = 0;
    while (placed < MS_MINES) {
        int x = ms_rand(s) % MS_COLS;
        int y = ms_rand(s) % MS_ROWS;
        if (x == avoid_x && y == avoid_y) continue;
        if (s->cells[y][x].mine) continue;
        s->cells[y][x].mine = 1;
        placed++;
    }
    ms_count(s);
}

static void ms_new(ms_state_t *s) {
    for (int y = 0; y < MS_ROWS; y++)
        for (int x = 0; x < MS_COLS; x++) {
            s->cells[y][x].mine = 0;
            s->cells[y][x].open = 0;
            s->cells[y][x].flag = 0;
            s->cells[y][x].neigh = 0;
        }
    s->mines_left  = MS_MINES;
    s->opened      = 0;
    s->state       = 0;
    s->first_click = 1;
    s->start_tick  = pit_ticks();
    s->end_tick    = 0;
    s->rng         = (uint32_t)pit_ticks() ^ 0xDEADBEEF;
}

// Iterative 8-way flood fill; the worklist lives in the (heap) state so
// a big empty region can't recurse the 32 KiB task stack away.
static void ms_flood(ms_state_t *s, int x, int y) {
    s->sp = 0;
    s->stack[s->sp].x = (int8_t)x;
    s->stack[s->sp].y = (int8_t)y;
    s->sp++;
    while (s->sp > 0) {
        s->sp--;
        int px = s->stack[s->sp].x, py = s->stack[s->sp].y;
        if (px < 0 || py < 0 || px >= MS_COLS || py >= MS_ROWS) continue;
        ms_cell_t *c = &s->cells[py][px];
        if (c->open || c->flag || c->mine) continue;
        c->open = 1; s->opened++;
        if (c->neigh) continue;
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++) {
                if (!dx && !dy) continue;
                if (s->sp >= MS_FLOOD_CAP) continue;
                s->stack[s->sp].x = (int8_t)(px + dx);
                s->stack[s->sp].y = (int8_t)(py + dy);
                s->sp++;
            }
    }
}

static void ms_open(ms_state_t *s, int x, int y) {
    if (s->state) return;
    if (x < 0 || y < 0 || x >= MS_COLS || y >= MS_ROWS) return;
    ms_cell_t *c = &s->cells[y][x];
    if (c->open || c->flag) return;
    if (s->first_click) {
        ms_lay_mines(s, x, y);
        s->first_click = 0;
    }
    if (c->mine) {
        c->open = 1;
        s->state = 2;
        s->end_tick = pit_ticks();
        return;
    }
    if (c->neigh) {
        c->open = 1;
        s->opened++;
    } else {
        ms_flood(s, x, y);
    }
    if (s->opened == MS_ROWS * MS_COLS - MS_MINES) {
        s->state = 1;
        s->end_tick = pit_ticks();
    }
}

static void ms_flag(ms_state_t *s, int x, int y) {
    if (s->state) return;
    ms_cell_t *c = &s->cells[y][x];
    if (c->open) return;
    if (c->flag) { c->flag = 0; s->mines_left++; }
    else         { c->flag = 1; s->mines_left--; }
}

static color_t neigh_color(int n) {
    static const color_t cols[9] = {
        COL_LIGHT_GRAY,
        COL_BLUE, COL_GREEN, COL_RED, 0x000080,
        0x800000, 0x008080, COL_BLACK, COL_GRAY,
    };
    if (n < 0 || n > 8) return COL_BLACK;
    return cols[n];
}

static void ms_draw_cell(ms_state_t *s, int x, int y) {
    int sx = s->grid_x + x * CELL;
    int sy = s->grid_y + y * CELL;
    ms_cell_t *c = &s->cells[y][x];
    if (c->open) {
        gfx_fill(sx, sy, CELL, CELL, COL_LIGHT_GRAY);
        gfx_hline(sx, sy, CELL, COL_GRAY);
        gfx_vline(sx, sy, CELL, COL_GRAY);
        gfx_hline(sx, sy + CELL - 1, CELL, COL_LIGHT_GRAY);
        gfx_vline(sx + CELL - 1, sy, CELL, COL_LIGHT_GRAY);
        if (c->mine) {
            gfx_fill(sx + 4, sy + 4, CELL - 8, CELL - 8, COL_RED);
            gfx_text(sx + 7, sy + 6, "*", COL_BLACK, COL_RED, 2);
        } else if (c->neigh) {
            char buf[2] = { '0' + c->neigh, 0 };
            gfx_text(sx + 7, sy + 6, buf, neigh_color(c->neigh), COL_LIGHT_GRAY, 2);
        }
    } else {
        wm_draw_panel_raised(sx, sy, CELL, CELL);
        if (c->flag) {
            gfx_fill(sx + 6, sy + 6, CELL - 12, CELL - 12, COL_RED);
            gfx_vline(sx + CELL/2, sy + 4, CELL - 8, COL_BLACK);
        }
        if (s->state == 2 && c->mine) {
            gfx_fill(sx + 4, sy + 4, CELL - 8, CELL - 8, COL_BLACK);
        }
    }
}

static void ms_draw(window_t *w, ms_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    (void)ch;

    // header
    wm_draw_panel_sunken(cx + 8, cy + 8, cw - 16, HEADER - 16);
    char buf[40];
    ksnprintf(buf, sizeof(buf), "Mines: %d", s->mines_left);
    gfx_text(cx + 16, cy + 18, buf, COL_RED, COL_LIGHT_GRAY, 2);

    int elapsed = (int)((s->end_tick ? s->end_tick : pit_ticks()) - s->start_tick) / 100;
    if (s->first_click) elapsed = 0;
    ksnprintf(buf, sizeof(buf), "Time: %d", elapsed);
    gfx_text(cx + cw - 120, cy + 18, buf, COL_RED, COL_LIGHT_GRAY, 2);

    // smiley face button (new game)
    int fx = cx + cw / 2 - 14, fy = cy + 14;
    wm_draw_panel_raised(fx, fy, 28, 28);
    gfx_fill(fx + 4, fy + 4, 20, 20, COL_YELLOW);
    if (s->state == 2)      gfx_text(fx + 8, fy + 9, "x_x", COL_BLACK, COL_YELLOW, 1);
    else if (s->state == 1) gfx_text(fx + 8, fy + 9, "B-)", COL_BLACK, COL_YELLOW, 1);
    else                    gfx_text(fx + 8, fy + 9, ":-)", COL_BLACK, COL_YELLOW, 1);

    // grid
    wm_draw_panel_sunken(s->grid_x - 4, s->grid_y - 4,
                         MS_COLS * CELL + 8, MS_ROWS * CELL + 8);
    for (int y = 0; y < MS_ROWS; y++)
        for (int x = 0; x < MS_COLS; x++) ms_draw_cell(s, x, y);
}

static int ms_event(window_t *w, wm_msg_t *m) {
    ms_state_t *s = (ms_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    (void)ch;
    s->grid_x = cx + 8;
    s->grid_y = cy + HEADER;

    switch (m->type) {
        case WM_EVT_PAINT: ms_draw(w, s); return 0;
        case WM_EVT_TIMER:
            if (!s->state && !s->first_click) wm_invalidate(w);
            return 0;
        case WM_EVT_MOUSE_DOWN: {
            int fx = cx + cw / 2 - 14, fy = cy + 14;
            if (m->x >= fx && m->x < fx + 28 && m->y >= fy && m->y < fy + 28) {
                ms_new(s);
                wm_invalidate(w);
                return 0;
            }
            int ox = m->x - s->grid_x, oy = m->y - s->grid_y;
            if (ox < 0 || oy < 0) return 0;
            int gx = ox / CELL, gy = oy / CELL;
            if (gx >= MS_COLS || gy >= MS_ROWS) return 0;
            if (m->button == 2) ms_flag(s, gx, gy);
            else                ms_open(s, gx, gy);
            wm_invalidate(w);
            return 0;
        }
        case WM_EVT_KEY:
            if (m->ch == 'n' || m->ch == 'N' || m->ch == KEY_ENTER) {
                ms_new(s);
                wm_invalidate(w);
            }
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void minesweeper_launch(void) {
    ms_state_t *s = (ms_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    ms_new(s);
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = MS_COLS * CELL + 32;
    int h = MS_ROWS * CELL + HEADER + 24 + WM_TITLE_H + 6;
    if (!wm_create("Minesweeper", (W - w) / 2, (H - h) / 2 - 30,
                   w, h, COL_LIGHT_GRAY, ms_event, s)) { kfree(s); return; }
}
