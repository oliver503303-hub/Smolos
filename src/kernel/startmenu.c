// SmolOS — XP-style two-column Start menu.
//
//   +----------------------------------------+
//   | [pic]  user                            |  header (blue gradient)
//   +--------------------+-------------------+
//   | pinned programs    | My Documents      |  left: white
//   | (32 px icons)      | My Computer       |  right: pale blue
//   |                    | Control Panel     |
//   |                    | Games          >  |
//   | ------------------ | Help and Support  |
//   | All Programs    >  | Search / Run...   |
//   +--------------------+-------------------+
//   |            [Log Off]  [Turn Off]       |  footer (blue gradient)
//   +----------------------------------------+
//
// Submenus (All Programs, Games, My Recent Documents) cascade to the
// right as plain white popup menus. The WM calls start_menu_hover()
// every tick while the menu is open so rows highlight on mouse-over,
// start_menu_hit()/start_menu_click() on button-down.

#include "kernel.h"
#include "wm.h"
#include "vfs.h"
#include "session.h"

#define SM_W          392
#define SM_HEAD_H     58
#define SM_FOOT_H     34
#define SM_LEFT_W     196
#define SM_ROW_L      36        // left column row (32 px icon)
#define SM_ROW_R      26        // right column row (16 px icon)
#define SM_PAD        4
#define SUB_W         210
#define SUB_ROW_H     24
#define SM_MAX_ITEMS  32
#define SUB_MAX_ITEMS 32

typedef enum { K_APP, K_SUB, K_DOC, K_SYS, K_SEP } kind_t;

typedef struct {
    const char       *label;
    kind_t            kind;
    const char       *target;      // app name / submenu id / system verb / file
    const smol_img_t *icon;
} sm_entry_t;

// Left column: pinned programs.
static const sm_entry_t left_items[] = {
    {"Terminal",     K_APP, "Terminal",    &icon_terminal_32},
    {"Web Browser",  K_APP, "WebBrowser",  &icon_browser_32},
    {"Notepad",      K_APP, "Notepad",     &icon_notepad_32},
    {"Paint",        K_APP, "Paint",       &icon_paint_32},
    {"WordPad",      K_APP, "WordPad",     &icon_wordpad_32},
    {"Calculator",   K_APP, "Calculator",  &icon_calculator_32},
    {"Minesweeper",  K_APP, "Minesweeper", &icon_minesweeper_32},
    {0,              K_SEP, 0, 0},
    {"All Programs", K_SUB, "programs",    0},
};
#define LEFT_N ((int)(sizeof(left_items) / sizeof(left_items[0])))

// Right column: places + system.
static const sm_entry_t right_items[] = {
    {"My Documents",        K_SYS, "mydocs",       &icon_mydocs_16},
    {"Recent Documents",    K_SUB, "docs",         &icon_mydocs_16},
    {"My Computer",         K_APP, "Explorer",     &icon_mycomputer_16},
    {"Network",             K_APP, "Network",      &icon_network_16},
    {0,                     K_SEP, 0, 0},
    {"Control Panel",       K_APP, "ControlPanel", &icon_controlpanel_16},
    {"Games",               K_SUB, "games",        &icon_games_16},
    {0,                     K_SEP, 0, 0},
    {"Help and Support",    K_APP, "Help",         &icon_help_16},
    {"Search",              K_APP, "Find",         &icon_search_16},
    {"Run...",              K_APP, "Run",          &icon_run_16},
};
#define RIGHT_N ((int)(sizeof(right_items) / sizeof(right_items[0])))

