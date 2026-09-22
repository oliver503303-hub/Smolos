// SmolOS user runtime — windows, events and the application loop.
//
// A user program owns up to SMOL_MAX_WINDOWS_PER_PROC windows. Each is
// a kernel window whose content the program draws into a shared
// back-buffer (mapped by SYS_WIN_CREATE); the kernel blits it whenever
// the desktop repaints. Input arrives through SYS_EVENT_WAIT. The
// application code is the unchanged event-handler style of the
// in-kernel apps: wm_create(handler, state) and a handler switching on
// WM_EVT_*.
//
// Painting model: the app calls wm_invalidate(w); after the current
// event is handled the runtime delivers WM_EVT_PAINT to the handler
// with the gfx target pointed at that window's buffer, then asks the
// kernel to blit (SYS_WIN_FLUSH). The kernel only sends PAINT itself
// when the window was created or resized.

#include "kernel.h"
#include "wm.h"
#include "syscall.h"

void ugfx_set_screen(uint32_t w, uint32_t h);

static window_t g_win[SMOL_MAX_WINDOWS_PER_PROC];
static window_t *g_cur;                   // window whose handler is running
static int g_focused_idx = -1;
static char g_arg[256];
static char g_exe[64];
static int g_screen_w, g_screen_h;
static int g_pending_close;

const char *app_arg(void) { return g_arg; }
const char *wm_current_user(void) { return "user"; }

static void set_target(window_t *w) {
    g_cur = w;
    if (w) ugfx_set_target(w->fb, w->fb_w, w->cx, w->cy, w->cw, w->ch);
    else   ugfx_set_target(0, 0, 0, 0, 0, 0);
}

static void update_rect(window_t *w, int x, int y, int ww, int wh, int cx, int cy, int cw, int ch) {
    w->x = x; w->y = y; w->w = ww; w->h = wh;
    w->cx = cx; w->cy = cy; w->cw = cw; w->ch = ch;
}

window_t *wm_create(const char *title, int x, int y, int w, int h,
                    color_t bg, wm_handler_t on_event, void *user) {
    int slot = -1;
    for (int i = 0; i < SMOL_MAX_WINDOWS_PER_PROC; i++) if (!g_win[i].used) { slot = i; break; }
    if (slot < 0) return 0;
    smol_win_desc_t d; memset(&d, 0, sizeof(d));
    strncpy(d.title, title ? title : "", sizeof(d.title) - 1);
    d.x = x; d.y = y; d.w = w; d.h = h; d.bg = bg;
    d.min_w = 120; d.min_h = 80;
    int id = sys_win_create(&d);
    if (id < 0) return 0;
    window_t *win = &g_win[slot];
    memset(win, 0, sizeof(*win));
    win->used = 1; win->id = slot + 1; win->kid = id;
    win->visible = 1; win->focused = 1;
    win->min_w = d.min_w; win->min_h = d.min_h;
    strncpy(win->title, d.title, WM_TITLE_LEN - 1);
    win->bg = bg; win->on_event = on_event; win->user = user;
    win->fb = (uint32_t *)(uintptr_t)d.fb_va; win->fb_w = d.fb_w; win->fb_h = d.fb_h;
    update_rect(win, d.cx - WM_BORDER, d.cy - WM_BORDER - WM_TITLE_H, w, h, d.cx, d.cy, d.cw, d.chh);
    win->dirty = 1;
    g_focused_idx = slot;
    return win;
}

void wm_close(window_t *w) {
    if (!w || !w->used) return;
    if (w == g_cur) { g_pending_close = 1; return; }   // finish the handler first
    sys_win_close(w->kid);
    w->used = 0; w->on_event = 0; w->user = 0;
}

void wm_focus(window_t *w)      { (void)w; }
void wm_invalidate(window_t *w) { if (w && w->used) w->dirty = 1; }
void wm_invalidate_all(void)    { for (int i = 0; i < SMOL_MAX_WINDOWS_PER_PROC; i++) if (g_win[i].used) g_win[i].dirty = 1; }
window_t *wm_focused(void)      { return (g_focused_idx >= 0 && g_win[g_focused_idx].used) ? &g_win[g_focused_idx] : 0; }
window_t *wm_find_by_user(const void *user) {
    if (!user) return 0;
    for (int i = 0; i < SMOL_MAX_WINDOWS_PER_PROC; i++) if (g_win[i].used && g_win[i].user == user) return &g_win[i];
    return 0;
}
int wm_window_count(void) { int n = 0; for (int i = 0; i < SMOL_MAX_WINDOWS_PER_PROC; i++) if (g_win[i].used) n++; return n; }
window_t *wm_window_at(int idx) {
    int n = 0;
    for (int i = 0; i < SMOL_MAX_WINDOWS_PER_PROC; i++) if (g_win[i].used && n++ == idx) return &g_win[i];
    return 0;
}
void wm_get_content_rect(window_t *w, int *cx, int *cy, int *cw, int *ch) {
    *cx = w->cx; *cy = w->cy; *cw = w->cw; *ch = w->ch;
}
void wm_set_title(window_t *w, const char *title) {
    if (!w || !w->used) return;
    strncpy(w->title, title, WM_TITLE_LEN - 1); w->title[WM_TITLE_LEN - 1] = 0;
    sys_win_title(w->kid, w->title);
}

