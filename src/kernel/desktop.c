// SmolOS — desktop background + icon grid.
//
// The WM calls desktop_draw() to paint the wallpaper plus a column of
// icons on the left. wm_desktop_handle() is invoked when the user
// clicks on bare desktop (no window covered the click) — we map clicks
// to icon double-launches.

#include "kernel.h"
#include "wm.h"

#define ICON_W       64
#define ICON_H       72
#define ICON_X       16
#define MAX_ICONS    20

typedef struct {
    char         label[20];
    color_t      face;
    color_t      detail;
    const char  *launch;       // app name, looked up via wm_app_find
    int          x, y;
} desktop_icon_t;

static desktop_icon_t g_icons[MAX_ICONS];
static int g_icon_count = 0;
static int g_selected = -1;
static uint64_t g_last_click_tick = 0;
static int g_last_click_idx = -1;

void desktop_add_icon(const char *label, color_t face, color_t detail,
                      const char *launch) {
    if (g_icon_count >= MAX_ICONS) return;
    desktop_icon_t *ic = &g_icons[g_icon_count];
    int n = 0;
    while (label[n] && n < 19) { ic->label[n] = label[n]; n++; }
    ic->label[n] = 0;
    ic->face   = face;
    ic->detail = detail;
    ic->launch = launch;
    ic->x = ICON_X;
    ic->y = 16 + g_icon_count * (ICON_H + 12);
    g_icon_count++;
}

void desktop_init(void) {
    g_icon_count = 0;
    desktop_add_icon("My Computer",  COL_ELECTRIC,   COL_LIGHT_GRAY, "Explorer");
    desktop_add_icon("My Documents", COL_YELLOW,     COL_DARK_GRAY,  "Notepad");
    desktop_add_icon("Recycle Bin",  COL_GRAY,       COL_DARK_GRAY,  "RecycleBin");
    desktop_add_icon("Network",      COL_GREEN,      COL_DARK_GRAY,  "Network");
    desktop_add_icon("Notepad",      COL_WHITE,      COL_DARK_GRAY,  "Notepad");
    desktop_add_icon("Calculator",   COL_LIGHT_GRAY, COL_BLACK,      "Calculator");
    desktop_add_icon("Paint",        COL_RED,        COL_WHITE,      "Paint");
    desktop_add_icon("Minesweeper",  COL_LIGHT_GRAY, COL_RED,        "Minesweeper");
    desktop_add_icon("Solitaire",    COL_GREEN,      COL_WHITE,      "Solitaire");
    desktop_add_icon("Terminal",     COL_BLACK,      COL_GREEN,      "Terminal");
}

// Ubuntu-flavoured wallpaper: vertical aubergine gradient with a
// muted orange "warty warthog" sunburst in the lower right. This
// replaces the Win98 teal checker — same idea, different palette.
static void draw_wallpaper(void) {
    int W = (int)gfx_w(), H = (int)gfx_h();
    int desk_h = H - WM_TASKBAR_H;

    // Smooth top-to-bottom aubergine gradient by drawing 4-pixel bands.
    int bands = desk_h / 4;
    if (bands < 1) bands = 1;
    int ar = (COL_AUBERGINE >> 16) & 0xFF;
    int ag = (COL_AUBERGINE >> 8)  & 0xFF;
    int ab = (COL_AUBERGINE)       & 0xFF;
    int br = (COL_AUBERGINE_MID >> 16) & 0xFF;
    int bg = (COL_AUBERGINE_MID >> 8)  & 0xFF;
    int bb = (COL_AUBERGINE_MID)       & 0xFF;
    for (int i = 0; i < bands; i++) {
        int r = ar + (br - ar) * i / bands;
        int g = ag + (bg - ag) * i / bands;
        int b = ab + (bb - ab) * i / bands;
        color_t c = ((color_t)r << 16) | ((color_t)g << 8) | (color_t)b;
        gfx_fill(0, i * 4, W, 4, c);
    }
    // Trim any rounding remainder at the bottom.
    int leftover = desk_h - bands * 4;
    if (leftover > 0) gfx_fill(0, bands * 4, W, leftover, COL_AUBERGINE_MID);

    // Subtle orange diagonal stripe across the bottom-right quadrant
    // — looks like Ubuntu's brand swoosh without us having to ship a
    // bitmap. Two stripes, light + dark.
    int sx = W * 2 / 3;
    int sw = W / 3;
    int sy = desk_h * 2 / 3;
    int sh = desk_h / 3;
    for (int y = 0; y < sh; y++) {
        int alpha = (y * 80) / sh;          // 0..80
        int mix_r = ((COL_AUBERGINE_MID >> 16) & 0xFF) * (100 - alpha) / 100
                  + ((COL_UBUNTU_ORANGE >> 16) & 0xFF) * alpha / 100;
        int mix_g = ((COL_AUBERGINE_MID >> 8)  & 0xFF) * (100 - alpha) / 100
                  + ((COL_UBUNTU_ORANGE >> 8)  & 0xFF) * alpha / 100;
        int mix_b = ((COL_AUBERGINE_MID)       & 0xFF) * (100 - alpha) / 100
                  + ((COL_UBUNTU_ORANGE)       & 0xFF) * alpha / 100;
        color_t c = ((color_t)mix_r << 16) | ((color_t)mix_g << 8) | (color_t)mix_b;
        // Diagonal: shift x by y so it tilts.
        int x0 = sx + (sh - y) / 2;
        int x1 = sx + sw;
        if (x0 < x1) gfx_fill(x0, sy + y, x1 - x0, 1, c);
    }
}

