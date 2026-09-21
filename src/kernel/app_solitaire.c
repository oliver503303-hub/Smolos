// SmolOS — Solitaire (Klondike).
//
// Card encoding: 0..51, where rank = card / 4 (0=A, 1=2, ..., 12=K),
// suit = card % 4 (0=clubs, 1=diamonds, 2=hearts, 3=spades).

#include "kernel.h"
#include "wm.h"

#define CARD_W      62
#define CARD_H      88
#define CARD_GAP_Y  18

#define MAX_PILE    52

typedef struct {
    int8_t  cards[MAX_PILE];
    uint8_t face_up[MAX_PILE];
    int     count;
} pile_t;

typedef struct {
    pile_t  stock;
    pile_t  waste;
    pile_t  found[4];     // suits stacked here
    pile_t  tab[7];       // tableau columns
    uint32_t rng;

    // drag state
    int     dragging;
    int     drag_from_kind;   // 0 waste, 1 tab, 2 foundation
    int     drag_from_idx;    // pile index
    int     drag_card_count;
    int     drag_offset_x;
    int     drag_offset_y;
    int     drag_x, drag_y;
    int     won;

    int     lx, ly;           // layout origin, recomputed per event
} sol_state_t;

static const char *suit_str[] = { "C", "D", "H", "S" };
static const char *rank_str[] = { "A","2","3","4","5","6","7","8","9","10","J","Q","K" };

static int rank_of(int c)  { return c / 4; }
static int suit_of(int c)  { return c % 4; }
static int is_red(int c)   { int s = suit_of(c); return s == 1 || s == 2; }

static uint32_t sol_rand(sol_state_t *s) {
    s->rng = s->rng * 1103515245 + 12345;
    return s->rng >> 16;
}

static void pile_clear(pile_t *p) { p->count = 0; }
static void pile_push(pile_t *p, int8_t c, int up) {
    if (p->count < MAX_PILE) { p->cards[p->count] = c; p->face_up[p->count] = (uint8_t)up; p->count++; }
}
static int pile_pop(pile_t *p, int8_t *c, int *up) {
    if (p->count == 0) return 0;
    p->count--;
    *c = p->cards[p->count];
    *up = p->face_up[p->count];
    return 1;
}

static void sol_new(sol_state_t *s) {
    s->rng = (uint32_t)pit_ticks() ^ 0xCAFEBABE;
    int deck[52];
    for (int i = 0; i < 52; i++) deck[i] = i;
    // shuffle
    for (int i = 51; i > 0; i--) {
        int j = sol_rand(s) % (i + 1);
        int t = deck[i]; deck[i] = deck[j]; deck[j] = t;
    }
    pile_clear(&s->stock);
    pile_clear(&s->waste);
    for (int i = 0; i < 4; i++) pile_clear(&s->found[i]);
    for (int i = 0; i < 7; i++) pile_clear(&s->tab[i]);

    int idx = 0;
    for (int col = 0; col < 7; col++) {
        for (int row = 0; row <= col; row++) {
            int up = (row == col);
            pile_push(&s->tab[col], (int8_t)deck[idx++], up);
        }
    }
    while (idx < 52) pile_push(&s->stock, (int8_t)deck[idx++], 0);
    s->dragging = 0;
    s->won = 0;
}

// Layout origin for the current window geometry. Paint and hit tests
// both go through this so two instances can't confuse each other.
static void sol_layout(window_t *w, sol_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    (void)cw; (void)ch;
    s->lx = cx + 12;
    s->ly = cy + 12;
}

static void card_pos_stock(sol_state_t *s, int *x, int *y) { *x = s->lx;               *y = s->ly; }
static void card_pos_waste(sol_state_t *s, int *x, int *y) { *x = s->lx + CARD_W + 12; *y = s->ly; }
static void card_pos_foundation(sol_state_t *s, int idx, int *x, int *y) {
    *x = s->lx + (3 + idx) * (CARD_W + 12);
    *y = s->ly;
}
static void card_pos_tab(sol_state_t *s, int col, int row, int *x, int *y) {
    *x = s->lx + col * (CARD_W + 12);
    *y = s->ly + CARD_H + 16 + row * CARD_GAP_Y;
}

// The game is over once all 52 cards sit on the foundations.
static void sol_check_win(sol_state_t *s) {
    int total = 0;
    for (int i = 0; i < 4; i++) total += s->found[i].count;
    if (total == 52) s->won = 1;
}