// ---- drawing helpers (mirror wm.c) ----
void wm_draw_panel_raised(int x, int y, int w, int h) {
    gfx_fill(x, y, w, h, COL_XP_FACE);
    gfx_hline(x, y, w, COL_WHITE); gfx_vline(x, y, h, COL_WHITE);
    gfx_hline(x, y + h - 1, w, COL_GRAY); gfx_vline(x + w - 1, y, h, COL_GRAY);
    gfx_hline(x + 1, y + h - 2, w - 2, COL_XP_FACE_DK); gfx_vline(x + w - 2, y + 1, h - 2, COL_XP_FACE_DK);
}
void wm_draw_panel_sunken(int x, int y, int w, int h) {
    gfx_fill(x, y, w, h, COL_XP_FACE);
    gfx_hline(x, y, w, COL_GRAY); gfx_vline(x, y, h, COL_GRAY);
    gfx_hline(x + 1, y + 1, w - 2, COL_XP_FACE_DK); gfx_vline(x + 1, y + 1, h - 2, COL_XP_FACE_DK);
    gfx_hline(x, y + h - 1, w, COL_WHITE); gfx_vline(x + w - 1, y, h, COL_WHITE);
}
void wm_draw_button(int x, int y, int w, int h, const char *label, int pressed) {
    if (w < 6 || h < 6) return;
    gfx_fill_round(x, y, w, h, 3, COL_XP_BTN_BORDER);
    if (pressed) gfx_fill_round(x + 1, y + 1, w - 2, h - 2, 2, 0xE1DFD9);
    else {
        gfx_gradient_v_round(x + 1, y + 1, w - 2, h - 2, 2, 3, 0xFFFFFF, 0xECEBE5);
        gfx_hline(x + 2, y + h - 3, w - 4, 0xD8D6CE);
        gfx_hline(x + 2, y + h - 2, w - 4, 0xC9C7BE);
    }
    int tw = gfx_text_width(label, 1);
    gfx_text_t(x + (w - tw) / 2 + (pressed ? 1 : 0), y + (h - 8) / 2 + (pressed ? 1 : 0), label, COL_BLACK, 1);
}
void wm_draw_field(int x, int y, int w, int h) { gfx_fill(x, y, w, h, COL_WHITE); gfx_rect(x, y, w, h, COL_XP_FIELD_BRD); }
void wm_draw_groupbox(int x, int y, int w, int h, const char *label) {
    gfx_rect(x, y + 4, w, h - 4, 0xD0D0BF);
    gfx_put_px(x, y + 4, COL_XP_FACE); gfx_put_px(x + w - 1, y + 4, COL_XP_FACE);
    gfx_put_px(x, y + h - 1, COL_XP_FACE); gfx_put_px(x + w - 1, y + h - 1, COL_XP_FACE);
    int tw = gfx_text_width(label, 1) + 6;
    gfx_fill(x + 8, y, tw, 9, COL_XP_FACE);
    gfx_text(x + 11, y, label, 0x0046D5, COL_XP_FACE, 1);
}
void wm_draw_separator_h(int x, int y, int w) { gfx_hline(x, y, w, COL_XP_FACE_DK); gfx_hline(x, y + 1, w, COL_WHITE); }
void wm_draw_separator_v(int x, int y, int h) { gfx_vline(x, y, h, COL_XP_FACE_DK); gfx_vline(x + 1, y, h, COL_WHITE); }
void wm_draw_titlebar(int x, int y, int w, int h, const char *title, int active) {
    color_t a = active ? COL_XP_TITLE_B : COL_XP_INACT_B, b = active ? COL_XP_TITLE_A : COL_XP_INACT_A;
    gfx_gradient_v(x, y, w, h, a, b);
    gfx_text_shadow(x + 8, y + (h - 8) / 2, title, COL_WHITE, COL_XP_BLUE, 1);
}

// ---- dialogs ----
typedef struct { int token; wm_input_done_t done; void *user; } prompt_slot_t;
static prompt_slot_t g_prompts[8];
static int g_next_token = 1;

void wm_msgbox(const char *title, const char *body) { sys_msgbox(title, body); }

void wm_prompt(const char *title, const char *prompt, const char *initial, wm_input_done_t done, void *user) {
    int slot = -1;
    for (int i = 0; i < 8; i++) if (!g_prompts[i].token) { slot = i; break; }
    if (slot < 0) return;
    g_prompts[slot].token = g_next_token++;
    g_prompts[slot].done = done; g_prompts[slot].user = user;
    if (sys_prompt(title, prompt, initial ? initial : "", g_prompts[slot].token) < 0) g_prompts[slot].token = 0;
}

