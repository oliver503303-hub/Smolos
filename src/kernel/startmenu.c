// SmolOS — Start menu with cascading submenu.

#include "kernel.h"
#include "wm.h"

#define SM_W           220
#define SM_ROW_H       28
#define SM_GUTTER      36       // dark "Windows 98" gutter on the left
#define SM_FONT_SCALE  1

#define SUB_W          200

typedef struct {
    const char *label;
    const char *kind;       // "app", "submenu", "separator", "system"
    const char *target;     // app name (for app), or submenu id (for submenu)
} sm_entry_t;

static const sm_entry_t programs_menu[] = {
    {"Notepad",     "app", "Notepad"},
    {"Calculator",  "app", "Calculator"},
    {"Paint",       "app", "Paint"},
    {"Terminal",    "app", "Terminal"},
    {"Minesweeper", "app", "Minesweeper"},
    {"Solitaire",   "app", "Solitaire"},
    {"Tetris",      "app", "Tetris"},
    {"Snake",       "app", "Snake"},
    {"Reversi",     "app", "Reversi"},
    {"Explorer",    "app", "Explorer"},
    {"Clock",       "app", "Clock"},
    {"Charmap",     "app", "Charmap"},
    {"WordPad",     "app", "WordPad"},
    {"Task Manager","app", "TaskManager"},
    {"Volume",      "app", "Volume"},
    {"Image Viewer","app", "ImageViewer"},
    {"System Monitor","app","SystemMonitor"},
    {"Command Prompt", "app", "DOSPrompt"},
    {"System Info",   "app", "SystemInfo"},
    {"PCI Inspector", "app", "PCIInspector"},
    {"Files",         "app", "Files"},
    {"Music Box",     "app", "MusicBox"},
    {"Tour",          "app", "Tour"},
    {0, 0, 0},
};

static const sm_entry_t games_menu[] = {
    {"Minesweeper", "app", "Minesweeper"},
    {"Solitaire",   "app", "Solitaire"},
    {"Tetris",      "app", "Tetris"},
    {"Snake",       "app", "Snake"},
    {"Reversi",     "app", "Reversi"},
    {"Pong",        "app", "Pong"},
    {"TicTacToe",   "app", "TicTacToe"},
    {"Breakout",    "app", "Breakout"},
    {"Life",        "app", "Life"},
    {"MemoryMatch", "app", "MemoryMatch"},
    {"Maze",        "app", "Maze"},
    {0, 0, 0},
};

static const sm_entry_t settings_menu[] = {
    {"Control Panel", "app", "ControlPanel"},
    {"Display",       "app", "Display"},
    {"About",         "app", "About"},
    {0, 0, 0},
};

static const sm_entry_t main_menu[] = {
    {"Programs ",  "submenu", "programs"},
    {"Games ",     "submenu", "games"},
    {"Documents ", "submenu", "docs"},
    {"Settings ",  "submenu", "settings"},
    {"Find...",    "app",     "Find"},
    {"Help",       "app",     "Help"},
    {"Run...",     "app",     "Run"},
    {0,            "separator", 0},
    {"Log Off",    "system",  "logoff"},
    {"Restart",    "system",  "restart"},
    {"Shut Down",  "system",  "shutdown"},
    {0, 0, 0},
};

static const sm_entry_t docs_menu[] = {
    {"readme.txt", "doc", "readme.txt"},
    {"motd",       "doc", "motd"},
    {"license",    "doc", "license"},
    {0, 0, 0},
};

static int g_visible = 0;
static int g_main_hover = -1;
static int g_sub_hover  = -1;
static const sm_entry_t *g_sub_active = 0;

static int main_count(void) {
    int n = 0; while (main_menu[n].kind) n++; return n;
}

static int sub_count(const sm_entry_t *m) {
    int n = 0; while (m && m[n].kind) n++; return n;
}

int start_menu_visible(void) { return g_visible; }

void start_menu_toggle(void) {
    g_visible = !g_visible;
    g_main_hover = -1;
    g_sub_hover  = -1;
    g_sub_active = 0;
}

static void rect_main(int *x, int *y, int *w, int *h) {
    int H = (int)gfx_h();
    int n = main_count();
    *w = SM_W;
    *h = n * SM_ROW_H + 8;
    *x = 0;
    *y = H - WM_TASKBAR_H - *h;
}

static void rect_sub(const sm_entry_t *sub, int *x, int *y, int *w, int *h) {
    int n = sub_count(sub);
    *w = SUB_W;
    *h = n * SM_ROW_H + 8;
    int mx, my, mw, mh;
    rect_main(&mx, &my, &mw, &mh);
    *x = mx + mw - 2;
    *y = my + (g_main_hover < 0 ? 0 : g_main_hover * SM_ROW_H);
    int H = (int)gfx_h();
    if (*y + *h > H - WM_TASKBAR_H - 4) *y = H - WM_TASKBAR_H - 4 - *h;
}

static void draw_panel(int x, int y, int w, int h) {
    // v1.0 Ubuntu look: flat aubergine panel with orange brand strip.
    gfx_fill(x, y, w, h, COL_AUBERGINE);
    gfx_rect(x, y, w, h, COL_AUBERGINE_MID);
    gfx_fill(x + 2, y + 2, SM_GUTTER, h - 4, COL_LAUNCHER_BG);
    gfx_fill(x + 2, y + 2, 4, h - 4, COL_UBUNTU_ORANGE);
    gfx_text(x + SM_GUTTER - 28, y + h - 28,
             "Ubuntu", COL_WHITE, COL_LAUNCHER_BG, 1);
}

