// SmolOS — Snake.

#include "kernel.h"
#include "wm.h"

#define SN_W   30
#define SN_H   22
#define CELL   18

typedef struct { int8_t x, y; } pt_t;

typedef struct {
    pt_t   body[SN_W * SN_H];
    int    len;
    int    dx, dy;
    int    food_x, food_y;
    int    score;
    int    high;
    int    gameover;
    int    paused;
    uint64_t step_tick;
    uint32_t rng;
} sn_state_t;

static uint32_t sn_rand(sn_state_t *s) { s->rng = s->rng * 1103515245 + 12345; return s->rng >> 16; }

static void sn_place_food(sn_state_t *s) {
    // A full board has nowhere to put food: that's a win, not an
    // infinite loop inside the WM task.
    if (s->len >= SN_W * SN_H) { s->gameover = 1; return; }
    for (int tries = 0; tries < 10000; tries++) {
        int x = sn_rand(s) % SN_W;
        int y = sn_rand(s) % SN_H;
        int hit = 0;
        for (int i = 0; i < s->len; i++)
            if (s->body[i].x == x && s->body[i].y == y) { hit = 1; break; }
        if (!hit) { s->food_x = x; s->food_y = y; return; }
    }
    // Random search exhausted (board nearly full): linear scan.
    for (int y = 0; y < SN_H; y++)
        for (int x = 0; x < SN_W; x++) {
            int hit = 0;
            for (int i = 0; i < s->len; i++)
                if (s->body[i].x == x && s->body[i].y == y) { hit = 1; break; }
            if (!hit) { s->food_x = x; s->food_y = y; return; }
        }
    s->gameover = 1;
}

static void sn_new(sn_state_t *s) {
    s->len = 5;
    for (int i = 0; i < s->len; i++) { s->body[i].x = SN_W / 2 - i; s->body[i].y = SN_H / 2; }
    s->dx = 1; s->dy = 0;
    s->score = 0;
    s->gameover = 0;
    s->paused = 0;
    sn_place_food(s);
}

static void sn_step(sn_state_t *s) {
    if (s->gameover || s->paused) return;
    pt_t nh = { (int8_t)(s->body[0].x + s->dx), (int8_t)(s->body[0].y + s->dy) };
    if (nh.x < 0 || nh.x >= SN_W || nh.y < 0 || nh.y >= SN_H) { s->gameover = 1; return; }
    for (int i = 0; i < s->len; i++)
        if (s->body[i].x == nh.x && s->body[i].y == nh.y) { s->gameover = 1; return; }
    int eat = (nh.x == s->food_x && nh.y == s->food_y);
    int max_len = (int)(sizeof(s->body) / sizeof(s->body[0]));
    // Clamp the shift so we never write past s->body[] when the snake
    // has filled the entire arena (len == SN_W*SN_H).
    int shift = s->len < max_len - 1 ? s->len : max_len - 1;
    for (int i = shift; i > 0; i--) s->body[i] = s->body[i - 1];
    s->body[0] = nh;
    if (eat) {
        if (s->len < max_len) s->len++;
        s->score += 10;
        if (s->score > s->high) s->high = s->score;
        sn_place_food(s);
    }
}

static int g_board_x, g_board_y;

static void sn_draw(window_t *w, sn_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
    g_board_x = cx + 12;
    g_board_y = cy + 12;
    int bw = SN_W * CELL, bh = SN_H * CELL;
    wm_draw_panel_sunken(g_board_x - 2, g_board_y - 2, bw + 4, bh + 4);
    gfx_fill(g_board_x, g_board_y, bw, bh, 0x002000);
    // food
    gfx_fill(g_board_x + s->food_x * CELL + 2,
             g_board_y + s->food_y * CELL + 2,
             CELL - 4, CELL - 4, COL_RED);
    // snake
    for (int i = 0; i < s->len; i++) {
        int x = g_board_x + s->body[i].x * CELL + 1;
        int y = g_board_y + s->body[i].y * CELL + 1;
        color_t c = i == 0 ? COL_GREEN : 0x008000;
        gfx_fill(x, y, CELL - 2, CELL - 2, c);
    }
    char buf[40];
    ksnprintf(buf, sizeof(buf), "Score: %d   High: %d", s->score, s->high);
    gfx_text(g_board_x, cy + ch - 18, buf, COL_BLACK, COL_LIGHT_GRAY, 1);
    if (s->gameover) {
        gfx_fill(cx + cw / 2 - 80, cy + ch / 2 - 14, 160, 28, COL_RED);
        gfx_text(cx + cw / 2 - 50, cy + ch / 2 - 6, "GAME OVER", COL_WHITE, COL_RED, 2);
    }
}

static int sn_event(window_t *w, wm_msg_t *m) {
    sn_state_t *s = (sn_state_t *)w->user;
    switch (m->type) {
        case WM_EVT_PAINT: sn_draw(w, s); return 0;
        case WM_EVT_TIMER: {
            uint64_t now = pit_ticks();
            if (now - s->step_tick >= 12) {
                s->step_tick = now;
                sn_step(s);
                wm_invalidate(w);
            }
            return 0;
        }
        case WM_EVT_KEY:
            if (s->gameover && (m->ch == 'n' || m->ch == 'N')) sn_new(s);
            else if ((m->ch == 'w' || m->ch == 'W') && s->dy != 1)  { s->dx = 0; s->dy = -1; }
            else if ((m->ch == 's' || m->ch == 'S') && s->dy != -1) { s->dx = 0; s->dy = 1; }
            else if ((m->ch == 'a' || m->ch == 'A') && s->dx != 1)  { s->dx = -1; s->dy = 0; }
            else if ((m->ch == 'd' || m->ch == 'D') && s->dx != -1) { s->dx = 1; s->dy = 0; }
            else if (m->ch == 'p' || m->ch == 'P') s->paused = !s->paused;
            wm_invalidate(w);
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void snake_launch(void) {
    sn_state_t *s = (sn_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    s->rng = (uint32_t)pit_ticks() ^ 0xABCDEF;
    sn_new(s);
    s->step_tick = pit_ticks();
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = SN_W * CELL + 28;
    int h = SN_H * CELL + 56 + WM_TITLE_H;
    if (!wm_create("Snake", (W - w) / 2, (H - h) / 2 - 30,
              w, h, COL_LIGHT_GRAY, sn_event, s)) kfree(s);   // 17th window: no slot
}
