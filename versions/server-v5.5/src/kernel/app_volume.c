// SmolOS — Volume Control. Decorative; we don't have an audio driver.

#include "kernel.h"
#include "wm.h"

typedef struct {
    int     master;
    int     wave;
    int     midi;
    int     cd;
    int     mic;
    int     mute;
    int     dragging_slot;       // 0..4 or -1
} vol_state_t;

#define VOL_SLOTS 5

static const char *vol_labels[VOL_SLOTS] = {
    "Master", "Wave", "MIDI", "CD Audio", "Microphone",
};

static void vol_draw(window_t *w, vol_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
    int slot_w = cw / VOL_SLOTS;
    int *vals[VOL_SLOTS] = { &s->master, &s->wave, &s->midi, &s->cd, &s->mic };

    for (int i = 0; i < VOL_SLOTS; i++) {
        int x = cx + i * slot_w;
        gfx_text(x + 8, cy + 8, vol_labels[i], COL_BLACK, COL_LIGHT_GRAY, 1);
        // balance slider (decorative)
        wm_draw_panel_sunken(x + 8, cy + 24, slot_w - 16, 14);
        gfx_fill(x + 8 + (slot_w - 16) / 2 - 4, cy + 22, 8, 18, COL_LIGHT_GRAY);
        // volume slider (vertical)
        int sx = x + slot_w / 2 - 6;
        int sy = cy + 50;
        int sh = ch - 100;
        wm_draw_panel_sunken(sx, sy, 12, sh);
        int knob_y = sy + sh - 10 - (*vals[i]) * (sh - 16) / 100;
        wm_draw_panel_raised(sx - 6, knob_y, 24, 10);
        // ticks
        for (int k = 0; k <= 10; k++) {
            int ty = sy + (sh - 10) * k / 10;
            gfx_hline(sx - 14, ty, 8, COL_BLACK);
        }
        // mute checkbox
        int mx = x + 8, my = cy + ch - 36;
        gfx_fill(mx, my, 12, 12, COL_WHITE);
        gfx_rect(mx, my, 12, 12, COL_BLACK);
        if (s->mute && i == 0) {
            gfx_text(mx + 2, my + 2, "x", COL_BLACK, COL_WHITE, 1);
        }
        gfx_text(mx + 18, my + 2, "Mute", COL_BLACK, COL_LIGHT_GRAY, 1);
    }
}

static int vol_event(window_t *w, wm_msg_t *m) {
    vol_state_t *s = (vol_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int slot_w = cw / VOL_SLOTS;
    int *vals[VOL_SLOTS] = { &s->master, &s->wave, &s->midi, &s->cd, &s->mic };

    switch (m->type) {
        case WM_EVT_PAINT: vol_draw(w, s); return 0;
        case WM_EVT_MOUSE_DOWN: {
            for (int i = 0; i < VOL_SLOTS; i++) {
                int x = cx + i * slot_w;
                int sx = x + slot_w / 2 - 6;
                int sy = cy + 50;
                int sh = ch - 100;
                if (m->x >= sx - 8 && m->x < sx + 20 &&
                    m->y >= sy && m->y < sy + sh) {
                    int span = sh - 16;
                    if (span <= 0) return 0;   // window collapsed: no room
                    int v = (sy + sh - 10 - m->y) * 100 / span;
                    if (v < 0) v = 0;
                    if (v > 100) v = 100;
                    *vals[i] = v;
                    wm_invalidate(w);
                    return 0;
                }
                int mx = x + 8, my = cy + ch - 36;
                if (m->x >= mx && m->x < mx + 12 && m->y >= my && m->y < my + 12) {
                    if (i == 0) s->mute ^= 1;
                    wm_invalidate(w);
                    return 0;
                }
            }
            return 0;
        }
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void volume_launch(void) {
    vol_state_t *s = (vol_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    s->master = s->wave = s->midi = s->cd = 80;
    s->mic    = 50;
    int W = (int)gfx_w(), H = (int)gfx_h();
    window_t *w = wm_create("Volume Control", (W - 500) / 2, (H - 280) / 2,
                            500, 280, COL_LIGHT_GRAY, vol_event, s);
    if (!w) { kfree(s); return; }
    w->min_w = 300;
    w->min_h = 200;
}