static void draw_main(void) {
    int x, y, w, h;
    rect_main(&x, &y, &w, &h);
    draw_panel(x, y, w, h);
    int n = main_count();
    for (int i = 0; i < n; i++) {
        int rx = x + SM_GUTTER + 4;
        int ry = y + 4 + i * SM_ROW_H;
        int rw = w - SM_GUTTER - 8;
        if (i == g_main_hover) {
            gfx_fill(rx, ry, rw, SM_ROW_H - 2, COL_UBUNTU_ORANGE);
            const sm_entry_t *e = &main_menu[i];
            if (e->label) gfx_text(rx + 8, ry + (SM_ROW_H - 2 - 8) / 2,
                                   e->label, COL_WHITE, COL_UBUNTU_ORANGE, SM_FONT_SCALE);
        } else if (!main_menu[i].label) {
            // separator (one orange pixel line)
            gfx_hline(rx, ry + SM_ROW_H / 2 - 1, rw, COL_AUBERGINE_MID);
        } else {
            gfx_text(rx + 8, ry + (SM_ROW_H - 2 - 8) / 2,
                     main_menu[i].label, COL_WHITE, COL_AUBERGINE, SM_FONT_SCALE);
        }
        if (main_menu[i].kind && !strcmp(main_menu[i].kind, "submenu")) {
            color_t c = COL_WHITE;
            color_t bg = (i == g_main_hover) ? COL_UBUNTU_ORANGE : COL_AUBERGINE;
            gfx_text(rx + rw - 16, ry + (SM_ROW_H - 2 - 8) / 2, ">", c, bg, 1);
        }
    }
}

static void draw_submenu(void) {
    if (!g_sub_active) return;
    int x, y, w, h;
    rect_sub(g_sub_active, &x, &y, &w, &h);
    gfx_fill(x, y, w, h, COL_AUBERGINE);
    gfx_rect(x, y, w, h, COL_AUBERGINE_MID);
    int n = sub_count(g_sub_active);
    for (int i = 0; i < n; i++) {
        int rx = x + 4;
        int ry = y + 4 + i * SM_ROW_H;
        int rw = w - 8;
        if (i == g_sub_hover) {
            gfx_fill(rx, ry, rw, SM_ROW_H - 2, COL_UBUNTU_ORANGE);
            const sm_entry_t *e = &g_sub_active[i];
            if (e->label) gfx_text(rx + 8, ry + (SM_ROW_H - 2 - 8) / 2,
                                   e->label, COL_WHITE, COL_UBUNTU_ORANGE, 1);
        } else if (g_sub_active[i].label) {
            gfx_text(rx + 8, ry + (SM_ROW_H - 2 - 8) / 2,
                     g_sub_active[i].label, COL_WHITE, COL_AUBERGINE, 1);
        }
    }
}

void start_menu_draw(void) {
    draw_main();
    draw_submenu();
}

static const sm_entry_t *resolve_submenu(const char *id) {
    if (!strcmp(id, "programs")) return programs_menu;
    if (!strcmp(id, "games"))    return games_menu;
    if (!strcmp(id, "settings")) return settings_menu;
    if (!strcmp(id, "docs"))     return docs_menu;
    return 0;
}

int start_menu_hit(int x, int y) {
    int mx, my, mw, mh;
    rect_main(&mx, &my, &mw, &mh);
    if (x >= mx && y >= my && x < mx + mw && y < my + mh) {
        int i = (y - my - 4) / SM_ROW_H;
        if (i < 0) i = 0;
        if (i >= main_count()) i = main_count() - 1;
        g_main_hover = i;
        if (main_menu[i].kind && !strcmp(main_menu[i].kind, "submenu"))
            g_sub_active = resolve_submenu(main_menu[i].target);
        else
            g_sub_active = 0;
        return 1;
    }
    if (g_sub_active) {
        int sx, sy, sw, sh;
        rect_sub(g_sub_active, &sx, &sy, &sw, &sh);
        if (x >= sx && y >= sy && x < sx + sw && y < sy + sh) {
            int i = (y - sy - 4) / SM_ROW_H;
            if (i < 0) i = 0;
            if (i >= sub_count(g_sub_active)) i = sub_count(g_sub_active) - 1;
            g_sub_hover = i;
            return 2;
        }
    }
    return 0;
}

extern void notepad_open_file(const char *name);

void start_menu_click(int x, int y) {
    int hit = start_menu_hit(x, y);
    if (hit == 1) {
        const sm_entry_t *e = &main_menu[g_main_hover];
        if (e->kind && !strcmp(e->kind, "app")) {
            const wm_app_t *app = wm_app_find(e->target);
            if (app && app->launch) app->launch();
            start_menu_toggle();
        } else if (e->kind && !strcmp(e->kind, "system")) {
            if (!strcmp(e->target, "shutdown")) {
                pcspk_beep(440, 80); pcspk_beep(330, 120);
                wm_msgbox("Shut Down",
                          "Shutting down SmolOS...\n"
                          "It is now safe to turn off your computer.");
                power_off();
            } else if (!strcmp(e->target, "restart")) {
                pcspk_beep(660, 80); pcspk_beep(880, 80);
                power_reboot();
            } else {
                wm_msgbox("Log Off", "Logging off isn't supported in SmolOS.");
            }
            start_menu_toggle();
        } else if (e->kind && !strcmp(e->kind, "submenu")) {
            // keep open; will be handled on hover
        }
    } else if (hit == 2 && g_sub_active) {
        const sm_entry_t *e = &g_sub_active[g_sub_hover];
        if (e->kind && !strcmp(e->kind, "app")) {
            const wm_app_t *app = wm_app_find(e->target);
            if (app && app->launch) app->launch();
        } else if (e->kind && !strcmp(e->kind, "doc")) {
            notepad_open_file(e->target);
        }
        start_menu_toggle();
    }
}
