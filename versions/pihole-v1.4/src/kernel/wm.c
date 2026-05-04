// SmolOS window manager.
//
// The WM owns the desktop and runs as a kernel task. It samples the
// mouse + keyboard buffers each tick, decides what's under the cursor
// (window chrome, app content, taskbar, start button, etc.), dispatches
// a wm_msg_t to the relevant window handler, and repaints the dirty
// regions. Windows are stored in a Z-ordered array (low index = bottom)
// and "focus" tracks the topmost focused window.

#include "kernel.h"
#include "wm.h"

extern void taskbar_set_clock(const char *s);

static window_t g_windows[WM_MAX_WINDOWS];
static int      g_z_order[WM_MAX_WINDOWS];
static int      g_z_count = 0;
static int      g_next_id = 1;
static int      g_focused = -1;
static int      g_global_dirty = 1;     // full repaint required

// Was 32 — silently truncated the registry after the 32nd registration so
// the last five apps (Maze, Tour, SystemInfo, Files, MusicBox,
// PCIInspector) never appeared in wm_app_find lookups. Bumped to 64 so
// the start-menu / desktop launchers can actually find every shipped app.
#define MAX_APPS 64
static wm_app_t g_apps[MAX_APPS];
static int      g_app_count = 0;

const char *g_username = "user";

void wm_register_app(const wm_app_t *app) {
    if (g_app_count >= MAX_APPS) return;
    g_apps[g_app_count++] = *app;
}
int wm_app_count(void) { return g_app_count; }
const wm_app_t *wm_app_at(int i) {
    if (i < 0 || i >= g_app_count) return 0;
    return &g_apps[i];
}
const wm_app_t *wm_app_find(const char *name) {
    for (int i = 0; i < g_app_count; i++)
        if (!strcmp(g_apps[i].name, name)) return &g_apps[i];
    return 0;
}

// ----------------------------------------------------------------------
// Window lifecycle
// ----------------------------------------------------------------------
static int find_free(void) {
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
        if (!g_windows[i].used) return i;
    return -1;
}

static void z_push(int idx) {
    for (int i = 0; i < g_z_count; i++)
        if (g_z_order[i] == idx) return;
    if (g_z_count >= WM_MAX_WINDOWS) return;     // out of slots, drop
    g_z_order[g_z_count++] = idx;
}

static void z_remove(int idx) {
    int found = -1;
    for (int i = 0; i < g_z_count; i++)
        if (g_z_order[i] == idx) { found = i; break; }
    if (found < 0) return;
    for (int i = found; i < g_z_count - 1; i++)
        g_z_order[i] = g_z_order[i + 1];
    g_z_count--;
}

static void z_raise(int idx) {
    z_remove(idx);
    z_push(idx);
}

window_t *wm_create(const char *title, int x, int y, int w, int h,
                    color_t bg, wm_handler_t on_event, void *user) {
    int slot = find_free();
    if (slot < 0) return 0;
    window_t *win = &g_windows[slot];
    win->used      = 1;
    win->id        = g_next_id++;
    win->x         = x; win->y = y;
    win->w         = w; win->h = h;
    win->min_w     = 120; win->min_h = 80;
    win->dragging  = 0;
    win->visible   = 1;
    win->minimized = 0;
    win->maximized = 0;
    win->focused   = 0;
    win->dirty     = 1;
    win->bg        = bg;
    win->on_event  = on_event;
    win->user      = user;
    int n = 0;
    while (title[n] && n < WM_TITLE_LEN - 1) { win->title[n] = title[n]; n++; }
    win->title[n] = 0;
    z_push(slot);
    wm_focus(win);
    g_global_dirty = 1;
    return win;
}

void wm_close(window_t *w) {
    if (!w || !w->used) return;
    if (w->on_event) {
        wm_msg_t m = { .type = WM_EVT_CLOSE };
        if (w->on_event(w, &m)) return;     // app refused close
    }
    int idx = (int)(w - g_windows);
    z_remove(idx);
    w->used    = 0;
    w->visible = 0;
    if (g_focused == idx) {
        g_focused = (g_z_count > 0) ? g_z_order[g_z_count - 1] : -1;
        if (g_focused >= 0) g_windows[g_focused].focused = 1;
    }
    g_global_dirty = 1;
}

