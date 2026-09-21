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
    int ar = (a >> 16) & 0xFF, ag = (a >> 8) & 0xFF, ab = a & 0xFF;
    int br = (b >> 16) & 0xFF, bg = (b >> 8) & 0xFF, bb = b & 0xFF;
    for (int i = 0; i < w; i++) {
        int   r  = ar + (br - ar) * i / w;
        int   g  = ag + (bg - ag) * i / w;
        int   bl = ab + (bb - ab) * i / w;
        color_t c = ((color_t)r << 16) | ((color_t)g << 8) | (color_t)bl;
        gfx_fill(x + i, y, 1, h, c);
    }
}

void gfx_gradient_v(int x, int y, int w, int h, color_t a, color_t b) {
    if (w <= 0 || h <= 0) return;
    int ar = (a >> 16) & 0xFF, ag = (a >> 8) & 0xFF, ab = a & 0xFF;
    int br = (b >> 16) & 0xFF, bg = (b >> 8) & 0xFF, bb = b & 0xFF;
    for (int j = 0; j < h; j++) {
        int   r  = ar + (br - ar) * j / h;
        int   g  = ag + (bg - ag) * j / h;
        int   bl = ab + (bb - ab) * j / h;
        color_t c = ((color_t)r << 16) | ((color_t)g << 8) | (color_t)bl;
        gfx_fill(x, y + j, w, 1, c);
    }
}