static const sm_entry_t programs_menu[] = {
    {"Web Browser",    K_APP, "WebBrowser",    &icon_browser_16},
    {"Notepad",        K_APP, "Notepad",       &icon_notepad_16},
    {"WordPad",        K_APP, "WordPad",       &icon_wordpad_16},
    {"Calculator",     K_APP, "Calculator",    &icon_calculator_16},
    {"Paint",          K_APP, "Paint",         &icon_paint_16},
    {"Terminal",       K_APP, "Terminal",      &icon_terminal_16},
    {"Command Prompt", K_APP, "DOSPrompt",     &icon_terminal_16},
    {"Explorer",       K_APP, "Explorer",      &icon_mycomputer_16},
    {"Files",          K_APP, "Files",         &icon_mydocs_16},
    {"Clock",          K_APP, "Clock",         &icon_clock_16},
    {"Charmap",        K_APP, "Charmap",       0},
    {"Image Viewer",   K_APP, "ImageViewer",   0},
    {"Music Box",      K_APP, "MusicBox",      0},
    {"Volume",         K_APP, "Volume",        0},
    {"Task Manager",   K_APP, "TaskManager",   0},
    {"System Monitor", K_APP, "SystemMonitor", 0},
    {"System Info",    K_APP, "SystemInfo",    0},
    {"PCI Inspector",  K_APP, "PCIInspector",  0},
    {"Network",        K_APP, "Network",       &icon_network_16},
    {"Tour",           K_APP, "Tour",          &icon_help_16},
    {0,                K_SEP, 0, 0},
    {"Hello (process)", K_APP, "Hello",        0},
    {"Crash Test",     K_APP, "CrashTest",     0},
    {0,                K_SEP, 0, 0},
    {"Games",          K_SUB, "games",         &icon_games_16},
};
#define PROGRAMS_N ((int)(sizeof(programs_menu) / sizeof(programs_menu[0])))

static const sm_entry_t games_menu[] = {
    {"Minesweeper",  K_APP, "Minesweeper", &icon_minesweeper_16},
    {"Solitaire",    K_APP, "Solitaire",   &icon_solitaire_16},
    {"Tetris",       K_APP, "Tetris",      0},
    {"Snake",        K_APP, "Snake",       0},
    {"Reversi",      K_APP, "Reversi",     0},
    {"Pong",         K_APP, "Pong",        0},
    {"Tic-Tac-Toe",  K_APP, "TicTacToe",   0},
    {"Breakout",     K_APP, "Breakout",    0},
    {"Game of Life", K_APP, "Life",        0},
    {"Memory Match", K_APP, "MemoryMatch", 0},
    {"Maze",         K_APP, "Maze",        0},
};
#define GAMES_N ((int)(sizeof(games_menu) / sizeof(games_menu[0])))

// "My Recent Documents" is built from the user's Documents folder on open
// (v5.4: it listed C:\ before there were homes).
static sm_entry_t g_docs_menu[SUB_MAX_ITEMS];
static char       g_docs_names[SUB_MAX_ITEMS][FS_MAX_NAME];
static int        g_docs_n = 0;
static char       g_docs_dir[VFS_PATH_MAX];

// ----------------------------------------------------------------------
// State
// ----------------------------------------------------------------------
static int g_visible = 0;
static int g_hover_col = -1;      // 0 = left, 1 = right, 2 = submenu, 3 = footer
static int g_hover_idx = -1;
static const sm_entry_t *g_sub = 0;   // open submenu, or 0
static int g_sub_n = 0;
static int g_sub_anchor_col = -1;     // which column row opened it
static int g_sub_anchor_idx = -1;

int start_menu_visible(void) { return g_visible; }

static void build_docs_menu(void) {
    session_default_dir(g_docs_dir, sizeof(g_docs_dir));
    g_docs_n = 0;
    vfs_dirent_t d;
    for (uint32_t i = 0; g_docs_n < SUB_MAX_ITEMS && vfs_readdir(g_docs_dir, i, &d) == 0; i++) {
        if (d.is_dir || strlen(d.name) >= FS_MAX_NAME) continue;
        strncpy(g_docs_names[g_docs_n], d.name, FS_MAX_NAME - 1);
        g_docs_names[g_docs_n][FS_MAX_NAME - 1] = 0;
        g_docs_menu[g_docs_n].label  = g_docs_names[g_docs_n];
        g_docs_menu[g_docs_n].kind   = K_DOC;
        g_docs_menu[g_docs_n].target = g_docs_names[g_docs_n];
        g_docs_menu[g_docs_n].icon   = &icon_notepad_16;
        g_docs_n++;
    }
    if (g_docs_n == 0) {
        g_docs_menu[0].label = "(empty)";
        g_docs_menu[0].kind = K_SEP;
        g_docs_menu[0].target = 0;
        g_docs_menu[0].icon = 0;
        g_docs_n = 1;
    }
}

// v5.4: a new session starts with the menu closed.
void start_menu_reset(void) {
    g_visible = 0;
    g_hover_col = g_hover_idx = -1;
    g_sub = 0; g_sub_n = 0;
    g_sub_anchor_col = g_sub_anchor_idx = -1;
}

