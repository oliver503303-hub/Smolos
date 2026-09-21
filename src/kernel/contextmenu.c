// SmolOS — right-click context menu (XP-style popup).
//
// A small popup menu the WM shows when you right-click on the desktop
// or a window. Just an array of label+callback entries. White body,
// 1 px grey border, blue highlight bar.

#include "kernel.h"
#include "wm.h"

#define CTX_MAX_ITEMS 20
#define CTX_ROW_H     20
#define CTX_SEP_H     8
#define CTX_W         180
#define CTX_PAD       3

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

static int row_height(int i) { return g_items[i].separator ? CTX_SEP_H : CTX_ROW_H; }

void ctx_open(int x, int y) {
    g_visible = 1;
    g_w = CTX_W;
    g_h = 2 * CTX_PAD;
    for (int i = 0; i < g_count; i++) g_h += row_height(i);
    // Keep the whole menu on screen (and above the taskbar).
    int W = (int)gfx_w(), H = (int)gfx_h() - WM_TASKBAR_H;
    if (x + g_w > W) x = W - g_w;
    if (y + g_h > H) y = H - g_h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    g_x = x; g_y = y;
    g_hover = -1;
}

void ctx_close(void) { g_visible = 0; g_count = 0; g_hover = -1; }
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
    // drop shadow, body, border
    gfx_fill(g_x + 3, g_y + 3, g_w, g_h, 0x6E6E6E);
    gfx_fill(g_x, g_y, g_w, g_h, COL_XP_MENU_BG);
    gfx_rect(g_x, g_y, g_w, g_h, COL_XP_MENU_BORDER);
    int ry = g_y + CTX_PAD;
    for (int i = 0; i < g_count; i++) {
        int rh = row_height(i);
        if (g_items[i].separator) {
            gfx_hline(g_x + 4, ry + rh / 2, g_w - 8, COL_XP_MENU_SEP);
        } else if (i == g_hover) {
            gfx_fill(g_x + 2, ry, g_w - 4, rh, COL_XP_HILITE);
            gfx_text(g_x + 18, ry + (rh - 8) / 2, g_items[i].label,
                     COL_WHITE, COL_XP_HILITE, 1);
        } else {
            gfx_text(g_x + 18, ry + (rh - 8) / 2, g_items[i].label,
                     COL_BLACK, COL_XP_MENU_BG, 1);
        }
        ry += rh;
    }
}

// Row index under (x, y), or -1. Separators never hit.
static int row_at(int x, int y) {
    if (x < g_x || x >= g_x + g_w || y < g_y || y >= g_y + g_h) return -1;
    int ry = g_y + CTX_PAD;
    for (int i = 0; i < g_count; i++) {
        int rh = row_height(i);
        if (y >= ry && y < ry + rh) return g_items[i].separator ? -1 : i;
        ry += rh;
    }
    return -1;
}

int ctx_hit(int x, int y) {
    if (!g_visible) return 0;
    if (x < g_x || x >= g_x + g_w || y < g_y || y >= g_y + g_h) {
        // Mouse left the menu — clear the highlight so we don't keep
        // the previous row visually selected once the cursor wanders.
        g_hover = -1;
        return 0;
    }
    g_hover = row_at(x, y);
    return 1;
}

int ctx_click(int x, int y) {
    if (!ctx_hit(x, y)) { ctx_close(); return 0; }
    int i = g_hover;
    void (*cb)(void *) = 0;
    void *user = 0;
    if (i >= 0 && !g_items[i].separator) { cb = g_items[i].cb; user = g_items[i].user; }
    // Close first: the callback may open a new menu or window and must
    // not see (or clobber) this menu's state.
    ctx_close();
    if (cb) cb(user);
    return 1;
}
