// SmolOS — Memory Match (Concentration). 4x4 grid of color pairs.

#include "kernel.h"
#include "wm.h"

#define MM_R 4
#define MM_C 4
#define MM_CARDS (MM_R * MM_C)
#define MM_CELL  88

typedef struct {
    int8_t   id[MM_CARDS];     // pair id 0..7
    uint8_t  flipped[MM_CARDS];
    uint8_t  matched[MM_CARDS];
    int      first;
    int      moves;
    int      pairs_left;
    uint64_t reveal_tick;
    int      pending_close;
    uint32_t rng;
    int      bx, by;          // screen origin of the card grid
} mm_state_t;

static const color_t pair_color[8] = {
    COL_RED, COL_BLUE, COL_GREEN, COL_YELLOW,
    COL_ELECTRIC, 0xFF8000, 0x800080, 0x00FFFF,
};

static uint32_t mm_rand(mm_state_t *s) { s->rng = s->rng * 1103515245 + 12345; return s->rng >> 16; }

static void mm_new(mm_state_t *s) {
    int8_t deck[MM_CARDS];
    for (int i = 0; i < MM_CARDS; i++) deck[i] = (int8_t)(i / 2);
    for (int i = MM_CARDS - 1; i > 0; i--) {
        int j = mm_rand(s) % (i + 1);
        int8_t t = deck[i]; deck[i] = deck[j]; deck[j] = t;
    }
    for (int i = 0; i < MM_CARDS; i++) {
        s->id[i] = deck[i];
        s->flipped[i] = 0;
        s->matched[i] = 0;
    }
    s->first = -1;
    s->moves = 0;
    s->pairs_left = MM_CARDS / 2;
    s->pending_close = 0;
}

static void mm_draw(window_t *w, mm_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
    for (int i = 0; i < MM_CARDS; i++) {
        int xx = s->bx + (i % MM_C) * MM_CELL;
        int yy = s->by + (i / MM_C) * MM_CELL;
        if (s->matched[i]) {
            gfx_fill(xx + 2, yy + 2, MM_CELL - 4, MM_CELL - 4, COL_LIGHT_GRAY);
        } else if (s->flipped[i]) {
            wm_draw_panel_sunken(xx, yy, MM_CELL - 2, MM_CELL - 2);
            gfx_fill(xx + 8, yy + 8, MM_CELL - 18, MM_CELL - 18, pair_color[s->id[i]]);
        } else {
            wm_draw_panel_raised(xx, yy, MM_CELL - 2, MM_CELL - 2);
            gfx_fill(xx + 6, yy + 6, MM_CELL - 14, MM_CELL - 14, COL_BLUE);
            gfx_dotted_rect(xx + 12, yy + 12, MM_CELL - 26, MM_CELL - 26, COL_WHITE);
        }
    }
    char buf[60];
    ksnprintf(buf, sizeof(buf), "Moves: %d   Pairs left: %d", s->moves, s->pairs_left);
    gfx_text(cx + 12, cy + ch - 18, buf, COL_BLACK, COL_LIGHT_GRAY, 1);
}

static int mm_event(window_t *w, wm_msg_t *m) {
    mm_state_t *s = (mm_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    (void)ch;
    s->bx = cx + (cw - MM_C * MM_CELL) / 2;
    s->by = cy + 12;

    switch (m->type) {
        case WM_EVT_PAINT: mm_draw(w, s); return 0;
        case WM_EVT_TIMER:
            if (s->pending_close && pit_ticks() - s->reveal_tick >= 80) {
                for (int i = 0; i < MM_CARDS; i++)
                    if (!s->matched[i]) s->flipped[i] = 0;
                s->pending_close = 0;
                s->first = -1;
                wm_invalidate(w);
            }
            return 0;
        case WM_EVT_MOUSE_DOWN: {
            if (s->pending_close) return 0;
            int ox = m->x - s->bx, oy = m->y - s->by;
            if (ox < 0 || oy < 0) return 0;
            int gx = ox / MM_CELL, gy = oy / MM_CELL;
            if (gx >= MM_C || gy >= MM_R) return 0;
            int i = gy * MM_C + gx;
            if (s->matched[i] || s->flipped[i]) return 0;
            s->flipped[i] = 1;
            if (s->first < 0) {
                s->first = i;
            } else {
                s->moves++;
                if (s->id[s->first] == s->id[i]) {
                    s->matched[s->first] = 1;
                    s->matched[i] = 1;
                    s->pairs_left--;
                    s->first = -1;
                } else {
                    s->reveal_tick = pit_ticks();
                    s->pending_close = 1;
                }
            }
            wm_invalidate(w);
            return 0;
        }
        case WM_EVT_KEY:
            if (m->ch == 'n' || m->ch == 'N') { mm_new(s); wm_invalidate(w); }
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void memorymatch_launch(void) {
    mm_state_t *s = (mm_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    s->rng = (uint32_t)pit_ticks() ^ 0xBADBABE;
    mm_new(s);
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = MM_C * MM_CELL + 28;
    int h = MM_R * MM_CELL + 56 + WM_TITLE_H;
    if (!wm_create("Memory Match", (W - w) / 2, (H - h) / 2 - 20,
                   w, h, COL_LIGHT_GRAY, mm_event, s)) { kfree(s); return; }
}