void start_menu_toggle(void) {
    g_visible = !g_visible;
    g_hover_col = g_hover_idx = -1;
    g_sub = 0; g_sub_n = 0;
    g_sub_anchor_col = g_sub_anchor_idx = -1;
    if (g_visible) build_docs_menu();
}

// ----------------------------------------------------------------------
// Layout
// ----------------------------------------------------------------------
static int left_height(void) {
    int h = 0;
    for (int i = 0; i < LEFT_N; i++) h += (left_items[i].kind == K_SEP) ? 8 : SM_ROW_L;
    return h;
}
static int right_height(void) {
    int h = 0;
    for (int i = 0; i < RIGHT_N; i++) h += (right_items[i].kind == K_SEP) ? 8 : SM_ROW_R;
    return h;
}

static void rect_main(int *x, int *y, int *w, int *h) {
    int H = (int)gfx_h();
    int lh = left_height(), rh = right_height();
    int body = (lh > rh ? lh : rh) + 2 * SM_PAD;
    *w = SM_W;
    *h = SM_HEAD_H + body + SM_FOOT_H;
    *x = 0;
    *y = H - WM_TASKBAR_H - *h;
    if (*y < 0) *y = 0;
}

// Row rectangle for (col, idx). Returns 0 if out of range.
static int row_rect(int col, int idx, int *rx, int *ry, int *rw, int *rh) {
    int mx, my, mw, mh;
    rect_main(&mx, &my, &mw, &mh);
    const sm_entry_t *items = (col == 0) ? left_items : right_items;
    int n = (col == 0) ? LEFT_N : RIGHT_N;
    int row_h = (col == 0) ? SM_ROW_L : SM_ROW_R;
    if (idx < 0 || idx >= n) return 0;
    int y = my + SM_HEAD_H + SM_PAD;
    for (int i = 0; i < idx; i++) y += (items[i].kind == K_SEP) ? 8 : row_h;
    *rx = (col == 0) ? mx + 2 : mx + SM_LEFT_W + 1;
    *rw = (col == 0) ? SM_LEFT_W - 3 : mw - SM_LEFT_W - 3;
    *ry = y;
    *rh = (items[idx].kind == K_SEP) ? 8 : row_h;
    return 1;
}

static void rect_sub(int *x, int *y, int *w, int *h) {
    int rx = 0, ry = 0, rw = 0, rh = 0;
    row_rect(g_sub_anchor_col, g_sub_anchor_idx, &rx, &ry, &rw, &rh);
    int n = g_sub_n;
    *w = SUB_W;
    *h = 0;
    for (int i = 0; i < n; i++) *h += (g_sub[i].kind == K_SEP) ? 8 : SUB_ROW_H;
    *h += 2 * SM_PAD;
    int mx, my, mw, mh;
    rect_main(&mx, &my, &mw, &mh);
    // Cascade to the right of the column that opened it.
    *x = (g_sub_anchor_col == 0) ? mx + SM_LEFT_W : mx + mw - 2;
    *y = ry - SM_PAD;
    int H = (int)gfx_h();
    if (*y + *h > H - WM_TASKBAR_H) *y = H - WM_TASKBAR_H - *h;
    if (*y < 0) *y = 0;
    int W = (int)gfx_w();
    if (*x + *w > W) *x = W - *w;
}

static int sub_row_at(int y) {
    int sx, sy, sw, sh;
    rect_sub(&sx, &sy, &sw, &sh);
    int ry = sy + SM_PAD;
    for (int i = 0; i < g_sub_n; i++) {
        int h = (g_sub[i].kind == K_SEP) ? 8 : SUB_ROW_H;
        if (y >= ry && y < ry + h) return (g_sub[i].kind == K_SEP) ? -1 : i;
        ry += h;
    }
    return -1;
}

// Footer buttons: [Log Off] [Turn Off Computer], right-aligned.
static void footer_rects(int *lx, int *tx, int *by, int *bw, int *bh) {
    int mx, my, mw, mh;
    rect_main(&mx, &my, &mw, &mh);
    *bh = 24;
    *bw = 150;
    *by = my + mh - SM_FOOT_H + (SM_FOOT_H - *bh) / 2;
    *tx = mx + mw - *bw - 8;
    *lx = *tx - 100 - 6;
}

