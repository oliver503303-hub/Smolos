// SmolOS — Paint. A toy MS-Paint clone:
//   - paintable canvas backed by a memory bitmap
//   - tool palette: pencil / brush / line / rect / fill rect / circle /
//     erase / fill bucket / spray / pick
//   - 28-color palette + active fg/bg
//   - File menu: New, Save (.bmp-ish — actually our own raw RGB), Save as PNG
//
// We don't actually emit BMP/PNG; we save the raw RGB into a ramfs file.

#include "kernel.h"
#include "wm.h"

static int isqrt_simple(int n);

#define CANVAS_W   480
#define CANVAS_H   300

typedef enum {
    TL_PENCIL = 0, TL_BRUSH, TL_LINE, TL_RECT, TL_FILL_RECT, TL_CIRCLE,
    TL_ERASE, TL_BUCKET, TL_SPRAY, TL_PICK,
    TL_COUNT,
} pt_tool_t;

typedef struct {
    color_t fg, bg;
    pt_tool_t tool;
    int     drawing;
    int     start_x, start_y;
    int     last_x, last_y;
    int     thickness;
    // layout origins, recomputed from the content rect on every event
    int     tool_x, tool_y;
    int     pal_x,  pal_y;
    int     canvas_x, canvas_y;
    color_t pixels[CANVAS_H][CANVAS_W];
} pt_state_t;

#define PALETTE_COLS 14
static const color_t palette[28] = {
    COL_BLACK, 0x808080, COL_RED,    0xFFFF80,
    0x00FF00,  0x80FF00, 0x00FFFF,   0x0080FF,
    COL_BLUE,  0x8000FF, COL_YELLOW, 0xFF00FF,
    0x808000,  0x008080,
    0xFFFFFF,  0xC0C0C0, 0x800000,   0x808040,
    0x008000,  0x408040, 0x008080,   0x004080,
    0x000080,  0x400080, 0x808080,   0x804040,
    0x404040,  0x808080,
};

static color_t pt_get(pt_state_t *s, int x, int y) {
    if (x < 0 || y < 0 || x >= CANVAS_W || y >= CANVAS_H) return COL_WHITE;
    return s->pixels[y][x];
}
static void pt_set(pt_state_t *s, int x, int y, color_t c) {
    if (x < 0 || y < 0 || x >= CANVAS_W || y >= CANVAS_H) return;
    s->pixels[y][x] = c;
}

static void pt_clear(pt_state_t *s, color_t c) {
    for (int y = 0; y < CANVAS_H; y++)
        for (int x = 0; x < CANVAS_W; x++) s->pixels[y][x] = c;
}

// Bresenham line.
static void pt_line(pt_state_t *s, int x0, int y0, int x1, int y1, color_t c) {
    int dx = x1 - x0, dy = y1 - y0;
    int sx = dx > 0 ? 1 : -1; if (dx < 0) dx = -dx;
    int sy = dy > 0 ? 1 : -1; if (dy < 0) dy = -dy;
    int err = dx - dy;
    while (1) {
        pt_set(s, x0, y0, c);
        if (s->thickness > 1) {
            for (int t = -s->thickness / 2; t <= s->thickness / 2; t++) {
                pt_set(s, x0 + t, y0, c);
                pt_set(s, x0, y0 + t, c);
            }
        }
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 <  dx) { err += dx; y0 += sy; }
    }
}

static void pt_rect(pt_state_t *s, int x0, int y0, int x1, int y1,
                    color_t c, int filled) {
    if (x1 < x0) { int t = x0; x0 = x1; x1 = t; }
    if (y1 < y0) { int t = y0; y0 = y1; y1 = t; }
    if (filled) {
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) pt_set(s, x, y, c);
    } else {
        for (int x = x0; x <= x1; x++) { pt_set(s, x, y0, c); pt_set(s, x, y1, c); }
        for (int y = y0; y <= y1; y++) { pt_set(s, x0, y, c); pt_set(s, x1, y, c); }
    }
}