void wm_focus(window_t *w) {
    if (!w || !w->used) return;
    int idx = (int)(w - g_windows);
    if (g_focused >= 0 && g_focused != idx) {
        g_windows[g_focused].focused = 0;
        if (g_windows[g_focused].on_event) {
            wm_msg_t m = { .type = WM_EVT_BLUR };
            g_windows[g_focused].on_event(&g_windows[g_focused], &m);
        }
        g_windows[g_focused].dirty = 1;
    }
    g_focused = idx;
    w->focused = 1;
    z_raise(idx);
    if (w->on_event) {
        wm_msg_t m = { .type = WM_EVT_FOCUS };
        w->on_event(w, &m);
    }
    w->dirty = 1;
    g_global_dirty = 1;
}

void wm_invalidate(window_t *w) {
    if (!w || !w->used) return;
    w->dirty = 1;
    g_global_dirty = 1;
}

void wm_invalidate_all(void) { g_global_dirty = 1; }

window_t *wm_focused(void) {
    return (g_focused >= 0) ? &g_windows[g_focused] : 0;
}

int wm_window_count(void) { return g_z_count; }

window_t *wm_window_at(int idx) {
    if (idx < 0 || idx >= g_z_count) return 0;
    return &g_windows[g_z_order[idx]];
}

void wm_get_content_rect(window_t *w, int *cx, int *cy, int *cw, int *ch) {
    *cx = w->x + WM_BORDER;
    *cy = w->y + WM_BORDER + WM_TITLE_H;
    *cw = w->w - 2 * WM_BORDER;
    *ch = w->h - 2 * WM_BORDER - WM_TITLE_H;
}

// ----------------------------------------------------------------------
// Drawing primitives
// ----------------------------------------------------------------------
void wm_draw_panel_raised(int x, int y, int w, int h) {
    gfx_fill(x, y, w, h, COL_LIGHT_GRAY);
    gfx_hline(x, y, w, COL_WHITE);
    gfx_vline(x, y, h, COL_WHITE);
    gfx_hline(x, y + h - 1, w, COL_DARK_GRAY);
    gfx_vline(x + w - 1, y, h, COL_DARK_GRAY);
    gfx_hline(x + 1, y + h - 2, w - 2, COL_GRAY);
    gfx_vline(x + w - 2, y + 1, h - 2, COL_GRAY);
}

void wm_draw_panel_sunken(int x, int y, int w, int h) {
    gfx_fill(x, y, w, h, COL_LIGHT_GRAY);
    gfx_hline(x, y, w, COL_GRAY);
    gfx_vline(x, y, h, COL_GRAY);
    gfx_hline(x + 1, y + 1, w - 2, COL_DARK_GRAY);
    gfx_vline(x + 1, y + 1, h - 2, COL_DARK_GRAY);
    gfx_hline(x, y + h - 1, w, COL_WHITE);
    gfx_vline(x + w - 1, y, h, COL_WHITE);
}

void wm_draw_button(int x, int y, int w, int h, const char *label, int pressed) {
    if (pressed) wm_draw_panel_sunken(x, y, w, h);
    else         wm_draw_panel_raised(x, y, w, h);
    int tw = gfx_text_width(label, 1);
    int tx = x + (w - tw) / 2 + (pressed ? 1 : 0);
    int ty = y + (h - 8) / 2 + (pressed ? 1 : 0);
    gfx_text(tx, ty, label, COL_BLACK, COL_LIGHT_GRAY, 1);
}

void wm_draw_field(int x, int y, int w, int h) {
    gfx_fill(x, y, w, h, COL_WHITE);
    gfx_hline(x, y, w, COL_DARK_GRAY);
    gfx_vline(x, y, h, COL_DARK_GRAY);
    gfx_hline(x + 1, y + 1, w - 2, COL_GRAY);
    gfx_vline(x + 1, y + 1, h - 2, COL_GRAY);
    gfx_hline(x, y + h - 1, w, COL_WHITE);
    gfx_vline(x + w - 1, y, h, COL_WHITE);
}

