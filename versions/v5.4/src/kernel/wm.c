// SmolOS window manager.
//
// The WM owns the desktop and runs as a kernel task. It samples the
// mouse + keyboard buffers each tick, decides what's under the cursor
// (window chrome, app content, taskbar, start button, etc.), dispatches
// a wm_msg_t to the relevant window handler, and repaints the dirty
// regions. Windows are stored in a Z-ordered array (low index = bottom)
// and "focus" tracks the topmost focused window.
//
// Chrome is XP-style ("Luna"-inspired): blue rounded title bars with a
// red close button, a blue gradient taskbar with a green Start button
// and a light-blue tray, beige dialog faces.

#include "kernel.h"
#include "io.h"
#include "wm.h"
#include "users.h"
#include "session.h"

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


void wm_register_app(const wm_app_t *app) {
    if (g_app_count >= MAX_APPS) return;
    g_apps[g_app_count++] = *app;
}
int wm_app_count(void) { return g_app_count; }
const wm_app_t *wm_app_at(int i) {
    if (i < 0 || i >= g_app_count) return 0;
    return &g_apps[i];
}
// v4.0 ---------------------------------------------------------------
static volatile int   g_wm_lock_depth;
static task_t        *g_wm_lock_owner;

void wm_lock(void) {
    task_t *me = task_current();
    for (;;) {
        uint64_t fl = irq_save_cli();
        if (g_wm_lock_depth == 0 || g_wm_lock_owner == me) {
            g_wm_lock_depth++;
            g_wm_lock_owner = me;
            irq_restore(fl);
            return;
        }
        irq_restore(fl);
        task_sleep_ms(1);
    }
}

void wm_unlock(void) {
    uint64_t fl = irq_save_cli();
    if (g_wm_lock_depth > 0 && --g_wm_lock_depth == 0) g_wm_lock_owner = 0;
    irq_restore(fl);
}

int wm_app_launch(const wm_app_t *app) {
    if (!app) return -1;
    if (app->exe) return session_spawn(app->exe, 0) > 0 ? 0 : -1;   // v5.4: as the logged-on user
    if (app->launch) { app->launch(); return 0; }
    return -1;
}

const wm_app_t *wm_app_find(const char *name) {
    if (!name) return 0;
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

// Mouse-interaction state. Indices into g_windows, -1 when idle. They
// are reset whenever the window they point at is closed so a drag or
// resize can never keep driving a freed slot.
static int prev_buttons = 0;
static int dragging_idx = -1;
static int resizing_idx = -1;

window_t *wm_create(const char *title, int x, int y, int w, int h,
                    color_t bg, wm_handler_t on_event, void *user) {
    int slot = find_free();
    if (slot < 0) return 0;
    window_t *win = &g_windows[slot];
    win->used      = 1;
    win->id        = g_next_id++;
    win->min_w     = 120; win->min_h = 80;
    if (w < win->min_w) w = win->min_w;
    if (h < win->min_h) h = win->min_h;
    win->x         = x; win->y = y;
    win->w         = w; win->h = h;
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
    w->used     = 0;
    w->visible  = 0;
    w->on_event = 0;                        // never dispatch to a dead window
    w->user     = 0;
    if (dragging_idx == idx) dragging_idx = -1;
    if (resizing_idx == idx) resizing_idx = -1;
    if (g_focused == idx) {
        g_focused = (g_z_count > 0) ? g_z_order[g_z_count - 1] : -1;
        if (g_focused >= 0) {
            window_t *nf = &g_windows[g_focused];
            nf->focused = 1;
            nf->dirty = 1;
            if (nf->on_event) {
                wm_msg_t m = { .type = WM_EVT_FOCUS };
                nf->on_event(nf, &m);
            }
        }
    }
    g_global_dirty = 1;
}

// v5.4: Log Off. Every window goes: first politely (the app frees its
// state on WM_EVT_CLOSE), then, for one that refuses (a program's proxy
// window whose program is already gone), without asking.
void wm_close_all(void) {
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < WM_MAX_WINDOWS; i++) {
            window_t *w = &g_windows[i];
            if (!w->used) continue;
            if (pass == 0) { wm_close(w); continue; }
            kprintf("[wm] closing '%s' without asking (log off)\n", w->title);
            w->on_event = 0;
            wm_close(w);
        }
    }
    g_focused = -1;
    g_z_count = 0;
    dragging_idx = resizing_idx = -1;
    g_global_dirty = 1;
}

