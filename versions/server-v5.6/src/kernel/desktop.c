// SmolOS — desktop wallpaper + icon grid (XP-style).
//
// The WM calls desktop_draw() to paint the wallpaper plus a column of
// icons down the left edge. wm_desktop_handle() is invoked when the
// user clicks bare desktop (no window covered the click) — single click
// selects an icon, a second click within half a second launches it.
//
// Wallpaper: a CC0 photo (see tools/gen_wallpaper.py) ships inside the
// kernel as a 512x384 palettised RLE image. At desktop_init we decode
// it once and bilinearly upscale into a kmalloc'd 0xRRGGBB buffer the
// size of the desktop area, so every later repaint is a straight blit
// instead of a per-pixel decode.

#include "kernel.h"
#include "wm.h"

#define ICON_W       100
#define ICON_H       74
#define ICON_X       6
#define ICON_Y0      10
#define ICON_IMG     32
#define MAX_ICONS    20
#define DBLCLICK_TICKS 50       // PIT @ 100 Hz -> 500 ms

typedef struct {
    char             label[20];
    const smol_img_t *icon;
    const char       *launch;      // app name, looked up via wm_app_find
    int              x, y;
} desktop_icon_t;

static desktop_icon_t g_icons[MAX_ICONS];
static int g_icon_count = 0;
static int g_selected = -1;
static uint64_t g_last_click_tick = 0;
static int g_last_click_idx = -1;

// Upscaled wallpaper cache (desktop area only, taskbar excluded).
static uint32_t *g_wall = 0;
static int       g_wall_w = 0, g_wall_h = 0;

static int desk_height(void) {
    int h = (int)gfx_h() - WM_TASKBAR_H;
    return h > 0 ? h : 0;
}

void desktop_add_icon(const char *label, const smol_img_t *icon,
                      const char *launch) {
    if (g_icon_count >= MAX_ICONS) return;
    desktop_icon_t *ic = &g_icons[g_icon_count];
    int n = 0;
    while (label[n] && n < 19) { ic->label[n] = label[n]; n++; }
    ic->label[n] = 0;
    ic->icon   = icon;
    ic->launch = launch;
    // Flow down the left edge; start a new column when the next slot
    // would collide with the taskbar (the old fixed column let icon
    // #10 disappear under the taskbar at 1024x768).
    int per_col = (desk_height() - ICON_Y0) / ICON_H;
    if (per_col < 1) per_col = 1;
    ic->x = ICON_X + (g_icon_count / per_col) * ICON_W;
    ic->y = ICON_Y0 + (g_icon_count % per_col) * ICON_H;
    g_icon_count++;
}

// Bilinear upscale of the palettised source into the 0xRRGGBB cache.
static void wallpaper_build(void) {
    int W = (int)gfx_w(), H = desk_height();
    if (W <= 0 || H <= 0) return;
    const smol_img_t *img = &img_wallpaper;
    int sw = img->w, sh = img->h;
    if (sw < 2 || sh < 2) return;

    uint8_t *idx = (uint8_t *)kmalloc((size_t)sw * sh);
    if (!idx) return;
    if (gfx_image_decode(img, idx, (size_t)sw * sh) != 0) {
        kprintf("[desktop] wallpaper RLE stream malformed, using flat fill\n");
        kfree(idx);
        return;
    }
    uint32_t *buf = (uint32_t *)kmalloc((size_t)W * H * sizeof(uint32_t));
    if (!buf) { kfree(idx); return; }

    // Palette as packed 0xRRGGBB for fast lookup.
    uint32_t pal[256];
    for (int i = 0; i < 256; i++) {
        if (i < img->ncol) {
            const uint8_t *p = img->pal + i * 3;
            pal[i] = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
        } else pal[i] = 0;
    }

    // 16.16 fixed-point source steps.
    uint32_t xstep = ((uint32_t)(sw - 1) << 16) / (uint32_t)(W > 1 ? W - 1 : 1);
    uint32_t ystep = ((uint32_t)(sh - 1) << 16) / (uint32_t)(H > 1 ? H - 1 : 1);
    uint32_t syf = 0;
    for (int y = 0; y < H; y++, syf += ystep) {
        int      sy = (int)(syf >> 16);
        uint32_t fy = (syf & 0xFFFF) >> 8;              // 0..255
        if (sy >= sh - 1) { sy = sh - 2; fy = 255; }
        const uint8_t *r0 = idx + (size_t)sy * sw;
        const uint8_t *r1 = r0 + sw;
        uint32_t *dst = buf + (size_t)y * W;
        uint32_t sxf = 0;
        for (int x = 0; x < W; x++, sxf += xstep) {
            int      sx = (int)(sxf >> 16);
            uint32_t fx = (sxf & 0xFFFF) >> 8;
            if (sx >= sw - 1) { sx = sw - 2; fx = 255; }
            uint32_t c00 = pal[r0[sx]], c01 = pal[r0[sx + 1]];
            uint32_t c10 = pal[r1[sx]], c11 = pal[r1[sx + 1]];
            uint32_t w00 = (256 - fx) * (256 - fy);
            uint32_t w01 = fx * (256 - fy);
            uint32_t w10 = (256 - fx) * fy;
            uint32_t w11 = fx * fy;
            uint32_t r = ((c00 >> 16) * w00 + (c01 >> 16) * w01 +
                          (c10 >> 16) * w10 + (c11 >> 16) * w11) >> 16;
            uint32_t g = (((c00 >> 8) & 0xFF) * w00 + ((c01 >> 8) & 0xFF) * w01 +
                          ((c10 >> 8) & 0xFF) * w10 + ((c11 >> 8) & 0xFF) * w11) >> 16;
            uint32_t b = ((c00 & 0xFF) * w00 + (c01 & 0xFF) * w01 +
                          (c10 & 0xFF) * w10 + (c11 & 0xFF) * w11) >> 16;
            dst[x] = (r << 16) | (g << 8) | b;
        }
    }
    kfree(idx);
    g_wall = buf;
    g_wall_w = W;
    g_wall_h = H;
    kprintf("[desktop] wallpaper %dx%d -> %dx%d cached (%lu KiB)\n",
            sw, sh, W, H, (unsigned long)(((size_t)W * H * 4) >> 10));
}