void wm_draw_groupbox(int x, int y, int w, int h, const char *label) {
    gfx_rect(x, y + 4, w, h - 4, COL_DARK_GRAY);
    gfx_rect(x + 1, y + 5, w, h - 4, COL_WHITE);
    int tw = gfx_text_width(label, 1) + 6;
    gfx_fill(x + 8, y, tw, 8, COL_LIGHT_GRAY);
    gfx_text(x + 11, y, label, COL_BLACK, COL_LIGHT_GRAY, 1);
}

void wm_draw_separator_h(int x, int y, int w) {
    gfx_hline(x, y, w, COL_DARK_GRAY);
    gfx_hline(x, y + 1, w, COL_WHITE);
}
void wm_draw_separator_v(int x, int y, int h) {
    gfx_vline(x, y, h, COL_DARK_GRAY);
    gfx_vline(x + 1, y, h, COL_WHITE);
}

void wm_draw_titlebar(int x, int y, int w, int h, const char *title, int active) {
    // Ubuntu-style chrome: aubergine on focus, cool grey when inactive.
    color_t left  = active ? COL_AUBERGINE      : 0x707070;
    color_t right = active ? COL_AUBERGINE_MID  : COL_COOL_GREY;
    gfx_gradient_h(x, y, w, h, left, right);
    gfx_text(x + 6, y + (h - 8) / 2,
             title, COL_WHITE, left, 1);
}

// ----------------------------------------------------------------------
// Window chrome layout
// ----------------------------------------------------------------------
static void chrome_btn_rects(window_t *w, int *cx, int *cy,
                             int *mx, int *my, int *xx, int *xy, int sz) {
    int right = w->x + w->w - WM_BORDER - 4;
    *cx = right - sz;
    *cy = w->y + WM_BORDER + 3;
    *mx = *cx - sz - 2;
    *my = *cy;
    *xx = *mx - sz - 2;
    *xy = *cy;
}

static void draw_window(window_t *w) {
    if (!w->visible || w->minimized) return;
    // outer raised panel
    wm_draw_panel_raised(w->x, w->y, w->w, w->h);

    // title bar gradient — aubergine when focused, grey when not (v1.0 Ubuntu look)
    int tx = w->x + WM_BORDER;
    int ty = w->y + WM_BORDER;
    int tw = w->w - 2 * WM_BORDER;
    color_t left  = w->focused ? COL_AUBERGINE     : 0x707070;
    color_t right = w->focused ? COL_AUBERGINE_MID : COL_COOL_GREY;
    gfx_gradient_h(tx, ty, tw, WM_TITLE_H, left, right);
    gfx_text(tx + 6, ty + (WM_TITLE_H - 8) / 2 + 1,
             w->title, COL_WHITE, left, 1);

    // window control buttons (close X, max [], min _)
    int sz = 16;
    int cx, cy, mx, my, xx, xy;
    chrome_btn_rects(w, &cx, &cy, &mx, &my, &xx, &xy, sz);
    wm_draw_panel_raised(xx, xy, sz, sz);
    gfx_text(xx + 5, xy + 7, "_", COL_BLACK, COL_LIGHT_GRAY, 1);
    wm_draw_panel_raised(mx, my, sz, sz);
    gfx_rect(mx + 4, my + 4, 8, 8, COL_BLACK);
    gfx_hline(mx + 4, my + 4, 8, COL_BLACK);
    wm_draw_panel_raised(cx, cy, sz, sz);
    // X
    for (int i = 0; i < 8; i++) {
        gfx_put_px(cx + 4 + i, cy + 4 + i, COL_BLACK);
        gfx_put_px(cx + 4 + i, cy + 11 - i, COL_BLACK);
    }

    // content area background
    int ccx, ccy, ccw, cch;
    wm_get_content_rect(w, &ccx, &ccy, &ccw, &cch);
    gfx_fill(ccx, ccy, ccw, cch, w->bg);

    // dispatch paint to app
    if (w->on_event) {
        wm_msg_t m = { .type = WM_EVT_PAINT };
        w->on_event(w, &m);
    }
    w->dirty = 0;
}

// ----------------------------------------------------------------------
// Hit testing
// ----------------------------------------------------------------------
typedef enum {
    HIT_NONE = 0,
    HIT_TITLE,
    HIT_CONTENT,
    HIT_CLOSE,
    HIT_MAXIMIZE,
    HIT_MINIMIZE,
    HIT_RESIZE_BR,
} hit_t;

