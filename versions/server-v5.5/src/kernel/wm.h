// SmolOS window manager — public interface for apps.

#ifndef SMOLOS_WM_H
#define SMOLOS_WM_H

#include "kernel.h"
#include "smolos/abi.h"

#define WM_MAX_WINDOWS 16
#define WM_TITLE_LEN   40

typedef struct window window_t;

// Event types delivered to a window's event handler.
typedef enum {
    WM_EVT_NONE = 0,
    WM_EVT_PAINT,           // window's content area must be repainted
    WM_EVT_MOUSE_DOWN,      // (x, y, button) inside the content area
    WM_EVT_MOUSE_UP,
    WM_EVT_MOUSE_MOVE,
    WM_EVT_KEY,             // (ch) ASCII char or KEY_*
    WM_EVT_CLOSE,           // user clicked the X — return non-zero to keep open
    WM_EVT_TIMER,           // 10 Hz tick, for animated windows
    WM_EVT_FOCUS,
    WM_EVT_BLUR,
} wm_event_t;

typedef struct {
    wm_event_t type;
    int        x, y;
    int        button;
    char       ch;
} wm_msg_t;

typedef int (*wm_handler_t)(window_t *w, wm_msg_t *m);

struct window {
    int           used;
    int           id;
    int           x, y, w, h;        // outer rect including chrome
    int           min_w, min_h;
    int           dragging;
    int           drag_dx, drag_dy;
    int           visible;
    int           minimized;
    int           maximized;
    int           saved_x, saved_y, saved_w, saved_h;
    int           focused;
    int           dirty;             // needs repaint
    char          title[WM_TITLE_LEN];
    color_t       bg;
    wm_handler_t  on_event;
    void         *user;              // per-window app state
};

// Window chrome metrics
// XP-style metrics: 4 px blue frame, 26 px title (30 px including the
// top frame), 21 px round buttons, 30 px taskbar.
#define WM_TITLE_H   26
#define WM_BORDER    4
#define WM_BTN_W     21
#define WM_BTN_H     21
#define WM_TASKBAR_H 30

void      wm_init(void);
window_t *wm_create(const char *title, int x, int y, int w, int h,
                    color_t bg, wm_handler_t on_event, void *user);
void      wm_close(window_t *w);
void      wm_close_all(void);                 // v5.4: Log Off
const char *wm_current_user(void);            // v5.4: the logged-on user ("" at the Welcome screen)
void      wm_focus(window_t *w);
void      wm_invalidate(window_t *w);
void      wm_invalidate_all(void);
window_t *wm_focused(void);
window_t *wm_find_by_user(const void *user);   // live window owning this app state, or 0
int       wm_window_count(void);
window_t *wm_window_at(int idx);
void      wm_get_content_rect(window_t *w, int *cx, int *cy, int *cw, int *ch);
void      wm_redraw(void);
void      wm_main_task(void *arg);
// v4.0: the WM state is touched by the WM task and, through syscalls,
// by process tasks. Recursive for the owner so the WM's own loop can
// hold it while proxy handlers call back in.
void      wm_lock(void);
void      wm_unlock(void);

// v4.0: user-process windows (proc.c). uwin_event is the proxy handler
// the WM calls; the rest are the syscall backends.
int  uwin_event(window_t *w, wm_msg_t *m);
int  proc_win_create(proc_t *p, smol_win_desc_t *d);
int  proc_win_close(proc_t *p, int id);
int  proc_win_flush(proc_t *p, int id);
int  proc_win_title(proc_t *p, int id, const char *title);
int  proc_event_wait(proc_t *p, smol_event_t *out, int block);
int  proc_prompt(proc_t *p, const char *title, const char *label, const char *initial, int token);
int  proc_msgbox(const char *title, const char *body);
int  proc_wait(proc_t *parent, int pid, int *status);
void proc_window_resized(window_t *w);
proc_t *proc_window_owner(const window_t *w);

// Apps register themselves at boot with wm_register_app and become
// available from the Start menu / desktop double-click handler.
typedef void (*app_launcher_t)(void);
typedef struct {
    const char    *name;
    color_t        icon_color;
    app_launcher_t launch;         // in-kernel app: called directly (may be 0)
    const char    *exe;            // v4.0: user program in the app pack (may be 0)
} wm_app_t;
void wm_register_app(const wm_app_t *app);
// Launch an app the right way for its kind: spawn the process, or call
// the kernel launcher. Returns 0 on success.
int  wm_app_launch(const wm_app_t *app);
int  wm_app_count(void);
const wm_app_t *wm_app_at(int i);
const wm_app_t *wm_app_find(const char *name);

// Drawing helpers used by both wm and apps to keep the look consistent.
void wm_draw_button(int x, int y, int w, int h, const char *label, int pressed);
void wm_draw_field(int x, int y, int w, int h);
void wm_draw_groupbox(int x, int y, int w, int h, const char *label);
void wm_draw_panel_sunken(int x, int y, int w, int h);
void wm_draw_panel_raised(int x, int y, int w, int h);
void wm_draw_titlebar(int x, int y, int w, int h, const char *title, int active);
void wm_draw_separator_h(int x, int y, int w);
void wm_draw_separator_v(int x, int y, int h);
// Start-menu hover tracking (called by the WM each tick while open).
// Returns non-zero if the highlight changed and a repaint is needed.
int  start_menu_hover(int x, int y);

// "MessageBox" — modal-ish info popup.
void wm_msgbox(const char *title, const char *body);

// Bring up an Apply/OK/Cancel-style dialog with a 1-line text input.
typedef void (*wm_input_done_t)(const char *text, void *user);
void wm_prompt(const char *title, const char *prompt,
               const char *initial, wm_input_done_t done, void *user);
void wm_prompt_password(const char *title, const char *prompt, wm_input_done_t done, void *user);   // v5.1

// Right-click context menu (one global instance).
void ctx_open(int x, int y);
void ctx_close(void);
int  ctx_visible(void);
void ctx_clear(void);
void ctx_add(const char *label, void (*cb)(void *), void *user);
void ctx_add_separator(void);
void ctx_draw(void);
int  ctx_hit(int x, int y);
int  ctx_click(int x, int y);

#endif