void desktop_init(void) {
    g_icon_count = 0;
    g_selected = -1;
    desktop_add_icon("My Computer",  &icon_mycomputer_32,  "Explorer");
    desktop_add_icon("My Documents", &icon_mydocs_32,      "Files");
    desktop_add_icon("Recycle Bin",  &icon_recycle_32,     "RecycleBin");
    desktop_add_icon("Network",      &icon_network_32,     "Network");
    desktop_add_icon("Notepad",      &icon_notepad_32,     "Notepad");
    desktop_add_icon("Calculator",   &icon_calculator_32,  "Calculator");
    desktop_add_icon("Paint",        &icon_paint_32,       "Paint");
    desktop_add_icon("Minesweeper",  &icon_minesweeper_32, "Minesweeper");
    desktop_add_icon("Solitaire",    &icon_solitaire_32,   "Solitaire");
    desktop_add_icon("Terminal",     &icon_terminal_32,    "Terminal");
    desktop_add_icon("Web Browser",  &icon_browser_32,     "WebBrowser");
    if (!g_wall) wallpaper_build();
}

static void draw_wallpaper(void) {
    int W = (int)gfx_w(), H = desk_height();
    if (g_wall && g_wall_w == W && g_wall_h == H) {
        gfx_blit32(0, 0, W, H, g_wall, g_wall_w);
        return;
    }
    // Fallback (no memory for the cache): flat sky-to-grass gradient.
    int sky = H * 3 / 4;
    gfx_gradient_v(0, 0, W, sky, 0x2E6ED6, 0xA8D0F8);
    gfx_gradient_v(0, sky, W, H - sky, 0x5AA02A, 0x2C6A14);
}

static void draw_icon(desktop_icon_t *ic, int selected) {
    int ix = ic->x + (ICON_W - ICON_IMG) / 2;
    int iy = ic->y + 4;
    if (ic->icon) gfx_image_draw(ix, iy, ic->icon);
    int lw = gfx_text_width(ic->label, 1);
    int lx = ic->x + (ICON_W - lw) / 2;
    int ly = iy + ICON_IMG + 8;
    if (selected) {
        gfx_fill(lx - 3, ly - 2, lw + 6, 12, COL_XP_HILITE);
        gfx_text(lx, ly, ic->label, COL_WHITE, COL_XP_HILITE, 1);
        gfx_dotted_rect(lx - 4, ly - 3, lw + 8, 14, COL_WHITE);
    } else {
        gfx_text_shadow(lx, ly, ic->label, COL_WHITE, COL_BLACK, 1);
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

static void launch_app(const char *name) {
    const wm_app_t *a = wm_app_find(name);
    if (a) wm_app_launch(a);
}
static void cb_open_explorer(void *u) { (void)u; launch_app("Explorer"); }
static void cb_open_paint(void *u)    { (void)u; launch_app("Paint"); }
static void cb_open_about(void *u)    { (void)u; launch_app("About"); }
static void cb_open_display(void *u)  { (void)u; launch_app("Display"); }
static void cb_refresh(void *u)       { (void)u; g_selected = -1; wm_invalidate_all(); }
static void cb_arrange(void *u)       { (void)u; wm_invalidate_all(); }

int wm_desktop_handle(int mx, int my, int down) {
    if (!down) return 0;
    int i = icon_at(mx, my);
    if (i < 0) {
        g_last_click_idx = -1;
        if (g_selected != -1) { g_selected = -1; return 1; }
        return 0;
    }
    g_selected = i;
    uint64_t now = pit_ticks();
    if (g_last_click_idx == i && now - g_last_click_tick < DBLCLICK_TICKS) {
        launch_app(g_icons[i].launch);
        g_last_click_idx = -1;          // third click must start over
    } else {
        g_last_click_idx = i;
    }
    g_last_click_tick = now;
    return 1;
}

// called when WM detects a right-click on bare desktop
void wm_desktop_context(int mx, int my) {
    ctx_clear();
    ctx_add("Open My Computer",   cb_open_explorer, 0);
    ctx_add("New Paint document", cb_open_paint,    0);
    ctx_add_separator();
    ctx_add("Arrange Icons",      cb_arrange,       0);
    ctx_add("Refresh",            cb_refresh,       0);
    ctx_add_separator();
    ctx_add("Properties",         cb_open_display,  0);
    ctx_add("About SmolOS",       cb_open_about,    0);
    ctx_open(mx, my);
}
