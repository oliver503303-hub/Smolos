// SmolOS framebuffer primitives — pixels, rects, text.
//
// In v1.3 text-only fallback (BOOT_FLAG_TEXT_ONLY) we DON'T initialise
// any framebuffer at all. gfx_w/gfx_h return 0 so every existing
// `if (W && H)` guard already in the codebase (e.g. panic.c) skips the
// graphics path. New code should also call boot_text_only() to branch
// before laying out a window.

#include "kernel.h"
#include "font.h"

static volatile uint8_t *g_fb;
static uint32_t g_pitch;
static uint32_t g_width;
static uint32_t g_height;
static uint32_t g_bpp;
static int      g_text_only;

void gfx_init(boot_info_t *bi) {
    if (bi->flags & BOOT_FLAG_TEXT_ONLY) {
        g_text_only = 1;
        // tcon_init owns the text framebuffer. Leave the gfx state at
        // zero so gfx_w()/gfx_h() return 0 and every consumer skips.
        return;
    }
    g_text_only = 0;
    g_fb     = (volatile uint8_t *)bi->fb_addr;
    g_pitch  = bi->pitch;
    g_width  = bi->width;
    g_height = bi->height;
    g_bpp    = bi->bpp;
}

int boot_text_only(void) { return g_text_only; }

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

// Plain scanline filler used by gfx_clear / gfx_fill. The previous
// per-pixel `put_px` path issued one C call (with bounds-check) per
// pixel, so a 1024x768 clear took 30+ seconds on QEMU TCG without KVM.
// Walking each scanline in a tight inline loop is ~50x faster on real
// HW and KVM; on TCG-without-display it's still slow but functional.
// Note: 24bpp with byte-stores is unavoidable — VBE 1.2 does not
// guarantee a 32bpp linear mode at this resolution and we can't widen
// the writes without re-checking pixel alignment. 32bpp callers get
// the fast 4-byte path automatically.
static void fill_row(volatile uint8_t *base, uint32_t pitch,
                     int x, int y, int w, int h, color_t c) {
    if (h <= 0 || w <= 0) return;
    int bytes_per_px = (int)(g_bpp / 8);
    if (g_bpp == 32) {
        for (int j = 0; j < h; j++) {
            volatile uint32_t *p = (volatile uint32_t *)
                (base + (size_t)(y + j) * pitch + (size_t)x * 4);
            for (int i = 0; i < w; i++) p[i] = c;
        }
    } else {
        uint8_t b = (uint8_t)(c & 0xFF);
        uint8_t g = (uint8_t)((c >> 8) & 0xFF);
        uint8_t r = (uint8_t)((c >> 16) & 0xFF);
        for (int j = 0; j < h; j++) {
            volatile uint8_t *p = base + (size_t)(y + j) * pitch
                                       + (size_t)x * bytes_per_px;
            for (int i = 0; i < w; i++) {
                p[i * 3 + 0] = b;
                p[i * 3 + 1] = g;
                p[i * 3 + 2] = r;
            }
        }
    }
}

void gfx_clear(color_t c) {
    fill_row(g_fb, g_pitch, 0, 0, (int)g_width, (int)g_height, c);
}

void gfx_fill(int x, int y, int w, int h, color_t c) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (w <= 0 || h <= 0) return;
    if ((uint32_t)x >= g_width || (uint32_t)y >= g_height) return;
    if ((uint32_t)(x + w) > g_width)  w = (int)g_width  - x;
    if ((uint32_t)(y + h) > g_height) h = (int)g_height - y;
    fill_row(g_fb, g_pitch, x, y, w, h, c);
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

// Coalesce horizontal runs of same-coloured pixels into a single
// gfx_fill call. The previous implementation issued one put_px per
// pixel — at 1024x768x24bpp the per-call MMIO overhead in QEMU TCG
// made splash-screen text take tens of seconds. Run-length grouping
// turns each scaled glyph row into at most FONT_W fills (and usually
// far fewer when bits are clumped).
void gfx_char(int x, int y, char ch, color_t fg, color_t bg, int scale) {
    if (ch < FONT_FIRST || ch > FONT_LAST) ch = '?';
    const uint8_t *glyph = font8x8[(int)ch - FONT_FIRST];
    for (int row = 0; row < FONT_H; row++) {
        uint8_t bits = glyph[row];
        int col = 0;
        while (col < FONT_W) {
            int run_bit = (bits >> (FONT_W - 1 - col)) & 1;
            int run_end = col + 1;
            while (run_end < FONT_W &&
                   ((bits >> (FONT_W - 1 - run_end)) & 1) == run_bit) {
                run_end++;
            }
            color_t c = run_bit ? fg : bg;
            gfx_fill(x + col * scale, y + row * scale,
                     (run_end - col) * scale, scale, c);
            col = run_end;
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
// Uses the same per-row run-length coalescing as gfx_char above —
// vital for keeping splash / panic / start-menu text fast under TCG.
void gfx_text_t(int x, int y, const char *s, color_t fg, int scale) {
    int cx = x;
    while (*s) {
        if (*s >= FONT_FIRST && *s <= FONT_LAST) {
            const uint8_t *g = font8x8[(int)*s - FONT_FIRST];
            for (int row = 0; row < FONT_H; row++) {
                uint8_t bits = g[row];
                int col = 0;
                while (col < FONT_W) {
                    int run_bit = (bits >> (FONT_W - 1 - col)) & 1;
                    int run_end = col + 1;
                    while (run_end < FONT_W &&
                           ((bits >> (FONT_W - 1 - run_end)) & 1) == run_bit) {
                        run_end++;
                    }
                    if (run_bit) {
                        gfx_fill(cx + col * scale, y + row * scale,
                                 (run_end - col) * scale, scale, fg);
                    }
                    col = run_end;
                }
            }
        }
        cx += FONT_W * scale;
        s++;
    }
}
