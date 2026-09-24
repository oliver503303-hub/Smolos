// SmolOS — Pong. Player vs CPU.

#include "kernel.h"
#include "wm.h"

#define FIELD_W 600
#define FIELD_H 360
#define PAD_W   8
#define PAD_H   60
#define BALL    8

typedef struct {
    int  px, py;
    int  ex, ey;
    int  bx, by;
    int  vx, vy;
    int  pscore, escore;
    int  paused;
    int  serving;
    int  game_over_player;
} pn_state_t;

static void pn_serve(pn_state_t *s, int dir) {
    s->bx = FIELD_W / 2;
    s->by = FIELD_H / 2;
    s->vx = dir;
    s->vy = (s->vx > 0) ? 1 : -1;
    s->serving = 1;
}

static void pn_new(pn_state_t *s) {
    s->px = 16;
    s->py = (FIELD_H - PAD_H) / 2;
    s->ex = FIELD_W - 16 - PAD_W;
    s->ey = (FIELD_H - PAD_H) / 2;
    s->pscore = s->escore = 0;
    s->game_over_player = 0;
    pn_serve(s, 1);
}

static void pn_step(pn_state_t *s) {
    if (s->paused) return;
    if (s->game_over_player) return;
    int speed = 6;
    if (s->serving) speed = 4;
    s->bx += s->vx * speed;
    s->by += s->vy * speed;

    // wall bounce
    if (s->by < 0) { s->by = 0; s->vy = -s->vy; }
    if (s->by + BALL > FIELD_H) { s->by = FIELD_H - BALL; s->vy = -s->vy; }

    // paddle
    if (s->bx < s->px + PAD_W && s->by + BALL > s->py && s->by < s->py + PAD_H && s->vx < 0) {
        s->vx = -s->vx;
        int hit = s->by - s->py;
        s->vy = (hit - PAD_H / 2) / 12;
        if (s->vy == 0) s->vy = 1;
        s->serving = 0;
    }
    if (s->bx + BALL > s->ex && s->by + BALL > s->ey && s->by < s->ey + PAD_H && s->vx > 0) {
        s->vx = -s->vx;
        int hit = s->by - s->ey;
        s->vy = (hit - PAD_H / 2) / 12;
        if (s->vy == 0) s->vy = -1;
        s->serving = 0;
    }

    // score
    if (s->bx < -BALL) { s->escore++; pn_serve(s, 1); }
    if (s->bx > FIELD_W) { s->pscore++; pn_serve(s, -1); }
    if (s->pscore >= 9 || s->escore >= 9) s->game_over_player = (s->pscore >= 9) ? 1 : 2;

    // CPU paddle
    int target = s->by - PAD_H / 2 + 4;
    if (target < s->ey) s->ey -= 3;
    else if (target > s->ey) s->ey += 3;
    if (s->ey < 0) s->ey = 0;
    if (s->ey + PAD_H > FIELD_H) s->ey = FIELD_H - PAD_H;
}

static int g_field_x, g_field_y;

static void pn_draw(window_t *w, pn_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    g_field_x = cx + (cw - FIELD_W) / 2;
    g_field_y = cy + 8;
    gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
    wm_draw_panel_sunken(g_field_x - 2, g_field_y - 2, FIELD_W + 4, FIELD_H + 4);
    gfx_fill(g_field_x, g_field_y, FIELD_W, FIELD_H, COL_BLACK);
    // dotted center
    for (int y = 0; y < FIELD_H; y += 16)
        gfx_fill(g_field_x + FIELD_W / 2 - 1, g_field_y + y, 2, 8, COL_WHITE);
    // paddles + ball
    gfx_fill(g_field_x + s->px, g_field_y + s->py, PAD_W, PAD_H, COL_WHITE);
    gfx_fill(g_field_x + s->ex, g_field_y + s->ey, PAD_W, PAD_H, COL_WHITE);
    gfx_fill(g_field_x + s->bx, g_field_y + s->by, BALL, BALL, COL_YELLOW);
    char buf[16];
    ksnprintf(buf, sizeof(buf), "%d", s->pscore);
    gfx_text(g_field_x + FIELD_W / 4, g_field_y + 12, buf, COL_WHITE, COL_BLACK, 4);
    ksnprintf(buf, sizeof(buf), "%d", s->escore);
    gfx_text(g_field_x + FIELD_W * 3 / 4, g_field_y + 12, buf, COL_WHITE, COL_BLACK, 4);
    gfx_text(cx + 8, cy + ch - 16,
             "W/S move  P pause  N new", COL_BLACK, COL_LIGHT_GRAY, 1);
    if (s->game_over_player) {
        const char *msg = (s->game_over_player == 1) ? "You win!" : "CPU wins";
        gfx_fill(g_field_x + FIELD_W / 2 - 80, g_field_y + FIELD_H / 2 - 14, 160, 28, COL_RED);
        gfx_text(g_field_x + FIELD_W / 2 - 50, g_field_y + FIELD_H / 2 - 6,
                 msg, COL_WHITE, COL_RED, 2);
    }
}

static int pn_event(window_t *w, wm_msg_t *m) {
    pn_state_t *s = (pn_state_t *)w->user;
    switch (m->type) {
        case WM_EVT_PAINT: pn_draw(w, s); return 0;
        case WM_EVT_TIMER: pn_step(s); wm_invalidate(w); return 0;
        case WM_EVT_KEY:
            if (m->ch == 'w' || m->ch == 'W') s->py -= 18;
            else if (m->ch == 's' || m->ch == 'S') s->py += 18;
            else if (m->ch == 'p' || m->ch == 'P') s->paused = !s->paused;
            else if (m->ch == 'n' || m->ch == 'N') pn_new(s);
            if (s->py < 0) s->py = 0;
            if (s->py + PAD_H > FIELD_H) s->py = FIELD_H - PAD_H;
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void pong_launch(void) {
    pn_state_t *s = (pn_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    pn_new(s);
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = FIELD_W + 24;
    int h = FIELD_H + 32 + WM_TITLE_H;
    if (!wm_create("Pong", (W - w) / 2, (H - h) / 2 - 30,
              w, h, COL_LIGHT_GRAY, pn_event, s)) kfree(s);   // 17th window: no slot
}