static void draw_icon(desktop_icon_t *ic, int selected) {
    // Ubuntu-style flat icon tile with a small orange accent strip.
    gfx_fill(ic->x + 8, ic->y + 12, 48, 36, ic->face);
    gfx_rect(ic->x + 8, ic->y + 12, 48, 36, COL_AUBERGINE_DARK);
    gfx_fill(ic->x + 16, ic->y + 18, 32, 22, ic->detail);
    gfx_fill(ic->x + 8,  ic->y + 44, 48, 4,  COL_UBUNTU_ORANGE);
    // label
    int lw = gfx_text_width(ic->label, 1);
    int lx = ic->x + (ICON_W - lw) / 2;
    int ly = ic->y + 54;
    if (selected) {
        gfx_fill(lx - 2, ly - 1, lw + 4, 10, COL_UBUNTU_ORANGE);
        gfx_text(lx, ly, ic->label, COL_WHITE, COL_UBUNTU_ORANGE, 1);
        gfx_dotted_rect(lx - 3, ly - 2, lw + 6, 12, COL_WHITE);
    } else {
        gfx_text_t(lx + 1, ly + 1, ic->label, COL_BLACK, 1);
        gfx_text_t(lx, ly, ic->label, COL_WHITE, 1);
    }
}

void desktop_draw(void) {
    draw_wallpaper();
    for (int i = 0; i < g_icon_count; i++) draw_icon(&g_icons[i], g_selected == i);
}

static int icon_at(int mx, int my) {
    for (int i = 0; i < g_icon_count; i++) {
        desktop_icon_t *ic = &g_icons[i];
        if (mx >= ic->x && mx < ic->x + ICON_W &&
            my >= ic->y && my < ic->y + ICON_H) return i;
    }
    return -1;
}

static void cb_open_explorer(void *u) { (void)u; const wm_app_t *a = wm_app_find("Explorer"); if (a) a->launch(); }
static void cb_open_paint(void *u)    { (void)u; const wm_app_t *a = wm_app_find("Paint"); if (a) a->launch(); }
static void cb_open_about(void *u)    { (void)u; const wm_app_t *a = wm_app_find("About"); if (a) a->launch(); }
static void cb_open_display(void *u)  { (void)u; const wm_app_t *a = wm_app_find("Display"); if (a) a->launch(); }
static void cb_refresh(void *u)       { (void)u; wm_invalidate_all(); }
static void cb_arrange(void *u)       { (void)u; wm_invalidate_all(); }

int wm_desktop_handle(int mx, int my, int down) {
    if (!down) return 0;
    int i = icon_at(mx, my);
    if (i < 0) {
        if (g_selected != -1) { g_selected = -1; return 1; }
        return 0;
    }
    g_selected = i;
    uint64_t now = pit_ticks();
    if (g_last_click_idx == i && now - g_last_click_tick < 50) {
        const wm_app_t *app = wm_app_find(g_icons[i].launch);
        if (app && app->launch) app->launch();
    }
    g_last_click_idx  = i;
    g_last_click_tick = now;
    return 1;
}

// called when WM detects a right-click on bare desktop
void wm_desktop_context(int mx, int my) {
    ctx_clear();
    ctx_add("Open Explorer",      cb_open_explorer, 0);
    ctx_add("New Paint document", cb_open_paint,    0);
    ctx_add_separator();
    ctx_add("Refresh",            cb_refresh,       0);
    ctx_add("Arrange Icons",      cb_arrange,       0);
    ctx_add_separator();
    ctx_add("Display Properties", cb_open_display,  0);
    ctx_add("About SmolOS",       cb_open_about,    0);
    ctx_open(mx, my);
}