// ----------------------------------------------------------------------
// Drawing
// ----------------------------------------------------------------------
static void draw_row(const sm_entry_t *e, int x, int y, int w, int h,
                     int hover, color_t bg, int big) {
    if (e->kind == K_SEP) {
        gfx_hline(x + 6, y + h / 2, w - 12, COL_XP_MENU_SEP);
        return;
    }
    color_t fg = COL_BLACK;
    if (hover) { gfx_fill(x, y, w, h, COL_XP_HILITE); bg = COL_XP_HILITE; fg = COL_WHITE; }
    int tx = x + 6;
    if (big) {
        if (e->icon) gfx_image_draw(x + 4, y + (h - 32) / 2, e->icon);
        tx = x + 42;
    } else {
        if (e->icon) gfx_image_draw(x + 6, y + (h - 16) / 2, e->icon);
        tx = x + 28;
    }
    int ty = y + (h - 8) / 2;
    if (big && e->kind == K_SUB) gfx_text_bold(tx, ty, e->label, fg, 1);
    else gfx_text(tx, ty, e->label, fg, bg, 1);
    if (e->kind == K_SUB) {
        // right-pointing triangle
        int ax = x + w - 12, ay = y + h / 2;
        for (int i = 0; i < 4; i++) gfx_fill(ax + i, ay - 3 + i, 1, 7 - 2 * i, fg);
    }
}

static void draw_main(void) {
    int x, y, w, h;
    rect_main(&x, &y, &w, &h);
    // Frame with rounded top corners.
    gfx_fill_round(x, y, w, h, 6, COL_XP_SM_BORDER);
    // Header
    gfx_gradient_v_round(x + 1, y + 1, w - 2, SM_HEAD_H - 1, 6, 1,
                         COL_XP_SM_HEAD_B, COL_XP_SM_HEAD_A);
    gfx_hline(x + 1, y + SM_HEAD_H, w - 2, 0x5F9BF0);
    // user picture in a white rounded frame
    int px = x + 10, py = y + 6;
    gfx_fill_round(px, py, 48, 48, 4, COL_WHITE);
    gfx_image_draw(px + 2, py + 2, &icon_user_32);
    gfx_fill(px + 2, py + 2, 44, 44, 0x9CC8F8);
    gfx_image_draw(px + 8, py + 8, &icon_user_32);
    extern const char *wm_current_user(void);
    const char *u = wm_current_user();
    gfx_text_t(px + 63, py + 17, u ? u : "user", COL_XP_BLUE, 2);
    gfx_text_bold(px + 62, py + 16, u ? u : "user", COL_WHITE, 2);

    // Body columns
    int by = y + SM_HEAD_H + 1;
    int bh = h - SM_HEAD_H - SM_FOOT_H - 2;
    gfx_fill(x + 1, by, SM_LEFT_W, bh, COL_XP_MENU_BG);
    gfx_fill(x + SM_LEFT_W + 1, by, w - SM_LEFT_W - 2, bh, COL_XP_MENU_RIGHT);
    gfx_vline(x + SM_LEFT_W, by, bh, 0xC0D4EE);
    gfx_hline(x + 1, by + bh - 1, w - 2, 0xC0D4EE);

    for (int i = 0; i < LEFT_N; i++) {
        int rx, ry, rw, rh;
        if (!row_rect(0, i, &rx, &ry, &rw, &rh)) continue;
        draw_row(&left_items[i], rx, ry, rw, rh,
                 g_hover_col == 0 && g_hover_idx == i, COL_XP_MENU_BG, 1);
    }
    for (int i = 0; i < RIGHT_N; i++) {
        int rx, ry, rw, rh;
        if (!row_rect(1, i, &rx, &ry, &rw, &rh)) continue;
        draw_row(&right_items[i], rx, ry, rw, rh,
                 g_hover_col == 1 && g_hover_idx == i, COL_XP_MENU_RIGHT, 0);
    }

    // Footer
    int fy = y + h - SM_FOOT_H;
    gfx_gradient_v(x + 1, fy, w - 2, SM_FOOT_H - 1, COL_XP_SM_HEAD_A, COL_XP_SM_FOOT);
    gfx_hline(x + 1, fy, w - 2, 0x5F9BF0);
    int lx, tx, bby, bw, bbh;
    footer_rects(&lx, &tx, &bby, &bw, &bbh);
    int lh = g_hover_col == 3 && g_hover_idx == 0;
    int th = g_hover_col == 3 && g_hover_idx == 1;
    if (lh) gfx_fill_round(lx - 2, bby, 100 + 4, bbh, 3, COL_XP_HILITE);
    gfx_image_draw(lx, bby + (bbh - 16) / 2, &icon_logoff_16);
    gfx_text_t(lx + 22, bby + (bbh - 8) / 2, "Log Off", COL_WHITE, 1);
    if (th) gfx_fill_round(tx - 2, bby, bw + 4, bbh, 3, COL_XP_HILITE);
    gfx_image_draw(tx, bby + (bbh - 16) / 2, &icon_poweroff_16);
    gfx_text_t(tx + 22, bby + (bbh - 8) / 2, "Turn Off Computer", COL_WHITE, 1);
}