// ---- event loop ----
static void paint_dirty(void) {
    for (int i = 0; i < SMOL_MAX_WINDOWS_PER_PROC; i++) {
        window_t *w = &g_win[i];
        if (!w->used || !w->dirty) continue;
        w->dirty = 0;
        set_target(w);
        if (w->on_event) { wm_msg_t m = { .type = WM_EVT_PAINT, .x = 0, .y = 0, .button = 0, .ch = 0 }; w->on_event(w, &m); }
        set_target(0);
        if (g_pending_close) { g_pending_close = 0; wm_close(w); continue; }
        if (w->used) sys_win_flush(w->kid);
    }
}

static window_t *win_by_kid(int kid) {
    for (int i = 0; i < SMOL_MAX_WINDOWS_PER_PROC; i++) if (g_win[i].used && g_win[i].kid == kid) return &g_win[i];
    return 0;
}

static void dispatch(const smol_event_t *ev) {
    if (ev->type == SMOL_EV_PROMPT_DONE) {
        for (int i = 0; i < 8; i++) {
            if (g_prompts[i].token == ev->token) {
                prompt_slot_t s = g_prompts[i];
                g_prompts[i].token = 0;
                window_t *owner = wm_find_by_user(s.user);
                if (s.user && !owner) return;       // the window closed meanwhile
                set_target(owner);
                if (s.done) s.done(ev->text, s.user);
                set_target(0);
                if (g_pending_close) { g_pending_close = 0; wm_close(owner); }
                return;
            }
        }
        return;
    }
    if (ev->type == SMOL_EV_CHILD_EXIT) return;
    window_t *w = win_by_kid(ev->win);
    if (!w) return;
    if (ev->ww > 0 && ev->wh > 0)                  // an event without geometry keeps the last rect
        update_rect(w, ev->wx, ev->wy, ev->ww, ev->wh, ev->cx, ev->cy, ev->cw, ev->chh);
    wm_msg_t m = { .type = WM_EVT_NONE, .x = ev->x, .y = ev->y, .button = ev->button, .ch = (char)ev->ch };
    switch (ev->type) {
        case SMOL_EV_PAINT:      w->dirty = 1; return;
        case SMOL_EV_MOUSE_DOWN: m.type = WM_EVT_MOUSE_DOWN; break;
        case SMOL_EV_MOUSE_UP:   m.type = WM_EVT_MOUSE_UP;   break;
        case SMOL_EV_MOUSE_MOVE: m.type = WM_EVT_MOUSE_MOVE; break;
        case SMOL_EV_KEY:        m.type = WM_EVT_KEY;        break;
        case SMOL_EV_TIMER:      m.type = WM_EVT_TIMER;      break;
        case SMOL_EV_FOCUS:      m.type = WM_EVT_FOCUS; w->focused = 1; g_focused_idx = (int)(w - g_win); break;
        case SMOL_EV_BLUR:       m.type = WM_EVT_BLUR;  w->focused = 0; break;
        case SMOL_EV_CLOSE:      m.type = WM_EVT_CLOSE;      break;
        default: return;
    }
    set_target(w);
    int r = w->on_event ? w->on_event(w, &m) : 0;
    set_target(0);
    if (m.type == WM_EVT_CLOSE) {
        // The handler freed its state and returned 0: close for real.
        // Non-zero means "keep me open".
        g_pending_close = 0;
        if (r == 0 && w->used) { sys_win_close(w->kid); w->used = 0; w->on_event = 0; w->user = 0; }
        return;
    }
    if (g_pending_close) { g_pending_close = 0; wm_close(w); }
}

// One turn of the event loop: repaint dirty windows, then handle one
// event (waiting for it when block is set). The libc console uses this
// to stay responsive while a text program is busy or reading input.
void app_pump(int block) {
    paint_dirty();
    smol_event_t ev;
    if (sys_event_wait(&ev, block ? 1 : 0) == 1) dispatch(&ev);
}

void app_run(void) {
    for (;;) {
        paint_dirty();
        if (wm_window_count() == 0) sys_exit(0);
        smol_event_t ev;
        if (sys_event_wait(&ev, 1) == 1) dispatch(&ev);
    }
}

// Called by runtime_main (appmain.c, compiled per program) before the
// application's launcher runs.
void app_runtime_init(const char *arg, const char *exe) {
    strncpy(g_arg, arg ? arg : "", sizeof(g_arg) - 1);
    strncpy(g_exe, exe ? exe : "", sizeof(g_exe) - 1);
    smol_sysinfo_t si; memset(&si, 0, sizeof(si));
    sys_sysinfo(&si);
    g_screen_w = si.screen_w > 0 ? si.screen_w : 1024;
    g_screen_h = si.screen_h > 0 ? si.screen_h : 768;
    ugfx_set_screen((uint32_t)g_screen_w, (uint32_t)g_screen_h);
}