static void pt_circle(pt_state_t *s, int cx, int cy, int r, color_t c) {
    int x = r, y = 0, err = 0;
    while (x >= y) {
        pt_set(s, cx + x, cy + y, c); pt_set(s, cx + y, cy + x, c);
        pt_set(s, cx - y, cy + x, c); pt_set(s, cx - x, cy + y, c);
        pt_set(s, cx - x, cy - y, c); pt_set(s, cx - y, cy - x, c);
        pt_set(s, cx + y, cy - x, c); pt_set(s, cx + x, cy - y, c);
        if (err <= 0) { y++; err += 2 * y + 1; }
        else          { x--; err -= 2 * x + 1; }
    }
}

static void pt_spray(pt_state_t *s, int x, int y, color_t c) {
    static uint32_t seed = 0x1234;
    for (int k = 0; k < 24; k++) {
        seed = seed * 1103515245 + 12345;
        int dx = (int)(seed >> 16) % 11 - 5;
        seed = seed * 1103515245 + 12345;
        int dy = (int)(seed >> 16) % 11 - 5;
        if (dx * dx + dy * dy <= 25) pt_set(s, x + dx, y + dy, c);
    }
}

// Iterative flood fill on a stack we keep in static memory.
#define FILL_STACK 32768
static int fill_sx[FILL_STACK];
static int fill_sy[FILL_STACK];
static void pt_bucket(pt_state_t *s, int x, int y, color_t to) {
    color_t from = pt_get(s, x, y);
    if (from == to) return;
    int sp = 0;
    fill_sx[sp] = x; fill_sy[sp] = y; sp++;
    while (sp > 0) {
        sp--;
        int px = fill_sx[sp], py = fill_sy[sp];
        if (px < 0 || py < 0 || px >= CANVAS_W || py >= CANVAS_H) continue;
        if (s->pixels[py][px] != from) continue;
        s->pixels[py][px] = to;
        if (sp + 4 < FILL_STACK) {
            fill_sx[sp] = px + 1; fill_sy[sp] = py; sp++;
            fill_sx[sp] = px - 1; fill_sy[sp] = py; sp++;
            fill_sx[sp] = px; fill_sy[sp] = py + 1; sp++;
            fill_sx[sp] = px; fill_sy[sp] = py - 1; sp++;
        }
    }
}

// ---------- chrome ----------
static const char *tool_names[TL_COUNT] = {
    "Pencil", "Brush", "Line", "Rect", "FillR", "Circle",
    "Erase", "Bucket", "Spray", "Pick",
};

static void draw_tools(pt_state_t *s) {
    int x = s->tool_x, y = s->tool_y;
    for (int i = 0; i < TL_COUNT; i++) {
        int tx = x + (i % 2) * 32;
        int ty = y + (i / 2) * 32;
        if ((int)s->tool == i) wm_draw_panel_sunken(tx, ty, 30, 30);
        else                   wm_draw_panel_raised(tx, ty, 30, 30);
        // tiny tool icon: just first letter
        gfx_text(tx + 8, ty + 11, tool_names[i], COL_BLACK, COL_LIGHT_GRAY, 1);
    }
}

static void draw_palette(pt_state_t *s) {
    for (int i = 0; i < 28; i++) {
        int px = s->pal_x + (i % PALETTE_COLS) * 18;
        int py = s->pal_y + (i / PALETTE_COLS) * 18;
        gfx_fill(px, py, 16, 16, palette[i]);
        gfx_rect(px, py, 16, 16, COL_BLACK);
        if (palette[i] == s->fg) gfx_dotted_rect(px - 1, py - 1, 18, 18, COL_WHITE);
    }
    // active swatch
    gfx_fill(s->pal_x - 36, s->pal_y, 12, 12, s->fg);
    gfx_rect(s->pal_x - 36, s->pal_y, 12, 12, COL_BLACK);
    gfx_fill(s->pal_x - 28, s->pal_y + 6, 12, 12, s->bg);
    gfx_rect(s->pal_x - 28, s->pal_y + 6, 12, 12, COL_BLACK);
}