static void draw_submenu(void) {
    if (!g_sub) return;
    int x, y, w, h;
    rect_sub(&x, &y, &w, &h);
    gfx_fill(x + 3, y + 3, w, h, 0x6E6E6E);           // shadow
    gfx_fill(x, y, w, h, COL_XP_MENU_BG);
    gfx_rect(x, y, w, h, COL_XP_MENU_BORDER);
    int ry = y + SM_PAD;
    for (int i = 0; i < g_sub_n; i++) {
        int rh = (g_sub[i].kind == K_SEP) ? 8 : SUB_ROW_H;
        draw_row(&g_sub[i], x + 2, ry, w - 4, rh,
                 g_hover_col == 2 && g_hover_idx == i, COL_XP_MENU_BG, 0);
        ry += rh;
    }
}

void start_menu_draw(void) {
    draw_main();
    draw_submenu();
}

// ----------------------------------------------------------------------
// Hit testing / interaction
// ----------------------------------------------------------------------
static const sm_entry_t *resolve_submenu(const char *id, int *n) {
    if (!strcmp(id, "programs")) { *n = PROGRAMS_N; return programs_menu; }
    if (!strcmp(id, "games"))    { *n = GAMES_N;    return games_menu; }
    if (!strcmp(id, "docs"))     { *n = g_docs_n;   return g_docs_menu; }
    *n = 0;
    return 0;
}

static void open_submenu(int col, int idx, const sm_entry_t *e) {
    int n = 0;
    const sm_entry_t *sub = resolve_submenu(e->target, &n);
    g_sub = sub;
    g_sub_n = sub ? n : 0;
    g_sub_anchor_col = col;
    g_sub_anchor_idx = idx;
}

// Locate the item under (x, y). Returns 1 and fills col/idx when over an
// actionable row, 0 when over the menu's dead space, -1 when outside.
static int locate(int x, int y, int *col, int *idx) {
    // Submenu first (it overlaps the main panel's right edge).
    if (g_sub) {
        int sx, sy, sw, sh;
        rect_sub(&sx, &sy, &sw, &sh);
        if (x >= sx && x < sx + sw && y >= sy && y < sy + sh) {
            int r = sub_row_at(y);
            if (r < 0) return 0;
            *col = 2; *idx = r; return 1;
        }
    }
    int mx, my, mw, mh;
    rect_main(&mx, &my, &mw, &mh);
    if (x < mx || x >= mx + mw || y < my || y >= my + mh) return -1;
    int lx, tx, by, bw, bh;
    footer_rects(&lx, &tx, &by, &bw, &bh);
    if (y >= by && y < by + bh) {
        if (x >= lx - 2 && x < lx + 102) { *col = 3; *idx = 0; return 1; }
        if (x >= tx - 2 && x < tx + bw + 2) { *col = 3; *idx = 1; return 1; }
        return 0;
    }
    for (int c = 0; c < 2; c++) {
        int n = (c == 0) ? LEFT_N : RIGHT_N;
        const sm_entry_t *items = (c == 0) ? left_items : right_items;
        for (int i = 0; i < n; i++) {
            int rx, ry, rw, rh;
            if (!row_rect(c, i, &rx, &ry, &rw, &rh)) continue;
            if (x >= rx && x < rx + rw && y >= ry && y < ry + rh) {
                if (items[i].kind == K_SEP) return 0;
                *col = c; *idx = i; return 1;
            }
        }
    }
    return 0;
}

