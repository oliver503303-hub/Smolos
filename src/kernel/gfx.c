// SmolOS framebuffer primitives — pixels, rects, text.

#include "kernel.h"
#include "font.h"

static volatile uint8_t *g_fb;
static uint32_t g_pitch;
static uint32_t g_width;
static uint32_t g_height;
static uint32_t g_bpp;

void gfx_init(boot_info_t *bi) {
    g_fb     = (volatile uint8_t *)bi->fb_addr;
    g_pitch  = bi->pitch;
    g_width  = bi->width;
    g_height = bi->height;
    g_bpp    = bi->bpp;
}

uint64_t gfx_fb_phys(void)  { return (uint64_t)(uintptr_t)g_fb; }
uint64_t gfx_fb_size(void)  { return (uint64_t)g_pitch * (uint64_t)g_height; }

uint32_t gfx_w(void) { return g_width; }
uint32_t gfx_h(void) { return g_height; }

static inline void put_px(uint32_t x, uint32_t y, color_t c) {
    if (x >= g_width || y >= g_height) return;
    volatile uint8_t *p = g_fb + (size_t)y * g_pitch + (size_t)x * (g_bpp / 8);
    if (g_bpp == 32) {
        *(volatile uint32_t *)p = c;
    } else {
        // 24bpp little-endian: B,G,R
        p[0] = (uint8_t)(c & 0xFF);
        p[1] = (uint8_t)((c >> 8) & 0xFF);
        p[2] = (uint8_t)((c >> 16) & 0xFF);
    }
}

static inline color_t get_px(int x, int y) {
    if (x < 0 || y < 0 || (uint32_t)x >= g_width || (uint32_t)y >= g_height) return 0;
    volatile uint8_t *p = g_fb + (size_t)y * g_pitch + (size_t)x * (g_bpp / 8);
    if (g_bpp == 32) {
        return *(volatile uint32_t *)p & 0xFFFFFF;
    }
    return ((color_t)p[0]) | ((color_t)p[1] << 8) | ((color_t)p[2] << 16);
}

void    gfx_put_px(int x, int y, color_t c) { put_px((uint32_t)x, (uint32_t)y, c); }
color_t gfx_get_px(int x, int y)            { return get_px(x, y); }

void gfx_clear(color_t c) {
    for (uint32_t y = 0; y < g_height; y++)
        for (uint32_t x = 0; x < g_width; x++)
            put_px(x, y, c);
}

void gfx_fill(int x, int y, int w, int h, color_t c) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++)
            put_px((uint32_t)(x + i), (uint32_t)(y + j), c);
}

void gfx_hline(int x, int y, int w, color_t c) {
    for (int i = 0; i < w; i++) put_px((uint32_t)(x + i), (uint32_t)y, c);
}

void gfx_vline(int x, int y, int h, color_t c) {
    for (int j = 0; j < h; j++) put_px((uint32_t)x, (uint32_t)(y + j), c);
}

void gfx_rect(int x, int y, int w, int h, color_t c) {
    gfx_hline(x, y, w, c);
    gfx_hline(x, y + h - 1, w, c);
    gfx_vline(x, y, h, c);
    gfx_vline(x + w - 1, y, h, c);
}

// Win98-style 3D bevel: top-left light, bottom-right dark.
void gfx_bevel(int x, int y, int w, int h, bool sunken) {
    color_t tl = sunken ? COL_DARK_GRAY : COL_WHITE;
    color_t br = sunken ? COL_WHITE : COL_DARK_GRAY;
    gfx_hline(x, y, w, tl);
    gfx_vline(x, y, h, tl);
    gfx_hline(x, y + h - 1, w, br);
    gfx_vline(x + w - 1, y, h, br);
}