static void draw_card(int x, int y, int card, int face_up) {
    if (!face_up) {
        wm_draw_panel_raised(x, y, CARD_W, CARD_H);
        gfx_fill(x + 4, y + 4, CARD_W - 8, CARD_H - 8, COL_BLUE);
        gfx_dotted_rect(x + 7, y + 7, CARD_W - 14, CARD_H - 14, COL_WHITE);
        return;
    }
    gfx_fill(x, y, CARD_W, CARD_H, COL_WHITE);
    gfx_rect(x, y, CARD_W, CARD_H, COL_BLACK);
    int r = rank_of(card);
    int s = suit_of(card);
    color_t fg = is_red(card) ? COL_RED : COL_BLACK;
    gfx_text(x + 4,             y + 4,             rank_str[r], fg, COL_WHITE, 1);
    gfx_text(x + 4,             y + 14,            suit_str[s], fg, COL_WHITE, 1);
    gfx_text(x + CARD_W - 12,   y + CARD_H - 16,   rank_str[r], fg, COL_WHITE, 1);
    // big symbol middle
    gfx_text(x + CARD_W/2 - 8, y + CARD_H/2 - 8, suit_str[s], fg, COL_WHITE, 2);
}

static void draw_empty_slot(int x, int y) {
    gfx_rect(x, y, CARD_W, CARD_H, COL_DARK_GRAY);
    gfx_dotted_rect(x + 2, y + 2, CARD_W - 4, CARD_H - 4, COL_DARK_GRAY);
}

static void sol_draw(window_t *w, sol_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    gfx_fill(cx, cy, cw, ch, 0x008000);

    int x, y;
    // stock
    card_pos_stock(s, &x, &y);
    if (s->stock.count > 0) draw_card(x, y, 0, 0);
    else                    draw_empty_slot(x, y);
    // waste
    card_pos_waste(s, &x, &y);
    if (s->waste.count > 0) draw_card(x, y, s->waste.cards[s->waste.count - 1], 1);
    else                    draw_empty_slot(x, y);
    // foundations
    for (int i = 0; i < 4; i++) {
        card_pos_foundation(s, i, &x, &y);
        if (s->found[i].count > 0)
            draw_card(x, y, s->found[i].cards[s->found[i].count - 1], 1);
        else {
            draw_empty_slot(x, y);
            gfx_text(x + CARD_W/2 - 4, y + CARD_H/2 - 4,
                     suit_str[i], COL_DARK_GRAY, 0x008000, 1);
        }
    }
    // tableau
    for (int c = 0; c < 7; c++) {
        pile_t *p = &s->tab[c];
        if (p->count == 0) {
            card_pos_tab(s, c, 0, &x, &y);
            draw_empty_slot(x, y);
            continue;
        }
        for (int r = 0; r < p->count; r++) {
            card_pos_tab(s, c, r, &x, &y);
            draw_card(x, y, p->cards[r], p->face_up[r]);
        }
    }

    // win banner
    if (s->won) {
        gfx_fill(cx + cw / 2 - 120, cy + ch / 2 - 30, 240, 60, COL_YELLOW);
        gfx_rect(cx + cw / 2 - 120, cy + ch / 2 - 30, 240, 60, COL_BLACK);
        gfx_text(cx + cw / 2 - 60, cy + ch / 2 - 4,
                 "You won!", COL_BLACK, COL_YELLOW, 2);
    }
}

static int can_place_on_foundation(int card, pile_t *f) {
    int r = rank_of(card), s = suit_of(card);
    if (f->count == 0) return r == 0; // ace
    int top = f->cards[f->count - 1];
    return suit_of(top) == s && rank_of(top) + 1 == r;
}

static int can_place_on_tab(int card, pile_t *t) {
    if (t->count == 0) return rank_of(card) == 12;     // king on empty
    int top = t->cards[t->count - 1];
    if (!t->face_up[t->count - 1]) return 0;
    return rank_of(top) - 1 == rank_of(card) && (is_red(top) != is_red(card));
}

// Return pile index 0..6 if (mx, my) is over a tab column.
static int hit_tab(int mx, int my, int *row, sol_state_t *s) {
    int tab_y0 = s->ly + CARD_H + 16;
    if (my < tab_y0) return -1;
    if (mx < s->lx) return -1;
    int col = (mx - s->lx) / (CARD_W + 12);
    if (col >= 7) return -1;
    int x0 = s->lx + col * (CARD_W + 12);
    if (mx < x0 || mx >= x0 + CARD_W) return -1;
    pile_t *p = &s->tab[col];
    if (p->count == 0) { *row = 0; return col; }
    for (int r = p->count - 1; r >= 0; r--) {
        int rx, ry;
        card_pos_tab(s, col, r, &rx, &ry);
        if (my >= ry && my < ry + CARD_H) { *row = r; return col; }
    }
    return -1;
}