int start_menu_hover(int x, int y) {
    if (!g_visible) return 0;
    int col = -1, idx = -1;
    int r = locate(x, y, &col, &idx);
    int changed = 0;
    if (r == 1) {
        if (col != g_hover_col || idx != g_hover_idx) {
            g_hover_col = col; g_hover_idx = idx; changed = 1;
            // Hovering a submenu row (in either column) opens it; hovering
            // any other main-panel row closes the open one, XP-style.
            if (col < 2) {
                const sm_entry_t *e = (col == 0) ? &left_items[idx] : &right_items[idx];
                if (e->kind == K_SUB) open_submenu(col, idx, e);
                else if (g_sub) { g_sub = 0; g_sub_n = 0; }
            }
        }
    } else if (r == 0 || r == -1) {
        // Dead space or outside: drop the highlight but keep the open
        // submenu so the pointer can travel to it.
        if (g_hover_col == 3 || (g_hover_col >= 0 && g_hover_col != 2 && g_sub == 0)) {
            g_hover_col = g_hover_idx = -1; changed = 1;
        } else if (g_hover_col == 2) {
            g_hover_idx = -1; g_hover_col = -1; changed = 1;
        }
    }
    return changed;
}

int start_menu_hit(int x, int y) {
    int col, idx;
    int r = locate(x, y, &col, &idx);
    return r >= 0;     // inside the panel or its submenu
}

extern void notepad_open_file(const char *name);

// --- Turn Off Computer dialog ---
typedef struct { int pressed; } turnoff_state_t;

