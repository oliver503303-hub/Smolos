// SmolOS Web Browser — window state shared by main.c and paint.c.
#ifndef SMOL_BROWSER_UI_H
#define SMOL_BROWSER_UI_H

#include "kernel.h"
#include "wm.h"
#include "browser.h"

#define TB_H      34                // toolbar
#define SB_H      20                // status bar
#define SCROLL_W  16                // vertical scroll bar

enum { BTN_NONE = 0, BTN_BACK, BTN_FWD, BTN_RELOAD, BTN_HOME, BTN_GO, BTN_LOCK, BTN_ADDR, BTN__N };
enum { FOC_PAGE, FOC_ADDR, FOC_CTL, FOC_LINK };

typedef struct {
    window_t *win;
    doc_t    *doc;
    layout_t  lay;
    int       lay_w;
    char      url[URL_MAX];         // the page shown (with #fragment)
    char      title[128];
    int       secure;               // 0 no, 1 verified HTTPS, 2 HTTPS with an untrusted certificate
    int       scroll;               // page y at the top of the view
    char      addr[URL_MAX];        // address bar text
    int       addr_cur, addr_off, addr_all;
    int       focus;                // FOC_*
    int       focus_ctl;            // control with the keyboard
    int       focus_link;           // link reached with Tab
    int       select_open;          // control index of an open drop-down list, -1
    int       select_hover;
    int       loading;
    char      status[256];
    char      hover[URL_MAX];       // link under the mouse
    int       pressed;              // toolbar button held down
    int       can_back, can_fwd;
    int       drag_thumb, drag_off; // scroll bar thumb dragging
    int       view_source;
} ui_t;
extern ui_t U;

// geometry (content-relative)
typedef struct { int x, y, w, h; } rect_t;
void  ui_view(rect_t *r);                   // the page viewport
rect_t ui_button(int id);                   // toolbar parts
void  ui_scrollbar(rect_t *track, rect_t *thumb);
int   ui_max_scroll(void);

void  paint_window(void);
void  paint_control_label(const control_t *c, char *out, size_t cap);
void  textarea_lines(const control_t *c, int cols, int *starts, int max, int *n);

#endif
