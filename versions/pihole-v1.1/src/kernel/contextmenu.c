// SmolOS — right-click context menu.
//
// A small popup menu the WM shows when you right-click on the desktop
// or a window. Just an array of label+callback entries.

#include "kernel.h"
#include "wm.h"

#define CTX_MAX_ITEMS 20

typedef struct {
    const char *label;
    void      (*cb)(void *);
    void       *user;
    int         separator;
} ctx_item_t;

static ctx_item_t g_items[CTX_MAX_ITEMS];
static int        g_count;
static int        g_visible;
static int        g_x, g_y, g_w, g_h;
static int        g_hover = -1;

void ctx_open(int x, int y) {
    g_visible = 1;
    g_x = x; g_y = y;
    g_w = 200;
    g_h = g_count * 22 + 8;
    g_hover = -1;
}

void ctx_close(void) { g_visible = 0; g_count = 0; }
int  ctx_visible(void) { return g_visible; }

void ctx_clear(void) { g_count = 0; }
void ctx_add(const char *label, void (*cb)(void *), void *user) {
    if (g_count >= CTX_MAX_ITEMS) return;
    g_items[g_count].label = label;
    g_items[g_count].cb = cb;
    g_items[g_count].user = user;
    g_items[g_count].separator = 0;
    g_count++;
}
void ctx_add_separator(void) {
    if (g_count >= CTX_MAX_ITEMS) return;
    g_items[g_count].label = 0;
    g_items[g_count].cb = 0;
    g_items[g_count].separator = 1;
    g_count++;
}

void ctx_draw(void) {
    if (!g_visible) return;
    wm_draw_panel_raised(g_x, g_y, g_w, g_h);
    for (int i = 0; i < g_count; i++) {
        int ry = g_y + 4 + i * 22;
        if (g_items[i].separator) {
            wm_draw_separator_h(g_x + 6, ry + 10, g_w - 12);
            continue;
        }
        if (i == g_hover) {
            gfx_fill(g_x + 4, ry, g_w - 8, 20, 0x000080);
            gfx_text(g_x + 14, ry + 6, g_items[i].label, COL_WHITE, 0x000080, 1);
        } else {
            gfx_text(g_x + 14, ry + 6, g_items[i].label, COL_BLACK, COL_LIGHT_GRAY, 1);
        }
    }
}

int ctx_hit(int x, int y) {
    if (!g_visible) return 0;
    if (x < g_x || x >= g_x + g_w || y < g_y || y >= g_y + g_h) {
        // Mouse left the menu — clear the highlight so we don't keep
        // the previous row visually selected once the cursor wanders.
        g_hover = -1;
        return 0;
    }
    g_hover = (y - g_y - 4) / 22;
    if (g_hover < 0 || g_hover >= g_count) g_hover = -1;
    // Skip separators — they have no callback and shouldn't highlight.
    if (g_hover >= 0 && g_items[g_hover].separator) g_hover = -1;
    return 1;
}

int ctx_click(int x, int y) {
    if (!ctx_hit(x, y)) { ctx_close(); return 0; }
    if (g_hover >= 0 && !g_items[g_hover].separator && g_items[g_hover].cb) {
        g_items[g_hover].cb(g_items[g_hover].user);
    }
    ctx_close();
    return 1;
}
