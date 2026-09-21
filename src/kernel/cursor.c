// SmolOS — software mouse cursor.
//
// Saves the framebuffer rectangle under the cursor, blits the cursor
// sprite, and restores on the next move so we can repaint without
// double buffering.

#include "kernel.h"

#define CUR_W 12
#define CUR_H 19

// 0 = transparent, 1 = black outline, 2 = white fill
static const uint8_t cursor_sprite[CUR_H][CUR_W] = {
    {1,0,0,0,0,0,0,0,0,0,0,0},
    {1,1,0,0,0,0,0,0,0,0,0,0},
    {1,2,1,0,0,0,0,0,0,0,0,0},
    {1,2,2,1,0,0,0,0,0,0,0,0},
    {1,2,2,2,1,0,0,0,0,0,0,0},
    {1,2,2,2,2,1,0,0,0,0,0,0},
    {1,2,2,2,2,2,1,0,0,0,0,0},
    {1,2,2,2,2,2,2,1,0,0,0,0},
    {1,2,2,2,2,2,2,2,1,0,0,0},
    {1,2,2,2,2,2,2,2,2,1,0,0},
    {1,2,2,2,2,2,2,2,2,2,1,0},
    {1,2,2,2,2,2,2,1,1,1,1,1},
    {1,2,2,2,1,2,2,1,0,0,0,0},
    {1,2,2,1,1,2,2,1,0,0,0,0},
    {1,2,1,0,0,1,2,2,1,0,0,0},
    {1,1,0,0,0,1,2,2,1,0,0,0},
    {1,0,0,0,0,0,1,2,2,1,0,0},
    {0,0,0,0,0,0,1,2,2,1,0,0},
    {0,0,0,0,0,0,0,1,1,0,0,0},
};

static color_t saved[CUR_H][CUR_W];
static int     saved_x = -1, saved_y = -1;
static int     saved_valid = 0;

extern color_t gfx_get_px(int x, int y);

void cursor_save_under(int x, int y) {
    for (int j = 0; j < CUR_H; j++)
        for (int i = 0; i < CUR_W; i++)
            saved[j][i] = gfx_get_px(x + i, y + j);
    saved_x = x;
    saved_y = y;
    saved_valid = 1;
}

void cursor_restore(void) {
    if (!saved_valid) return;
    for (int j = 0; j < CUR_H; j++)
        for (int i = 0; i < CUR_W; i++)
            gfx_put_px(saved_x + i, saved_y + j, saved[j][i]);
    saved_valid = 0;
}

void cursor_draw_at(int x, int y) {
    cursor_save_under(x, y);
    for (int j = 0; j < CUR_H; j++) {
        for (int i = 0; i < CUR_W; i++) {
            uint8_t v = cursor_sprite[j][i];
            if (!v) continue;
            color_t c = (v == 1) ? COL_BLACK : COL_WHITE;
            gfx_put_px(x + i, y + j, c);
        }
    }
}

// Called by the WM thread. Repaints the cursor only if it has moved.
void cursor_tick(void) {
    if (!g_mouse.dirty && saved_valid) return;
    // Clear the flag BEFORE sampling the position: a packet that lands
    // between the sample and the clear must leave dirty set so the next
    // tick repaints at the newer position.
    g_mouse.dirty = 0;
    int x = g_mouse.x, y = g_mouse.y;
    cursor_restore();
    cursor_draw_at(x, y);
}

int cursor_inside(int x, int y, int w, int h) {
    return g_mouse.x >= x && g_mouse.x < x + w &&
           g_mouse.y >= y && g_mouse.y < y + h;
}