static hit_t hit_test(window_t *w, int x, int y, int *out_idx) {
    *out_idx = (int)(w - g_windows);
    if (x < w->x || y < w->y || x >= w->x + w->w || y >= w->y + w->h) return HIT_NONE;

    int sz = 16;
    int cx, cy, mx, my, xx, xy;
    chrome_btn_rects(w, &cx, &cy, &mx, &my, &xx, &xy, sz);
    if (x >= cx && x < cx + sz && y >= cy && y < cy + sz) return HIT_CLOSE;
    if (x >= mx && x < mx + sz && y >= my && y < my + sz) return HIT_MAXIMIZE;
    if (x >= xx && x < xx + sz && y >= xy && y < xy + sz) return HIT_MINIMIZE;

    int title_top = w->y + WM_BORDER;
    if (y >= title_top && y < title_top + WM_TITLE_H) return HIT_TITLE;

    // bottom-right resize gripper (8x8 square)
    if (x >= w->x + w->w - 12 && x < w->x + w->w - 2 &&
        y >= w->y + w->h - 12 && y < w->y + w->h - 2) return HIT_RESIZE_BR;

    int ccx, ccy, ccw, cch;
    wm_get_content_rect(w, &ccx, &ccy, &ccw, &cch);
    if (x >= ccx && x < ccx + ccw && y >= ccy && y < ccy + cch) return HIT_CONTENT;
    return HIT_NONE;
}

// Topmost window covering (x, y), or -1.
static int topmost_at(int x, int y) {
    for (int i = g_z_count - 1; i >= 0; i--) {
        int zi = g_z_order[i];
        if (zi < 0 || zi >= WM_MAX_WINDOWS) continue;
        window_t *w = &g_windows[zi];
        if (!w->used || !w->visible || w->minimized) continue;
        if (x >= w->x && y >= w->y &&
            x < w->x + w->w && y < w->y + w->h) return zi;
    }
    return -1;
}

// ----------------------------------------------------------------------
// Event delivery
// ----------------------------------------------------------------------
static int prev_buttons = 0;
static int dragging_idx = -1;
static int resizing_idx = -1;

static void deliver_mouse(int x, int y, int buttons, int prev_buttons_,
                          int dx_, int dy_, int *handled) {
    (void)dx_; (void)dy_;
    int went_down = (buttons & 1) && !(prev_buttons_ & 1);
    int went_up   = !(buttons & 1) && (prev_buttons_ & 1);
    int rdown     = (buttons & 2) && !(prev_buttons_ & 2);

    // Currently dragging?
    if (dragging_idx >= 0) {
        window_t *w = &g_windows[dragging_idx];
        if (buttons & 1) {
            w->x = x - w->drag_dx;
            w->y = y - w->drag_dy;
            int W = (int)gfx_w(), H = (int)gfx_h();
            if (w->y < 0) w->y = 0;
            if (w->y > H - WM_TASKBAR_H - 4) w->y = H - WM_TASKBAR_H - 4;
            if (w->x < -w->w + 80) w->x = -w->w + 80;
            if (w->x > W - 40)     w->x = W - 40;
            w->dirty = 1;
            g_global_dirty = 1;
        } else {
            dragging_idx = -1;
        }
        *handled = 1;
        return;
    }
    if (resizing_idx >= 0) {
        window_t *w = &g_windows[resizing_idx];
        if (buttons & 1) {
            int nw = x - w->x;
            int nh = y - w->y;
            if (nw < w->min_w) nw = w->min_w;
            if (nh < w->min_h) nh = w->min_h;
            w->w = nw;
            w->h = nh;
            w->dirty = 1;
            g_global_dirty = 1;
        } else {
            resizing_idx = -1;
        }
        *handled = 1;
        return;
    }

    int idx = topmost_at(x, y);
    if (idx < 0) { *handled = 0; return; }

    window_t *w = &g_windows[idx];
    int hi_idx;
    hit_t h = hit_test(w, x, y, &hi_idx);

    if (rdown) {
        // right click — pass to app if inside content
        if (h == HIT_CONTENT && w->on_event) {
            wm_msg_t m = { .type = WM_EVT_MOUSE_DOWN, .x = x, .y = y, .button = 2 };
            w->on_event(w, &m);
            *handled = 1;
        }
    }

    if (went_down) {
        wm_focus(w);
        switch (h) {
            case HIT_TITLE:
                dragging_idx = hi_idx;
                w->drag_dx = x - w->x;
                w->drag_dy = y - w->y;
                break;
            case HIT_CLOSE:
                wm_close(w);
                break;
            case HIT_MAXIMIZE: {
                if (!w->maximized) {
                    w->saved_x = w->x; w->saved_y = w->y;
                    w->saved_w = w->w; w->saved_h = w->h;
                    w->x = 0; w->y = 0;
                    w->w = (int)gfx_w();
                    w->h = (int)gfx_h() - WM_TASKBAR_H;
                    w->maximized = 1;
                } else {
                    w->x = w->saved_x; w->y = w->saved_y;
                    w->w = w->saved_w; w->h = w->saved_h;
                    w->maximized = 0;
                }
                w->dirty = 1; g_global_dirty = 1;
                break;
            }
            case HIT_MINIMIZE:
                w->minimized = 1; w->dirty = 1; g_global_dirty = 1; break;
            case HIT_RESIZE_BR:
                resizing_idx = hi_idx; break;
            case HIT_CONTENT:
                if (w->on_event) {
                    wm_msg_t m = { .type = WM_EVT_MOUSE_DOWN, .x = x, .y = y, .button = 1 };
                    w->on_event(w, &m);
                }
                break;
            default: break;
        }
        *handled = 1;
        return;
    }

    if (went_up && h == HIT_CONTENT && w->on_event) {
        wm_msg_t m = { .type = WM_EVT_MOUSE_UP, .x = x, .y = y, .button = 1 };
        w->on_event(w, &m);
        *handled = 1;
        return;
    }

    *handled = 0;
}