static void blit_canvas(pt_state_t *s) {
    for (int y = 0; y < CANVAS_H; y++)
        for (int x = 0; x < CANVAS_W; x++)
            gfx_put_px(s->canvas_x + x, s->canvas_y + y, s->pixels[y][x]);
}

// Layout origins for the current window geometry. Paint and hit tests
// both go through this so two instances can't confuse each other.
static void pt_layout(window_t *w, pt_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    (void)cw;
    s->tool_x = cx + 6;
    s->tool_y = cy + 6;
    s->pal_x  = cx + 110;
    s->pal_y  = cy + ch - 40;
    s->canvas_x = cx + 80;
    s->canvas_y = cy + 6;
}

static void draw_chrome(window_t *w, pt_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    wm_draw_panel_sunken(s->canvas_x - 2, s->canvas_y - 2, CANVAS_W + 4, CANVAS_H + 4);
    blit_canvas(s);
    draw_tools(s);
    draw_palette(s);
    // status bar
    int sb = cy + ch - 16;
    gfx_fill(cx, sb, cw, 16, COL_LIGHT_GRAY);
    char buf[64];
    ksnprintf(buf, sizeof(buf), "  %s  thickness=%d", tool_names[s->tool], s->thickness);
    gfx_text(cx + 6, sb + 4, buf, COL_BLACK, COL_LIGHT_GRAY, 1);
}

// ---------- Save ----------
static void pt_save(const char *name, void *user) {
    pt_state_t *s = (pt_state_t *)user;
    // crude: save first 1024 pixels (3 KB) — this hits ramfs cap of 4 KiB.
    fs_write(name, s->pixels, sizeof(s->pixels) > 4096 ? 4096 : sizeof(s->pixels));
    wm_msgbox("Paint", "Saved (truncated to ramfs cap of 4 KiB).");
}

static int pt_in_canvas(pt_state_t *s, int mx, int my, int *cx, int *cy) {
    if (mx < s->canvas_x || my < s->canvas_y) return 0;
    int x = mx - s->canvas_x, y = my - s->canvas_y;
    if (x >= CANVAS_W || y >= CANVAS_H) return 0;
    *cx = x; *cy = y;
    return 1;
}