static int sol_event(window_t *w, wm_msg_t *m) {
    sol_state_t *s = (sol_state_t *)w->user;
    sol_layout(w, s);

    switch (m->type) {
        case WM_EVT_PAINT: sol_draw(w, s); return 0;
        case WM_EVT_MOUSE_DOWN: {
            int mx = m->x, my = m->y;
            int x, y;
            // stock click -> deal to waste
            card_pos_stock(s, &x, &y);
            if (mx >= x && mx < x + CARD_W && my >= y && my < y + CARD_H) {
                if (s->stock.count > 0) {
                    int8_t c; int up;
                    pile_pop(&s->stock, &c, &up);
                    pile_push(&s->waste, c, 1);
                } else {
                    // recycle
                    while (s->waste.count > 0) {
                        int8_t c; int up;
                        pile_pop(&s->waste, &c, &up);
                        pile_push(&s->stock, c, 0);
                    }
                }
                wm_invalidate(w);
                return 0;
            }
            // waste click -> auto-move to foundation if possible
            card_pos_waste(s, &x, &y);
            if (mx >= x && mx < x + CARD_W && my >= y && my < y + CARD_H && s->waste.count > 0) {
                int top = s->waste.cards[s->waste.count - 1];
                for (int i = 0; i < 4; i++) {
                    if (can_place_on_foundation(top, &s->found[i])) {
                        int8_t c; int up;
                        pile_pop(&s->waste, &c, &up);
                        pile_push(&s->found[i], c, 1);
                        sol_check_win(s);
                        wm_invalidate(w);
                        return 0;
                    }
                }
                // else move to first valid tab
                for (int t = 0; t < 7; t++) {
                    if (can_place_on_tab(top, &s->tab[t])) {
                        int8_t c; int up;
                        pile_pop(&s->waste, &c, &up);
                        pile_push(&s->tab[t], c, 1);
                        sol_check_win(s);
                        wm_invalidate(w);
                        return 0;
                    }
                }
                return 0;
            }
            // tab click -> auto move to foundation
            int row;
            int col = hit_tab(mx, my, &row, s);
            if (col >= 0) {
                pile_t *p = &s->tab[col];
                if (p->count > 0) {
                    int top_idx = p->count - 1;
                    if (!p->face_up[top_idx]) {
                        p->face_up[top_idx] = 1;
                        wm_invalidate(w);
                        return 0;
                    }
                    int top = p->cards[top_idx];
                    for (int i = 0; i < 4; i++) {
                        if (can_place_on_foundation(top, &s->found[i])) {
                            p->count--;
                            pile_push(&s->found[i], top, 1);
                            // flip new top if needed
                            if (p->count > 0 && !p->face_up[p->count - 1])
                                p->face_up[p->count - 1] = 1;
                            sol_check_win(s);
                            wm_invalidate(w);
                            return 0;
                        }
                    }
                    // try moving the card (single only) to other tab
                    for (int t = 0; t < 7; t++) {
                        if (t == col) continue;
                        if (can_place_on_tab(top, &s->tab[t])) {
                            p->count--;
                            pile_push(&s->tab[t], top, 1);
                            if (p->count > 0 && !p->face_up[p->count - 1])
                                p->face_up[p->count - 1] = 1;
                            sol_check_win(s);
                            wm_invalidate(w);
                            return 0;
                        }
                    }
                }
            }
            return 0;
        }
        case WM_EVT_KEY:
            if (m->ch == 'n' || m->ch == 'N') { sol_new(s); wm_invalidate(w); }
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void solitaire_launch(void) {
    sol_state_t *s = (sol_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    sol_new(s);
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = 7 * (CARD_W + 12) + 24;
    int h = CARD_H + 16 + 19 * CARD_GAP_Y + 24 + WM_TITLE_H;
    if (h > H - WM_TASKBAR_H - 40) h = H - WM_TASKBAR_H - 40;
    if (!wm_create("Solitaire", (W - w) / 2, (H - h) / 2 - 30,
                   w, h, 0x008000, sol_event, s)) { kfree(s); return; }
}
