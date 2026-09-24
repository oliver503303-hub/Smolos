// SmolOS user runtime — window API, source-compatible with the
// kernel's wm.h so apps port without changes (see uwm.c).

#ifndef SMOLOS_USER_WM_H
#define SMOLOS_USER_WM_H

#include "kernel.h"

#define WM_MAX_WINDOWS 16
#define WM_TITLE_LEN   40

typedef struct window window_t;

typedef enum {
    WM_EVT_NONE = 0,
    WM_EVT_PAINT,
    WM_EVT_MOUSE_DOWN,
    WM_EVT_MOUSE_UP,
    WM_EVT_MOUSE_MOVE,
    WM_EVT_KEY,
    WM_EVT_CLOSE,
    WM_EVT_TIMER,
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
    int           x, y, w, h;        // outer rect (screen coordinates, kept current by events)
    int           min_w, min_h;
    int           dragging;
    int           drag_dx, drag_dy;
    int           visible;
    int           minimized;
    int           maximized;
    int           saved_x, saved_y, saved_w, saved_h;
    int           focused;
    int           dirty;
    char          title[WM_TITLE_LEN];
    color_t       bg;
    wm_handler_t  on_event;
    void         *user;
    // runtime-private
    int           kid;               // kernel window id
    uint32_t     *fb;
    int           fb_w, fb_h;
    int           cx, cy, cw, ch;    // content rect (screen coordinates)
};

#define WM_TITLE_H   26
#define WM_BORDER    4
#define WM_BTN_W     21
#define WM_BTN_H     21
#define WM_TASKBAR_H 30

window_t *wm_create(const char *title, int x, int y, int w, int h,
                    color_t bg, wm_handler_t on_event, void *user);
void      wm_close(window_t *w);
void      wm_focus(window_t *w);
void      wm_invalidate(window_t *w);
void      wm_invalidate_all(void);
window_t *wm_focused(void);
window_t *wm_find_by_user(const void *user);
int       wm_window_count(void);
window_t *wm_window_at(int idx);
void      wm_get_content_rect(window_t *w, int *cx, int *cy, int *cw, int *ch);
void      wm_set_title(window_t *w, const char *title);
const char *wm_current_user(void);

// Drawing helpers (same look as the kernel's).
void wm_draw_button(int x, int y, int w, int h, const char *label, int pressed);
void wm_draw_field(int x, int y, int w, int h);
void wm_draw_groupbox(int x, int y, int w, int h, const char *label);
void wm_draw_panel_sunken(int x, int y, int w, int h);
void wm_draw_panel_raised(int x, int y, int w, int h);
void wm_draw_titlebar(int x, int y, int w, int h, const char *title, int active);
void wm_draw_separator_h(int x, int y, int w);
void wm_draw_separator_v(int x, int y, int h);

// Dialogs (run by the kernel; the prompt result comes back as an event).
void wm_msgbox(const char *title, const char *body);
typedef void (*wm_input_done_t)(const char *text, void *user);
void wm_prompt(const char *title, const char *prompt,
               const char *initial, wm_input_done_t done, void *user);

// The runtime's event loop; never returns.
void app_run(void) __attribute__((noreturn));
// Program argument (file to open etc.), "" if none.
const char *app_arg(void);

#endif