// ----------------------------------------------------------------------
// Taskbar / Start menu rendering — handled here in the WM
// ----------------------------------------------------------------------
extern int  start_menu_visible(void);
extern void start_menu_draw(void);
extern int  start_menu_hit(int x, int y);
extern void start_menu_click(int x, int y);
extern void start_menu_toggle(void);

static int start_btn_rect(int *x, int *y, int *w, int *h) {
    int H = (int)gfx_h();
    *x = 4; *y = H - WM_TASKBAR_H + 4; *w = 90; *h = WM_TASKBAR_H - 8;
    return 1;
}

static int g_clock_x, g_clock_y, g_clock_w, g_clock_h;

void taskbar_set_clock(const char *s) {
    // Ubuntu-style top-bar clock: aubergine background, white text.
    gfx_fill(g_clock_x, g_clock_y, g_clock_w, g_clock_h, COL_AUBERGINE);
    gfx_text(g_clock_x + 8, g_clock_y + (g_clock_h - 8) / 2,
             s, COL_WHITE, COL_AUBERGINE, 1);
}

static void draw_taskbar(void) {
    int W = (int)gfx_w(), H = (int)gfx_h();
    int ty = H - WM_TASKBAR_H;
    // Ubuntu Unity-style "launcher" bar: solid dark aubergine with a
    // brighter top edge. No 3-D bevel — flat is the Ubuntu look.
    gfx_fill(0, ty, W, WM_TASKBAR_H, COL_AUBERGINE);
    gfx_hline(0, ty, W, COL_AUBERGINE_MID);
    gfx_hline(0, ty + 1, W, COL_AUBERGINE_MID);

    // Start button — Ubuntu logo placeholder (orange tile with three dots).
    int sx, sy, sw, sh;
    start_btn_rect(&sx, &sy, &sw, &sh);
    gfx_fill(sx, sy, sw, sh, COL_UBUNTU_ORANGE);
    gfx_rect(sx, sy, sw, sh, COL_UBUNTU_ORANGE_LT);
    int fsz = 14, fx = sx + 6, fy = sy + (sh - fsz) / 2;
    // Three white dots in a triangle — minimal Ubuntu Circle of Friends nod.
    gfx_fill(fx + 2, fy + 1, 3, 3, COL_WHITE);
    gfx_fill(fx + 9, fy + 4, 3, 3, COL_WHITE);
    gfx_fill(fx + 2, fy + 8, 3, 3, COL_WHITE);
    gfx_text(sx + 28, sy + (sh - 8) / 2, "Apps", COL_WHITE, COL_UBUNTU_ORANGE, 1);

    // System tray (clock pill) on the right — flat aubergine.
    g_clock_w = 90; g_clock_h = sh;
    g_clock_x = W - g_clock_w - 4; g_clock_y = sy;
    gfx_fill(g_clock_x, g_clock_y, g_clock_w, g_clock_h, COL_AUBERGINE);
    gfx_text(g_clock_x + 8, g_clock_y + (g_clock_h - 8) / 2,
             "--:--:--", COL_WHITE, COL_AUBERGINE, 1);

    // Window pills between Start and clock — Unity-style flat tiles
    // with an orange underline on the focused one.
    int px = sx + sw + 6;
    int pmax = g_clock_x - 12;
    for (int i = 0; i < g_z_count; i++) {
        window_t *w = &g_windows[g_z_order[i]];
        if (!w->used || !w->visible) continue;
        int pw = 140;
        if (px + pw > pmax) break;
        color_t bg = (w->focused && !w->minimized) ? COL_AUBERGINE_MID : COL_AUBERGINE;
        gfx_fill(px, sy, pw, sh, bg);
        if (w->focused && !w->minimized)
            gfx_fill(px, sy + sh - 3, pw, 3, COL_UBUNTU_ORANGE);
        gfx_text_clip(px + 6, sy + (sh - 8) / 2, pw - 12,
                      w->title, COL_WHITE, bg, 1);
        px += pw + 4;
    }
}