static int turnoff_event(window_t *w, wm_msg_t *m) {
    turnoff_state_t *s = (turnoff_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int bw = 90, bh = 26;
    int by = cy + ch - bh - 14;
    int b0 = cx + 14, b1 = b0 + bw + 10, b2 = b1 + bw + 10;
    switch (m->type) {
        case WM_EVT_PAINT:
            gfx_gradient_v(cx, cy, cw, 40, COL_XP_SM_HEAD_A, COL_XP_SM_HEAD_B);
            gfx_text_bold(cx + 12, cy + 16, "Turn off computer", COL_WHITE, 1);
            gfx_text(cx + 14, cy + 56, "What do you want the computer to do?",
                     COL_BLACK, w->bg, 1);
            wm_draw_button(b0, by, bw, bh, "Turn Off", s->pressed == 1);
            wm_draw_button(b1, by, bw, bh, "Restart",  s->pressed == 2);
            wm_draw_button(b2, by, bw, bh, "Cancel",   s->pressed == 3);
            return 0;
        case WM_EVT_MOUSE_DOWN:
            if (m->button != 1) return 0;
            if (m->y >= by && m->y < by + bh) {
                if (m->x >= b0 && m->x < b0 + bw) s->pressed = 1;
                else if (m->x >= b1 && m->x < b1 + bw) s->pressed = 2;
                else if (m->x >= b2 && m->x < b2 + bw) s->pressed = 3;
                wm_invalidate(w);
            }
            return 0;
        case WM_EVT_MOUSE_UP: {
            int p = s->pressed;
            s->pressed = 0;
            if (p == 1) {
                pcspk_beep(440, 80); pcspk_beep(330, 120);
                wm_close(w);
                wm_msgbox("Shut Down",
                          "SmolOS is shutting down...\n"
                          "It is now safe to turn off your computer.");
                power_off();
            } else if (p == 2) {
                pcspk_beep(660, 80); pcspk_beep(880, 80);
                power_reboot();
            } else if (p == 3) {
                wm_close(w);
            }
            return 0;
        }
        case WM_EVT_KEY:
            if (m->ch == KEY_ESC) wm_close(w);
            return 0;
        case WM_EVT_BLUR:
            s->pressed = 0;
            return 0;
        case WM_EVT_CLOSE:
            kfree(s);
            return 0;
        default: return 0;
    }
}

// --- v5.4: Log Off dialog ---
typedef struct { int pressed; } logoff_state_t;

static int logoff_event(window_t *w, wm_msg_t *m) {
    logoff_state_t *s = (logoff_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int bw = 90, bh = 26;
    int by = cy + ch - bh - 14;
    int b0 = cx + cw - 2 * bw - 24, b1 = b0 + bw + 10;
    switch (m->type) {
        case WM_EVT_PAINT:
            gfx_gradient_v(cx, cy, cw, 40, COL_XP_SM_HEAD_A, COL_XP_SM_HEAD_B);
            gfx_text_bold(cx + 12, cy + 16, "Log Off SmolOS", COL_WHITE, 1);
            gfx_text(cx + 14, cy + 54, "Your programs are closed. Anyone can then", COL_BLACK, w->bg, 1);
            gfx_text(cx + 14, cy + 66, "log on from the Welcome screen.", COL_BLACK, w->bg, 1);
            wm_draw_button(b0, by, bw, bh, "Log Off", s->pressed == 1);
            wm_draw_button(b1, by, bw, bh, "Cancel", s->pressed == 2);
            return 0;
        case WM_EVT_MOUSE_DOWN:
            if (m->button != 1) return 0;
            if (m->y >= by && m->y < by + bh) {
                if (m->x >= b0 && m->x < b0 + bw) s->pressed = 1;
                else if (m->x >= b1 && m->x < b1 + bw) s->pressed = 2;
                wm_invalidate(w);
            }
            return 0;
        case WM_EVT_MOUSE_UP: {
            int p = s->pressed;
            s->pressed = 0;
            if (p == 1) { wm_close(w); session_request_logoff(); }
            else if (p == 2) wm_close(w);
            return 0;
        }
        case WM_EVT_KEY:
            if (m->ch == KEY_ESC) wm_close(w);
            else if (m->ch == KEY_ENTER) { wm_close(w); session_request_logoff(); }
            return 0;
        case WM_EVT_BLUR: s->pressed = 0; return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

static void logoff_dialog(void) {
    logoff_state_t *s = (logoff_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = 340, h = 160;
    if (!wm_create("Log Off SmolOS", (W - w) / 2, (H - h) / 2, w, h, COL_XP_FACE, logoff_event, s)) kfree(s);
}

static void turnoff_dialog(void) {
    turnoff_state_t *s = (turnoff_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = 340, h = 160;
    if (!wm_create("Turn off computer", (W - w) / 2, (H - h) / 2, w, h,
                   COL_XP_FACE, turnoff_event, s))
        kfree(s);
}

static void activate(int col, int idx) {
    const sm_entry_t *e = 0;
    if (col == 0) e = &left_items[idx];
    else if (col == 1) e = &right_items[idx];
    else if (col == 2 && g_sub && idx >= 0 && idx < g_sub_n) e = &g_sub[idx];
    else if (col == 3) {
        start_menu_toggle();
        if (idx == 0) logoff_dialog();
        else turnoff_dialog();
        return;
    }
    if (!e) return;
    switch (e->kind) {
        case K_APP: {
            const wm_app_t *app = wm_app_find(e->target);
            start_menu_toggle();
            if (app) wm_app_launch(app);
            break;
        }
        case K_DOC: {
            char full[VFS_PATH_MAX + 40], disp[VFS_PATH_MAX + 44];
            ksnprintf(full, sizeof(full), "%s/%s", g_docs_dir, e->target);
            vfs_display(full, disp, sizeof(disp));
            start_menu_toggle();
            notepad_open_file(disp);
            break;
        }
        case K_SUB:
            // Clicking a submenu row toggles it open (hover already
            // opens it; a click on an already-open one keeps it).
            if (col < 2) open_submenu(col, idx, e);
            else {
                // nested submenu inside a submenu (Games under All
                // Programs): swap it in, anchored to the same row.
                int n = 0;
                const sm_entry_t *sub = resolve_submenu(e->target, &n);
                if (sub) { g_sub = sub; g_sub_n = n; g_hover_col = g_hover_idx = -1; }
            }
            break;
        case K_SYS:
            start_menu_toggle();
            if (!strcmp(e->target, "mydocs")) {       // v5.4: the user's own Documents folder
                extern void explorer_at(const char *canon);
                char d[VFS_PATH_MAX];
                session_default_dir(d, sizeof(d));
                explorer_at(d);
            }
            break;
        case K_SEP:
        default:
            break;
    }
}

void start_menu_click(int x, int y) {
    int col, idx;
    if (locate(x, y, &col, &idx) == 1) activate(col, idx);
}