// Find the live window whose app state pointer is `user`, or 0. Used by
// dialogs that call back into an app: if the app closed meanwhile its
// state is gone and the callback must be dropped.
window_t *wm_find_by_user(const void *user) {
    if (!user) return 0;
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
        if (g_windows[i].used && g_windows[i].user == user) return &g_windows[i];
    return 0;
}

void wm_focus(window_t *w) {
    if (!w || !w->used) return;
    int idx = (int)(w - g_windows);
    if (g_focused >= 0 && g_focused != idx) {
        g_windows[g_focused].focused = 0;
        if (g_windows[g_focused].used && g_windows[g_focused].on_event) {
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
    if (*cw < 0) *cw = 0;
    if (*ch < 0) *ch = 0;
}

// ----------------------------------------------------------------------
// Drawing primitives (shared with apps)
// ----------------------------------------------------------------------
void wm_draw_panel_raised(int x, int y, int w, int h) {
    gfx_fill(x, y, w, h, COL_XP_FACE);
    gfx_hline(x, y, w, COL_WHITE);
    gfx_vline(x, y, h, COL_WHITE);
    gfx_hline(x, y + h - 1, w, COL_GRAY);
    gfx_vline(x + w - 1, y, h, COL_GRAY);
    gfx_hline(x + 1, y + h - 2, w - 2, COL_XP_FACE_DK);
    gfx_vline(x + w - 2, y + 1, h - 2, COL_XP_FACE_DK);
}

void wm_draw_panel_sunken(int x, int y, int w, int h) {
    gfx_fill(x, y, w, h, COL_XP_FACE);
    gfx_hline(x, y, w, COL_GRAY);
    gfx_vline(x, y, h, COL_GRAY);
    gfx_hline(x + 1, y + 1, w - 2, COL_XP_FACE_DK);
    gfx_vline(x + 1, y + 1, h - 2, COL_XP_FACE_DK);
    gfx_hline(x, y + h - 1, w, COL_WHITE);
    gfx_vline(x + w - 1, y, h, COL_WHITE);
}

// Luna push button: rounded dark-blue outline, white-to-beige gradient
// face, darker bottom edge. Pressed = flat darker face, label nudged.
void wm_draw_button(int x, int y, int w, int h, const char *label, int pressed) {
    if (w < 6 || h < 6) return;
    gfx_fill_round(x, y, w, h, 3, COL_XP_BTN_BORDER);
    if (pressed) {
        gfx_fill_round(x + 1, y + 1, w - 2, h - 2, 2, 0xE1DFD9);
    } else {
        gfx_gradient_v_round(x + 1, y + 1, w - 2, h - 2, 2, 3, 0xFFFFFF, 0xECEBE5);
        gfx_hline(x + 2, y + h - 3, w - 4, 0xD8D6CE);
        gfx_hline(x + 2, y + h - 2, w - 4, 0xC9C7BE);
    }
    int tw = gfx_text_width(label, 1);
    int tx = x + (w - tw) / 2 + (pressed ? 1 : 0);
    int ty = y + (h - 8) / 2 + (pressed ? 1 : 0);
    gfx_text_t(tx, ty, label, COL_BLACK, 1);
}

// XP edit control: white with a single steel-blue border.
void wm_draw_field(int x, int y, int w, int h) {
    gfx_fill(x, y, w, h, COL_WHITE);
    gfx_rect(x, y, w, h, COL_XP_FIELD_BRD);
}

// XP group box: rounded light border, blue caption.
void wm_draw_groupbox(int x, int y, int w, int h, const char *label) {
    gfx_rect(x, y + 4, w, h - 4, 0xD0D0BF);
    gfx_put_px(x, y + 4, COL_XP_FACE);
    gfx_put_px(x + w - 1, y + 4, COL_XP_FACE);
    gfx_put_px(x, y + h - 1, COL_XP_FACE);
    gfx_put_px(x + w - 1, y + h - 1, COL_XP_FACE);
    int tw = gfx_text_width(label, 1) + 6;
    gfx_fill(x + 8, y, tw, 9, COL_XP_FACE);
    gfx_text(x + 11, y, label, 0x0046D5, COL_XP_FACE, 1);
}

void wm_draw_separator_h(int x, int y, int w) {
    gfx_hline(x, y, w, COL_XP_FACE_DK);
    gfx_hline(x, y + 1, w, COL_WHITE);
}
void wm_draw_separator_v(int x, int y, int h) {
    gfx_vline(x, y, h, COL_XP_FACE_DK);
    gfx_vline(x + 1, y, h, COL_WHITE);
}

// Title-bar gradient: three bands (bright top highlight, main body,
// darker bottom lip) so it reads like the classic glossy blue bar.
static void luna_title_gradient(int x, int y, int w, int h, int active, int round_top) {
    color_t a = active ? COL_XP_TITLE_B : COL_XP_INACT_B;
    color_t b = active ? COL_XP_TITLE_A : COL_XP_INACT_A;
    color_t c = active ? COL_XP_TITLE_C : COL_XP_INACT_A;
    int top = h / 3;
    if (round_top) {
        gfx_gradient_v_round(x, y, w, top, 6, 1, a, b);
    } else {
        gfx_gradient_v(x, y, w, top, a, b);
    }
    gfx_gradient_v(x, y + top, w, h - top - 3, b, b);
    gfx_gradient_v(x, y + h - 3, w, 3, b, c);
}

void wm_draw_titlebar(int x, int y, int w, int h, const char *title, int active) {
    luna_title_gradient(x, y, w, h, active, 0);
    gfx_text_shadow(x + 8, y + (h - 8) / 2, title, COL_WHITE, COL_XP_BLUE, 1);
}

// ----------------------------------------------------------------------
// Window chrome layout
// ----------------------------------------------------------------------
// Buttons sit inside the title bar, right-aligned: [_] [[]] [X].
static void chrome_btn_rects(window_t *w, int *cx, int *cy,
                             int *mx, int *my, int *xx, int *xy, int sz) {
    int right = w->x + w->w - WM_BORDER - 2;
    *cx = right - sz;                       // close
    *cy = w->y + WM_BORDER + (WM_TITLE_H - sz) / 2;
    *mx = *cx - sz - 2;                     // maximize
    *my = *cy;
    *xx = *mx - sz;                         // minimize (min/max touch)
    *xy = *cy;
}

static void draw_round_button(int x, int y, int sz, color_t face, color_t face_dk, int active) {
    color_t outline = active ? COL_WHITE : 0xDDE6F5;
    gfx_fill_round(x, y, sz, sz, 3, outline);
    gfx_gradient_v_round(x + 1, y + 1, sz - 2, sz - 2, 3, 3, face, face_dk);
}

static void draw_window(window_t *w) {
    w->dirty = 0;                 // cleared first: see wm_redraw()
    if (!w->visible || w->minimized) return;
    int active = w->focused;
    color_t frame = active ? COL_XP_FRAME : COL_XP_INACT_FRAME;

    // Frame: rounded top, square bottom.
    int cap_h = WM_BORDER + WM_TITLE_H;
    gfx_fill_round(w->x, w->y, w->w, cap_h + 6, 7, frame);
    gfx_fill(w->x, w->y + cap_h, w->w, w->h - cap_h, frame);
    // Title gradient inset 1 px from the frame edge, rounded at the top.
    luna_title_gradient(w->x + 1, w->y + 1, w->w - 2, cap_h - 1, active, 1);
    // Subtle inner highlight on the left/right frame edges.
    gfx_vline(w->x + 1, w->y + cap_h, w->h - cap_h - 1, active ? COL_XP_FRAME_LT : 0x9DB5EE);
    gfx_vline(w->x + w->w - 2, w->y + cap_h, w->h - cap_h - 1, active ? COL_XP_FRAME_LT : 0x9DB5EE);
    gfx_hline(w->x + 1, w->y + w->h - 2, w->w - 2, active ? COL_XP_FRAME_LT : 0x9DB5EE);

    // Title text (bold, shadowed), clipped so it never runs under the buttons.
    int sz = WM_BTN_W;
    int cx, cy, mx, my, xx, xy;
    chrome_btn_rects(w, &cx, &cy, &mx, &my, &xx, &xy, sz);
    int tx = w->x + WM_BORDER + 6;
    int ty = w->y + WM_BORDER + (WM_TITLE_H - 8) / 2;
    int maxw = xx - tx - 6;
    if (maxw > 0) {
        int n = maxw / 8;
        char clipped[WM_TITLE_LEN];
        int i = 0;
        for (; w->title[i] && i < n && i < WM_TITLE_LEN - 1; i++) clipped[i] = w->title[i];
        clipped[i] = 0;
        gfx_text_t(tx + 1, ty + 1, clipped, COL_XP_BLUE, 1);
        gfx_text_bold(tx, ty, clipped, COL_WHITE, 1);
    }

    // Buttons: minimize + maximize in blue, close in red.
    color_t bf   = active ? COL_XP_BTN_BLUE : 0x8FA8E8;
    color_t bfdk = active ? COL_XP_BTN_BLUE_DK : 0x6C88D0;
    draw_round_button(xx, xy, sz, bf, bfdk, active);
    gfx_fill(xx + 6, xy + sz - 8, 8, 3, COL_WHITE);                  // _
    draw_round_button(mx, my, sz, bf, bfdk, active);
    gfx_rect(mx + 5, my + 5, sz - 10, sz - 10, COL_WHITE);           // []
    gfx_fill(mx + 5, my + 5, sz - 10, 3, COL_WHITE);
    color_t cf   = active ? COL_XP_CLOSE : 0xC98C7A;
    color_t cfdk = active ? COL_XP_CLOSE_DK : 0xA86A58;
    draw_round_button(cx, cy, sz, cf, cfdk, active);
    for (int i = 0; i < 9; i++) {                                    // X (2 px thick)
        gfx_fill(cx + 6 + i, cy + 6 + i, 2, 1, COL_WHITE);
        gfx_fill(cx + 6 + i, cy + 14 - i, 2, 1, COL_WHITE);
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

    int sz = WM_BTN_W;
    int cx, cy, mx, my, xx, xy;
    chrome_btn_rects(w, &cx, &cy, &mx, &my, &xx, &xy, sz);
    if (x >= cx && x < cx + sz && y >= cy && y < cy + sz) return HIT_CLOSE;
    if (x >= mx && x < mx + sz && y >= my && y < my + sz) return HIT_MAXIMIZE;
    if (x >= xx && x < xx + sz && y >= xy && y < xy + sz) return HIT_MINIMIZE;

    // bottom-right resize gripper (checked before the title so a tiny
    // window still exposes it)
    if (!w->maximized &&
        x >= w->x + w->w - 14 && x < w->x + w->w &&
        y >= w->y + w->h - 14 && y < w->y + w->h) return HIT_RESIZE_BR;

    int title_top = w->y;
    if (y >= title_top && y < title_top + WM_BORDER + WM_TITLE_H) return HIT_TITLE;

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

static void toggle_maximize(window_t *w) {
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
    proc_window_resized(w);
}

// ----------------------------------------------------------------------
// Event delivery
// ----------------------------------------------------------------------
static void deliver_mouse(int x, int y, int buttons, int prev_buttons_,
                          int *handled) {
    int went_down = (buttons & 1) && !(prev_buttons_ & 1);
    int went_up   = !(buttons & 1) && (prev_buttons_ & 1);
    int rdown     = (buttons & 2) && !(prev_buttons_ & 2);

    // Currently dragging?
    if (dragging_idx >= 0) {
        window_t *w = &g_windows[dragging_idx];
        if ((buttons & 1) && w->used) {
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
        if ((buttons & 1) && w->used) {
            int nw = x - w->x;
            int nh = y - w->y;
            if (nw < w->min_w) nw = w->min_w;
            if (nh < w->min_h) nh = w->min_h;
            if (nw != w->w || nh != w->h) {
                w->w = nw;
                w->h = nh;
                w->dirty = 1;
                g_global_dirty = 1;
            }
        } else {
            proc_window_resized(w);      // v4.0: user windows repaint for the new size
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
                if (!w->maximized) {
                    dragging_idx = hi_idx;
                    w->drag_dx = x - w->x;
                    w->drag_dy = y - w->y;
                }
                break;
            case HIT_CLOSE:
                wm_close(w);
                break;
            case HIT_MAXIMIZE:
                toggle_maximize(w);
                break;
            case HIT_MINIMIZE:
                w->minimized = 1; w->dirty = 1; g_global_dirty = 1;
                // Hand focus to the next visible window so keyboard
                // input doesn't keep flowing into a hidden one.
                for (int i = g_z_count - 1; i >= 0; i--) {
                    window_t *o = &g_windows[g_z_order[i]];
                    if (o->used && o->visible && !o->minimized) { wm_focus(o); break; }
                }
                break;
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

#define START_W    108
#define TRAY_W     112
#define PILL_W     150
#define PILL_GAP   3
#define PILL_H     22

static int start_btn_rect(int *x, int *y, int *w, int *h) {
    int H = (int)gfx_h();
    *x = 0; *y = H - WM_TASKBAR_H + 1; *w = START_W; *h = WM_TASKBAR_H - 2;
    return 1;
}

static int g_clock_x, g_clock_y, g_clock_w, g_clock_h;
static int g_start_pressed = 0;
static char g_clock_str[16] = "--:-- --";

void taskbar_set_clock(const char *s) {
    gfx_fill(g_clock_x, g_clock_y, g_clock_w, g_clock_h, COL_XP_TRAY);
    int tw = gfx_text_width(s, 1);
    gfx_text(g_clock_x + (g_clock_w - tw) / 2, g_clock_y + (g_clock_h - 8) / 2,
             s, COL_WHITE, COL_XP_TRAY, 1);
}

static void draw_start_button(int pressed) {
    int sx, sy, sw, sh;
    start_btn_rect(&sx, &sy, &sw, &sh);
    // Green pill whose left corners hang off-screen (clipped) so only
    // the right end is rounded.
    color_t a = pressed ? COL_XP_START_B : COL_XP_START_HL;
    color_t b = pressed ? COL_XP_START_DK : COL_XP_START_B;
    gfx_fill_round(sx - 10, sy, sw + 10, sh, 8, COL_XP_START_DK);
    gfx_gradient_v_round(sx - 10, sy + 1, sw + 8, sh - 2, 8, 3, a, b);
    // Small "S" orb logo.
    int ox = sx + 8, oy = sy + (sh - 18) / 2;
    gfx_fill_round(ox, oy, 18, 18, 8, COL_WHITE);
    gfx_gradient_v_round(ox + 1, oy + 1, 16, 16, 7, 3, 0x5FB3FF, 0x1A5CD8);
    gfx_text_t(ox + 5, oy + 5, "S", COL_WHITE, 1);
    // "start" label, bold, 2x, white with dark shadow.
    int lx = ox + 24, ly = sy + (sh - 16) / 2 + (pressed ? 1 : 0);
    gfx_text_t(lx + 1, ly + 1, "start", COL_XP_START_DK, 2);
    gfx_text_bold(lx, ly, "start", COL_WHITE, 2);
}

static void draw_taskbar(void) {
    int W = (int)gfx_w(), H = (int)gfx_h();
    int ty = H - WM_TASKBAR_H;
    // Blue gradient bar with a bright top line.
    gfx_hline(0, ty, W, COL_XP_TASKBAR_HL);
    gfx_gradient_v(0, ty + 1, W, WM_TASKBAR_H / 2, COL_XP_TASKBAR_B, COL_XP_TASKBAR_A);
    gfx_gradient_v(0, ty + 1 + WM_TASKBAR_H / 2, W, WM_TASKBAR_H - 1 - WM_TASKBAR_H / 2,
                   COL_XP_TASKBAR_A, COL_XP_TASKBAR_C);

    draw_start_button(g_start_pressed || start_menu_visible());

    // System tray: lighter blue block with a divider on its left.
    int trx = W - TRAY_W;
    gfx_fill(trx, ty + 1, TRAY_W, WM_TASKBAR_H - 1, COL_XP_TRAY);
    gfx_vline(trx, ty + 1, WM_TASKBAR_H - 1, COL_XP_TRAY_DK);
    gfx_vline(trx + 1, ty + 1, WM_TASKBAR_H - 1, 0x4FB2FF);
    gfx_hline(trx, ty, TRAY_W, COL_XP_TASKBAR_HL);
    gfx_image_draw(trx + 8, ty + (WM_TASKBAR_H - 16) / 2, &icon_network_16);
    g_clock_x = trx + 30; g_clock_w = TRAY_W - 34;
    g_clock_y = ty + 1;   g_clock_h = WM_TASKBAR_H - 1;
    taskbar_set_clock(g_clock_str);

    // Window pills between Start and tray.
    int sx, sy, sw, sh;
    start_btn_rect(&sx, &sy, &sw, &sh);
    int px = sx + sw + 8;
    int py = ty + (WM_TASKBAR_H - PILL_H) / 2;
    int pmax = trx - 6;
    for (int i = 0; i < g_z_count; i++) {
        window_t *w = &g_windows[g_z_order[i]];
        if (!w->used || !w->visible) continue;
        if (px + PILL_W > pmax) break;
        int down = w->focused && !w->minimized;
        color_t face = down ? COL_XP_PILL_DN : COL_XP_PILL;
        gfx_fill_round(px, py, PILL_W, PILL_H, 3, down ? 0x163F8C : 0x2A66D8);
        gfx_gradient_v_round(px + 1, py + 1, PILL_W - 2, PILL_H - 2, 3, 3,
                             down ? face : COL_XP_PILL_HL, face);
        gfx_text_clip(px + 8, py + (PILL_H - 8) / 2, PILL_W - 16,
                      w->title, COL_WHITE, face, 1);
        px += PILL_W + PILL_GAP;
    }
}

static int taskbar_pill_at(int mx, int my, int *which) {
    int W = (int)gfx_w(), H = (int)gfx_h();
    int ty = H - WM_TASKBAR_H;
    int py = ty + (WM_TASKBAR_H - PILL_H) / 2;
    if (my < py || my >= py + PILL_H) return 0;
    int sx, sy, sw, sh;
    start_btn_rect(&sx, &sy, &sw, &sh);
    int px = sx + sw + 8;
    int pmax = W - TRAY_W - 6;
    for (int i = 0; i < g_z_count; i++) {
        window_t *w = &g_windows[g_z_order[i]];
        if (!w->used || !w->visible) continue;
        if (px + PILL_W > pmax) break;
        if (mx >= px && mx < px + PILL_W) { *which = g_z_order[i]; return 1; }
        px += PILL_W + PILL_GAP;
    }
    return 0;
}

// ----------------------------------------------------------------------
// Main loop
// ----------------------------------------------------------------------
extern int  wm_desktop_handle(int mx, int my, int down);
extern void wm_desktop_context(int mx, int my);
extern void desktop_draw(void);

void wm_redraw(void) {
    if (g_global_dirty) {
        // full repaint. The flag is cleared *before* drawing: a process
        // task may call wm_invalidate() (SYS_WIN_FLUSH) while this runs,
        // and clearing afterwards would silently drop that request
        // (v4.1: text programs lost their last screen update that way).
        g_global_dirty = 0;
        cursor_restore();
        desktop_draw();
        for (int i = 0; i < g_z_count; i++) draw_window(&g_windows[g_z_order[i]]);
        draw_taskbar();
        if (start_menu_visible()) start_menu_draw();
        if (ctx_visible()) ctx_draw();
    } else {
        // dirty windows only. Hide the cursor first so the save-under
        // buffer can't capture (and later restore) stale pixels.
        int any = 0;
        for (int i = 0; i < g_z_count; i++)
            if (g_windows[g_z_order[i]].used && g_windows[g_z_order[i]].dirty) any = 1;
        if (any) {
            cursor_restore();
            for (int i = 0; i < g_z_count; i++) {
                window_t *w = &g_windows[g_z_order[i]];
                if (w->used && w->dirty) draw_window(w);
            }
            if (start_menu_visible()) start_menu_draw();
            if (ctx_visible()) ctx_draw();
        } else if (ctx_visible()) {
            cursor_restore();
            ctx_draw();
        }
    }
    cursor_tick();
}

void wm_init(void) {
    for (int i = 0; i < WM_MAX_WINDOWS; i++) g_windows[i].used = 0;
    g_z_count = 0;
    g_focused = -1;
    g_global_dirty = 1;
    dragging_idx = resizing_idx = -1;
}

// 10 Hz timer event for animated/clock-driven windows.
static uint64_t last_timer_tick = 0;

static void deliver_timer(void) {
    uint64_t now = pit_ticks();
    if (now - last_timer_tick < 10) return;
    last_timer_tick = now;
    // Iterate over a snapshot of the z-order: a handler may close its
    // own (or another) window, which shifts g_z_order underneath us.
    int snap[WM_MAX_WINDOWS];
    int n = g_z_count;
    for (int i = 0; i < n; i++) snap[i] = g_z_order[i];
    for (int i = 0; i < n; i++) {
        window_t *w = &g_windows[snap[i]];
        if (!w->used || !w->visible) continue;
        if (w->on_event) {
            wm_msg_t m = { .type = WM_EVT_TIMER };
            w->on_event(w, &m);
        }
    }
}

static void format_clock(char *buf, size_t cap) {
    rtc_time_t t;
    rtc_read(&t);
    int h12 = t.hour % 12;
    if (h12 == 0) h12 = 12;
    ksnprintf(buf, cap, "%d:%02d %s", h12, t.minute, t.hour < 12 ? "AM" : "PM");
}

extern volatile uint64_t g_wm_heartbeat;

// Deliver WM_EVT_MOUSE_MOVE to the focused window when the pointer moved
// while over its content area, or while a button is held (so drags that
// leave the window keep reporting). Apps that don't care ignore it.
static void deliver_move(int mx, int my, int buttons) {
    if (g_focused < 0) return;
    window_t *w = &g_windows[g_focused];
    if (!w->used || !w->visible || w->minimized || !w->on_event) return;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int inside = mx >= cx && mx < cx + cw && my >= cy && my < cy + ch;
    if (!inside && !(buttons & 1)) return;
    wm_msg_t m = { .type = WM_EVT_MOUSE_MOVE, .x = mx, .y = my, .button = buttons };
    w->on_event(w, &m);
}

static void desktop_loop(void);

// v5.4: the WM task alternates between the Welcome screen (nobody is
// logged on; logon.c) and a desktop session for the account that logged
// on, until Log Off (session.c). `arg` is the account first-boot Setup
// just made: it is logged on without asking, once.
void wm_main_task(void *arg) {
    const char *auto_name = (const char *)arg;
    wm_init();

    extern void apps_register_all(void);
    apps_register_all();

    extern void tour_launch(void);
    extern void start_menu_reset(void);
    for (;;) {
        uint32_t uid = logon_run(auto_name);
        auto_name = 0;
        session_begin(uid);
        start_menu_reset();
        tour_launch();
        g_global_dirty = 1;
        wm_redraw();
        desktop_loop();
        session_end();
        start_menu_reset();
        if (ctx_visible()) ctx_close();
    }
}

static void desktop_loop(void) {
    uint64_t last_clock = 0;
    int prev_x = g_mouse.x, prev_y = g_mouse.y;

    while (!session_logoff_requested()) {
        g_wm_heartbeat++;
        // v4.0: finish off exited processes (close their windows, free
        // their memory). Runs here so every WM data-structure change
        // happens on this task.
        proc_reap();
        // Snapshot the mouse once per tick under cli: the IRQ handler
        // updates g_mouse concurrently, and mixing old/new x/y/buttons
        // within a single pass produced phantom clicks at stale
        // coordinates.
        uint64_t fl = irq_save_cli();
        int mx = g_mouse.x, my = g_mouse.y;
        int buttons = g_mouse.buttons;
        irq_restore(fl);
        int moved = (mx != prev_x || my != prev_y);
        prev_x = mx; prev_y = my;
        int went_down = (buttons & 1) && !(prev_buttons & 1);
        int went_up   = !(buttons & 1) && (prev_buttons & 1);
        int rdown     = (buttons & 2) && !(prev_buttons & 2);
        int H = (int)gfx_h();

        // -------- context menu first (highest priority modal) --------
        if (ctx_visible()) {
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
            wm_redraw();
            task_sleep_ms(16);
            continue;
        }

        // right click on desktop opens the context menu
        if (rdown && !start_menu_visible()) {
            int idx = topmost_at(mx, my);
            if (idx < 0 && my < H - WM_TASKBAR_H) {
                wm_desktop_context(mx, my);
                g_global_dirty = 1;
                prev_buttons = buttons;
                wm_redraw();
                task_sleep_ms(16);
                continue;
            }
        }

        int sx, sy, sw, sh;
        start_btn_rect(&sx, &sy, &sw, &sh);
        int on_start = (mx >= sx && mx < sx + sw && my >= sy && my < sy + sh);

        // -------- start menu (modal-ish) --------
        if (start_menu_visible()) {
            if (start_menu_hover(mx, my)) g_global_dirty = 1;
            if (went_down) {
                if (start_menu_hit(mx, my)) {
                    start_menu_click(mx, my);
                } else {
                    start_menu_toggle();          // click outside closes
                    // A click on the Start button itself just closes;
                    // anything else falls through next tick as normal.
                }
                g_global_dirty = 1;
            }
        } else {
            int taskbar_top = H - WM_TASKBAR_H;
            if (went_down && on_start) {
                start_menu_toggle();
                g_global_dirty = 1;
            } else if (went_down && my >= taskbar_top) {
                int which;
                if (taskbar_pill_at(mx, my, &which)) {
                    window_t *w = &g_windows[which];
                    if (w->used) {
                        if (w->minimized) {
                            w->minimized = 0;
                            wm_focus(w);
                        } else if (w->focused) {
                            // XP behaviour: clicking the active window's
                            // pill minimizes it.
                            w->minimized = 1;
                            w->dirty = 1;
                            for (int i = g_z_count - 1; i >= 0; i--) {
                                window_t *o = &g_windows[g_z_order[i]];
                                if (o->used && o->visible && !o->minimized) { wm_focus(o); break; }
                            }
                        } else {
                            wm_focus(w);
                        }
                        g_global_dirty = 1;
                    }
                }
            } else {
                int handled = 0;
                deliver_mouse(mx, my, buttons, prev_buttons, &handled);
                if (!handled && went_down && my < taskbar_top) {
                    if (wm_desktop_handle(mx, my, 1)) g_global_dirty = 1;
                }
                if (moved && dragging_idx < 0 && resizing_idx < 0)
                    deliver_move(mx, my, buttons);
            }
        }
        (void)went_up;

        // -------- keyboard goes to focused window --------
        char c;
        while ((c = kbd_poll())) {
            if (start_menu_visible() && c == KEY_ESC) {
                start_menu_toggle();
                g_global_dirty = 1;
                continue;
            }
            if (g_focused >= 0 && g_windows[g_focused].used &&
                g_windows[g_focused].on_event) {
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
            char fresh[16];
            format_clock(fresh, sizeof(fresh));
            if (strcmp(fresh, g_clock_str) != 0) {
                strcpy(g_clock_str, fresh);
                if (!g_global_dirty) {
                    // Repaint just the clock; lift the cursor first in
                    // case it overlaps the tray.
                    cursor_restore();
                    taskbar_set_clock(g_clock_str);
                    g_mouse.dirty = 1;
                }
            }
        }

        // -------- redraw --------
        wm_redraw();
        prev_buttons = buttons;
        task_sleep_ms(16);          // ~60 Hz
    }
}

const char *wm_current_user(void) { return session_user(); }