static int taskbar_pill_at(int mx, int my, int *which) {
    int H = (int)gfx_h();
    int ty = H - WM_TASKBAR_H;
    if (my < ty + 4 || my >= ty + WM_TASKBAR_H - 4) return 0;
    int sx, sy, sw, sh;
    start_btn_rect(&sx, &sy, &sw, &sh);
    int px = sx + sw + 6;
    int pmax = g_clock_x - 12;
    for (int i = 0; i < g_z_count; i++) {
        window_t *w = &g_windows[g_z_order[i]];
        if (!w->used || !w->visible) continue;
        int pw = 140;
        if (px + pw > pmax) break;
        if (mx >= px && mx < px + pw) { *which = g_z_order[i]; return 1; }
        px += pw + 4;
    }
    return 0;
}

// ----------------------------------------------------------------------
// Main loop
// ----------------------------------------------------------------------
extern int  wm_desktop_handle(int mx, int my, int down);
extern void wm_desktop_context(int mx, int my);

static void draw_desktop_bg(void);

void wm_redraw(void) {
    if (g_global_dirty) {
        // full repaint
        cursor_restore();
        draw_desktop_bg();
        for (int i = 0; i < g_z_count; i++) draw_window(&g_windows[g_z_order[i]]);
        draw_taskbar();
        if (start_menu_visible()) start_menu_draw();
        if (ctx_visible()) ctx_draw();
        g_global_dirty = 0;
    } else {
        // dirty windows
        for (int i = 0; i < g_z_count; i++) {
            window_t *w = &g_windows[g_z_order[i]];
            if (w->used && w->dirty) draw_window(w);
        }
        if (ctx_visible()) ctx_draw();
    }
    cursor_tick();
}

void wm_init(void) {
    for (int i = 0; i < WM_MAX_WINDOWS; i++) g_windows[i].used = 0;
    g_z_count = 0;
    g_focused = -1;
    g_global_dirty = 1;
}

// 10 Hz timer event for animated/clock-driven windows.
static uint64_t last_timer_tick = 0;

static void deliver_timer(void) {
    uint64_t now = pit_ticks();
    if (now - last_timer_tick < 10) return;
    last_timer_tick = now;
    for (int i = 0; i < g_z_count; i++) {
        window_t *w = &g_windows[g_z_order[i]];
        if (!w->used || !w->visible) continue;
        if (w->on_event) {
            wm_msg_t m = { .type = WM_EVT_TIMER };
            w->on_event(w, &m);
        }
    }
}

static int g_left_was_down_on_start = 0;