void gfx_char(int x, int y, char ch, color_t fg, color_t bg, int scale) {
    if (ch < FONT_FIRST || ch > FONT_LAST) ch = '?';
    const uint8_t *glyph = font8x8[(int)ch - FONT_FIRST];
    for (int row = 0; row < FONT_H; row++) {
        uint8_t bits = glyph[row];
        for (int col = 0; col < FONT_W; col++) {
            color_t c = (bits & (0x80 >> col)) ? fg : bg;
            for (int sy = 0; sy < scale; sy++)
                for (int sx = 0; sx < scale; sx++)
                    put_px((uint32_t)(x + col * scale + sx),
                           (uint32_t)(y + row * scale + sy), c);
        }
    }
}

void gfx_text(int x, int y, const char *s, color_t fg, color_t bg, int scale) {
    int cx = x;
    while (*s) {
        gfx_char(cx, y, *s, fg, bg, scale);
        cx += FONT_W * scale;
        s++;
    }
}

void gfx_gradient_h(int x, int y, int w, int h, color_t a, color_t b) {
    if (w <= 0 || h <= 0) return;
    for (int i = 0; i < w; i++) {
        int   ar = (a >> 16) & 0xFF, ag = (a >> 8) & 0xFF, ab = a & 0xFF;
        int   br = (b >> 16) & 0xFF, bg = (b >> 8) & 0xFF, bb = b & 0xFF;
        int   r  = ar + (br - ar) * i / w;
        int   g  = ag + (bg - ag) * i / w;
        int   bl = ab + (bb - ab) * i / w;
        color_t c = ((color_t)r << 16) | ((color_t)g << 8) | (color_t)bl;
        for (int j = 0; j < h; j++) put_px((uint32_t)(x + i), (uint32_t)(y + j), c);
    }
}

// 1-pixel dotted rectangle (used for "selected"/focus indicators).
void gfx_dotted_rect(int x, int y, int w, int h, color_t c) {
    for (int i = 0; i < w; i += 2) {
        put_px((uint32_t)(x + i), (uint32_t)y, c);
        put_px((uint32_t)(x + i), (uint32_t)(y + h - 1), c);
    }
    for (int j = 0; j < h; j += 2) {
        put_px((uint32_t)x, (uint32_t)(y + j), c);
        put_px((uint32_t)(x + w - 1), (uint32_t)(y + j), c);
    }
}

int gfx_text_width(const char *s, int scale) {
    int n = 0;
    while (s[n]) n++;
    return n * 8 * scale;
}

// Like gfx_text but stops drawing chars that don't fit in maxw pixels,
// substituting a trailing ellipsis.
void gfx_text_clip(int x, int y, int maxw, const char *s,
                   color_t fg, color_t bg, int scale) {
    int  cx = x;
    int  step = 8 * scale;
    int  end_x = x + maxw;
    int  i = 0;
    while (s[i]) {
        if (cx + step > end_x - 3 * step) {
            // running out of room — write "..." and stop
            for (int k = 0; k < 3 && cx + step <= end_x; k++) {
                gfx_char(cx, y, '.', fg, bg, scale);
                cx += step;
            }
            return;
        }
        gfx_char(cx, y, s[i], fg, bg, scale);
        cx += step;
        i++;
    }
}

// Same as gfx_text but skips drawing background pixels (transparent).
void gfx_text_t(int x, int y, const char *s, color_t fg, int scale) {
    int cx = x;
    while (*s) {
        if (*s >= FONT_FIRST && *s <= FONT_LAST) {
            const uint8_t *g = font8x8[(int)*s - FONT_FIRST];
            for (int row = 0; row < FONT_H; row++) {
                uint8_t bits = g[row];
                for (int col = 0; col < FONT_W; col++) {
                    if (bits & (0x80 >> col)) {
                        for (int sy = 0; sy < scale; sy++)
                            for (int sx = 0; sx < scale; sx++)
                                put_px((uint32_t)(cx + col * scale + sx),
                                       (uint32_t)(y + row * scale + sy), fg);
                    }
                }
            }
        }
        cx += FONT_W * scale;
        s++;
    }
}