static int pt_event(window_t *w, wm_msg_t *m) {
    pt_state_t *s = (pt_state_t *)w->user;
    pt_layout(w, s);
    switch (m->type) {
        case WM_EVT_PAINT: draw_chrome(w, s); return 0;
        case WM_EVT_MOUSE_DOWN: {
            // tool select?
            for (int i = 0; i < TL_COUNT; i++) {
                int tx = s->tool_x + (i % 2) * 32;
                int ty = s->tool_y + (i / 2) * 32;
                if (m->x >= tx && m->x < tx + 30 && m->y >= ty && m->y < ty + 30) {
                    s->tool = (pt_tool_t)i;
                    wm_invalidate(w);
                    return 0;
                }
            }
            // palette select?
            for (int i = 0; i < 28; i++) {
                int px = s->pal_x + (i % PALETTE_COLS) * 18;
                int py = s->pal_y + (i / PALETTE_COLS) * 18;
                if (m->x >= px && m->x < px + 16 && m->y >= py && m->y < py + 16) {
                    if (m->button == 2) s->bg = palette[i];
                    else                s->fg = palette[i];
                    wm_invalidate(w);
                    return 0;
                }
            }
            // canvas click
            int cx, cy;
            if (pt_in_canvas(s, m->x, m->y, &cx, &cy)) {
                s->drawing = 1;
                s->start_x = cx; s->start_y = cy;
                s->last_x  = cx; s->last_y  = cy;
                color_t c = (m->button == 2) ? s->bg : s->fg;
                if (s->tool == TL_PENCIL) pt_set(s, cx, cy, c);
                else if (s->tool == TL_BRUSH) pt_rect(s, cx - 2, cy - 2, cx + 2, cy + 2, c, 1);
                else if (s->tool == TL_ERASE) pt_rect(s, cx - 4, cy - 4, cx + 4, cy + 4, s->bg, 1);
                else if (s->tool == TL_BUCKET) pt_bucket(s, cx, cy, c);
                else if (s->tool == TL_SPRAY) pt_spray(s, cx, cy, c);
                else if (s->tool == TL_PICK)  s->fg = pt_get(s, cx, cy);
                wm_invalidate(w);
            }
            return 0;
        }
        case WM_EVT_MOUSE_MOVE: {
            // freehand: keep laying down segments while the button is held
            if (!s->drawing) return 0;
            if (s->tool != TL_PENCIL && s->tool != TL_BRUSH) return 0;
            int cx, cy;
            if (!pt_in_canvas(s, m->x, m->y, &cx, &cy)) return 0;
            color_t c = s->fg;
            pt_line(s, s->last_x, s->last_y, cx, cy, c);
            if (s->tool == TL_BRUSH) pt_rect(s, cx - 2, cy - 2, cx + 2, cy + 2, c, 1);
            s->last_x = cx; s->last_y = cy;
            wm_invalidate(w);
            return 0;
        }
        case WM_EVT_MOUSE_UP: {
            if (!s->drawing) return 0;
            int cx, cy;
            if (pt_in_canvas(s, m->x, m->y, &cx, &cy)) {
                color_t c = s->fg;
                if (s->tool == TL_LINE)       pt_line(s, s->start_x, s->start_y, cx, cy, c);
                else if (s->tool == TL_RECT)  pt_rect(s, s->start_x, s->start_y, cx, cy, c, 0);
                else if (s->tool == TL_FILL_RECT) pt_rect(s, s->start_x, s->start_y, cx, cy, c, 1);
                else if (s->tool == TL_CIRCLE) {
                    int dx = cx - s->start_x, dy = cy - s->start_y;
                    int r = isqrt_simple(dx * dx + dy * dy);
                    pt_circle(s, s->start_x, s->start_y, r, c);
                }
            }
            s->drawing = 0;
            wm_invalidate(w);
            return 0;
        }
        case WM_EVT_KEY:
            if (m->ch == 's' || m->ch == 'S') {
                wm_prompt("Save", "Filename:", "drawing.raw", pt_save, s);
            } else if (m->ch == 'c' || m->ch == 'C') {
                pt_clear(s, s->bg);
                wm_invalidate(w);
            } else if (m->ch == '+') {
                s->thickness++; if (s->thickness > 8) s->thickness = 8;
                wm_invalidate(w);
            } else if (m->ch == '-') {
                s->thickness--; if (s->thickness < 1) s->thickness = 1;
                wm_invalidate(w);
            }
            return 0;
        case WM_EVT_BLUR:
            // a release outside the window never reaches us as MOUSE_UP
            s->drawing = 0;
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

static int isqrt_simple(int n) {
    if (n < 2) return n;
    int lo = 0, hi = n, r = 0;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if ((long)mid * mid <= n) { r = mid; lo = mid + 1; } else hi = mid - 1;
    }
    return r;
}

void paint_launch(void) {
    pt_state_t *s = (pt_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    s->fg = COL_BLACK; s->bg = COL_WHITE; s->thickness = 1; s->tool = TL_PENCIL;
    pt_clear(s, COL_WHITE);
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = CANVAS_W + 130;
    int h = CANVAS_H + 100;
    if (!wm_create("untitled - Paint",
                   (W - w) / 2, (H - h) / 2 - 20,
                   w, h, COL_LIGHT_GRAY, pt_event, s)) { kfree(s); return; }
}