void wm_main_task(void *arg) {
    g_username = (const char *)arg;
    wm_init();

    extern void apps_register_all(void);
    apps_register_all();

    extern void tour_launch(void);
    tour_launch();

    // pre-paint
    g_global_dirty = 1;
    wm_redraw();

    char clock_buf[16] = "--:--:--";
    uint64_t last_clock = 0;

    int prev_x = g_mouse.x, prev_y = g_mouse.y;
    (void)prev_x; (void)prev_y;
    while (1) {
        int mx = g_mouse.x, my = g_mouse.y;
        int dx = 0, dy = 0;
        int buttons = g_mouse.buttons;

        // -------- context menu first (highest priority modal) --------
        if (ctx_visible()) {
            int went_down = (buttons & 1) && !(prev_buttons & 1);
            int rdown     = (buttons & 2) && !(prev_buttons & 2);
            if (went_down) {
                if (!ctx_click(mx, my)) ctx_close();
                g_global_dirty = 1;
            } else if (rdown) {
                ctx_close();
                g_global_dirty = 1;
            } else {
                ctx_hit(mx, my);
            }
            prev_buttons = buttons;
            task_sleep_ms(16);
            continue;
        }

        // right click on desktop opens the context menu
        if ((buttons & 2) && !(prev_buttons & 2)) {
            int idx = topmost_at(mx, my);
            int H = (int)gfx_h();
            if (idx < 0 && my < H - WM_TASKBAR_H) {
                wm_desktop_context(mx, my);
                g_global_dirty = 1;
                prev_buttons = buttons;
                task_sleep_ms(16);
                continue;
            }
        }

        // -------- start menu hit testing first (modal-ish) --------
        if (start_menu_visible()) {
            int went_down = (buttons & 1) && !(prev_buttons & 1);
            if (went_down) {
                int hit = start_menu_hit(mx, my);
                if (hit) start_menu_click(mx, my);
                else {
                    int sx, sy, sw, sh;
                    start_btn_rect(&sx, &sy, &sw, &sh);
                    if (!(mx >= sx && mx < sx + sw && my >= sy && my < sy + sh))
                        start_menu_toggle();
                }
                g_global_dirty = 1;
            }
        } else {
            // taskbar
            int went_down = (buttons & 1) && !(prev_buttons & 1);
            int sx, sy, sw, sh;
            start_btn_rect(&sx, &sy, &sw, &sh);
            int H = (int)gfx_h();
            int taskbar_top = H - WM_TASKBAR_H;
            if (went_down && mx >= sx && mx < sx + sw &&
                my >= sy && my < sy + sh) {
                start_menu_toggle();
                g_global_dirty = 1;
                g_left_was_down_on_start = 1;
            } else if (went_down && my >= taskbar_top) {
                int which;
                if (taskbar_pill_at(mx, my, &which)) {
                    window_t *w = &g_windows[which];
                    if (w->minimized) { w->minimized = 0; }
                    wm_focus(w);
                    g_global_dirty = 1;
                }
            } else {
                int handled = 0;
                deliver_mouse(mx, my, buttons, prev_buttons, dx, dy, &handled);
                if (!handled && went_down) {
                    if (wm_desktop_handle(mx, my, 1)) g_global_dirty = 1;
                }
            }
        }

        // -------- keyboard goes to focused window --------
        char c;
        while ((c = kbd_poll())) {
            if (g_focused >= 0 && g_windows[g_focused].on_event) {
                wm_msg_t m = { .type = WM_EVT_KEY, .ch = c };
                g_windows[g_focused].on_event(&g_windows[g_focused], &m);
            }
        }

        // -------- 10 Hz timer ticks --------
        deliver_timer();

        // -------- clock (real wall time from CMOS RTC) --------
        uint64_t now = pit_ticks();
        if (now - last_clock >= 100) {
            last_clock = now;
            rtc_time_t t;
            rtc_read(&t);
            ksnprintf(clock_buf, sizeof(clock_buf),
                      "%02d:%02d", t.hour, t.minute);
            taskbar_set_clock(clock_buf);
        }

        // -------- redraw --------
        wm_redraw();

        prev_buttons = buttons;
        (void)dx; (void)dy;
        task_sleep_ms(16);          // ~60 Hz
    }
}

// ----------------------------------------------------------------------
// Default desktop background (teal with shaded vertical stripes).
// ----------------------------------------------------------------------
extern void desktop_draw(void);

static void draw_desktop_bg(void) {
    desktop_draw();
}