// Rounded-corner filled rectangle. Corner profile is a quarter circle
// approximated per scanline; r is clamped to 8 and to half the size.
void gfx_fill_round(int x, int y, int w, int h, int r, color_t c) {
    if (w <= 0 || h <= 0) return;
    if (r > 8) r = 8;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r <= 0) { gfx_fill(x, y, w, h, c); return; }
    // inset per row for the top r rows (mirrored at the bottom)
    static const uint8_t inset_tab[9][8] = {
        {0},
        {1},
        {1,0},
        {2,1,0},
        {2,1,1,0},
        {3,2,1,1,0},
        {4,2,1,1,0,0},
        {4,3,2,1,1,0,0},
        {5,3,2,2,1,1,0,0},
    };
    for (int j = 0; j < h; j++) {
        int d = j < r ? j : (j >= h - r ? h - 1 - j : r);
        int in = (d < r) ? inset_tab[r][d] : 0;
        gfx_fill(x + in, y + j, w - 2 * in, 1, c);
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
    int  step = 8 * scale;
    if (step <= 0 || maxw < step) return;
    int  len = 0;
    while (s[len]) len++;
    int  fit = maxw / step;                 // glyphs that fit outright
    if (len <= fit) {
        gfx_text(x, y, s, fg, bg, scale);
        return;
    }
    // Doesn't fit: keep (fit - 3) glyphs and append "..." (or as many
    // dots as there is room for when maxw is tiny).
    int keep = fit - 3;
    if (keep < 0) keep = 0;
    int cx = x;
    for (int i = 0; i < keep; i++) { gfx_char(cx, y, s[i], fg, bg, scale); cx += step; }
    for (int k = 0; k < 3 && cx + step <= x + maxw; k++) { gfx_char(cx, y, '.', fg, bg, scale); cx += step; }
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

uint32_t gfx_bpp(void) { return g_bpp; }

// Bulk copy of 0xRRGGBB pixels into the framebuffer. Clips to the
// screen; the source is indexed relative to the unclipped (x, y).
void gfx_blit32(int x, int y, int w, int h, const uint32_t *src, int src_stride) {
    if (!g_fb || !src || w <= 0 || h <= 0) return;
    int sx0 = 0, sy0 = 0;
    if (x < 0) { sx0 = -x; w += x; x = 0; }
    if (y < 0) { sy0 = -y; h += y; y = 0; }
    if (w <= 0 || h <= 0) return;
    if ((uint32_t)x >= g_width || (uint32_t)y >= g_height) return;
    if ((uint32_t)(x + w) > g_width)  w = (int)g_width  - x;
    if ((uint32_t)(y + h) > g_height) h = (int)g_height - y;
    for (int j = 0; j < h; j++) {
        const uint32_t *row = src + (size_t)(sy0 + j) * (size_t)src_stride + sx0;
        volatile uint8_t *dst = g_fb + (size_t)(y + j) * g_pitch + (size_t)x * (g_bpp / 8);
        if (g_bpp == 32) {
            volatile uint32_t *d32 = (volatile uint32_t *)dst;
            for (int i = 0; i < w; i++) d32[i] = row[i];
        } else {
            for (int i = 0; i < w; i++) {
                color_t c = row[i];
                dst[i * 3 + 0] = (uint8_t)(c & 0xFF);
                dst[i * 3 + 1] = (uint8_t)((c >> 8) & 0xFF);
                dst[i * 3 + 2] = (uint8_t)((c >> 16) & 0xFF);
            }
        }
    }
}

int gfx_image_decode(const smol_img_t *img, uint8_t *out, size_t cap) {
    if (!img || !out) return -1;
    size_t need = (size_t)img->w * img->h;
    if (cap < need) return -1;
    size_t o = 0;
    for (uint32_t i = 0; i + 1 < img->rle_len; i += 2) {
        uint32_t n = img->rle[i];
        uint8_t  v = img->rle[i + 1];
        if (o + n > need) return -1;
        for (uint32_t k = 0; k < n; k++) out[o++] = v;
    }
    return (o == need) ? 0 : -1;
}

static inline color_t img_col(const smol_img_t *img, uint8_t idx) {
    if (idx >= img->ncol) return 0;
    const uint8_t *p = img->pal + (size_t)idx * 3;
    return ((color_t)p[0] << 16) | ((color_t)p[1] << 8) | (color_t)p[2];
}

// Draw straight from the RLE stream: each run is one gfx_fill, so a
// 32x32 icon costs a few dozen fills rather than a thousand put_px.
void gfx_image_draw(int x, int y, const smol_img_t *img) {
    if (!img || !g_fb) return;
    int w = img->w;
    int px = 0, py = 0;
    for (uint32_t i = 0; i + 1 < img->rle_len; i += 2) {
        int     n = img->rle[i];
        uint8_t v = img->rle[i + 1];
        if (n == 0) continue;
        if (px + n > w) n = w - px;              // malformed run: clamp
        if (v != img->transparent)
            gfx_fill(x + px, y + py, n, 1, img_col(img, v));
        px += n;
        if (px >= w) { px = 0; py++; if (py >= img->h) return; }
    }
}

void gfx_text_shadow(int x, int y, const char *s, color_t fg, color_t shadow, int scale) {
    gfx_text_t(x + 1, y + 1, s, shadow, scale);
    gfx_text_t(x, y, s, fg, scale);
}

// Pseudo-bold: draw twice, one pixel apart. Background must already be
// painted (transparent draw).
void gfx_text_bold(int x, int y, const char *s, color_t fg, int scale) {
    gfx_text_t(x, y, s, fg, scale);
    gfx_text_t(x + 1, y, s, fg, scale);
}

// Vertical gradient with rounded corners (same profile as gfx_fill_round).
// `corners` bitmask: 1 = top, 2 = bottom.
void gfx_gradient_v_round(int x, int y, int w, int h, int r, int corners,
                          color_t a, color_t b) {
    if (w <= 0 || h <= 0) return;
    if (r > 8) r = 8;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r < 0) r = 0;
    static const uint8_t inset_tab[9][8] = {
        {0}, {1}, {1,0}, {2,1,0}, {2,1,1,0}, {3,2,1,1,0},
        {4,2,1,1,0,0}, {4,3,2,1,1,0,0}, {5,3,2,2,1,1,0,0},
    };
    int ar = (a >> 16) & 0xFF, ag = (a >> 8) & 0xFF, ab = a & 0xFF;
    int br = (b >> 16) & 0xFF, bg = (b >> 8) & 0xFF, bb = b & 0xFF;
    for (int j = 0; j < h; j++) {
        int in = 0;
        if (r > 0) {
            if ((corners & 1) && j < r)          in = inset_tab[r][j];
            else if ((corners & 2) && j >= h - r) in = inset_tab[r][h - 1 - j];
        }
        int   rr = ar + (br - ar) * j / h;
        int   gg = ag + (bg - ag) * j / h;
        int   bl = ab + (bb - ab) * j / h;
        color_t c = ((color_t)rr << 16) | ((color_t)gg << 8) | (color_t)bl;
        gfx_fill(x + in, y + j, w - 2 * in, 1, c);
    }
}
