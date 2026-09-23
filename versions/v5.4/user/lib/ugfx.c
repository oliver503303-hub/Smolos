// SmolOS user runtime — drawing primitives, same API as the kernel's
// gfx.c but targeting the current window's 32-bit back-buffer.
//
// Coordinates are screen coordinates (apps compute them from the
// window's content rect), translated by the content origin and clipped
// to the content size, so an app can never draw outside its own window.

#include "kernel.h"
#include "font.h"

static uint32_t *g_fb;
static int g_stride, g_ox, g_oy, g_cw, g_ch;
static uint32_t g_screen_w = 1024, g_screen_h = 768;

void ugfx_set_target(uint32_t *fb, int stride, int ox, int oy, int cw, int ch) {
    g_fb = fb; g_stride = stride; g_ox = ox; g_oy = oy; g_cw = cw; g_ch = ch;
}
void ugfx_set_screen(uint32_t w, uint32_t h) { g_screen_w = w; g_screen_h = h; }

uint32_t gfx_w(void)   { return g_screen_w; }
uint32_t gfx_h(void)   { return g_screen_h; }
uint32_t gfx_bpp(void) { return 32; }

static inline void put_px(int x, int y, color_t c) {
    x -= g_ox; y -= g_oy;
    if (!g_fb || (unsigned)x >= (unsigned)g_cw || (unsigned)y >= (unsigned)g_ch) return;
    g_fb[(size_t)y * g_stride + x] = c;
}
static inline color_t get_px(int x, int y) {
    x -= g_ox; y -= g_oy;
    if (!g_fb || (unsigned)x >= (unsigned)g_cw || (unsigned)y >= (unsigned)g_ch) return 0;
    return g_fb[(size_t)y * g_stride + x] & 0xFFFFFF;
}
void    gfx_put_px(int x, int y, color_t c) { put_px(x, y, c); }
color_t gfx_get_px(int x, int y)            { return get_px(x, y); }

void gfx_fill(int x, int y, int w, int h, color_t c) {
    if (!g_fb) return;
    x -= g_ox; y -= g_oy;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (w <= 0 || h <= 0 || x >= g_cw || y >= g_ch) return;
    if (x + w > g_cw) w = g_cw - x;
    if (y + h > g_ch) h = g_ch - y;
    for (int j = 0; j < h; j++) {
        uint32_t *row = g_fb + (size_t)(y + j) * g_stride + x;
        for (int i = 0; i < w; i++) row[i] = c;
    }
}
void gfx_clear(color_t c) { gfx_fill(g_ox, g_oy, g_cw, g_ch, c); }
void gfx_hline(int x, int y, int w, color_t c) { gfx_fill(x, y, w, 1, c); }
void gfx_vline(int x, int y, int h, color_t c) { gfx_fill(x, y, 1, h, c); }
void gfx_rect(int x, int y, int w, int h, color_t c) {
    gfx_hline(x, y, w, c); gfx_hline(x, y + h - 1, w, c);
    gfx_vline(x, y, h, c); gfx_vline(x + w - 1, y, h, c);
}
void gfx_bevel(int x, int y, int w, int h, bool sunken) {
    color_t tl = sunken ? COL_DARK_GRAY : COL_WHITE;
    color_t br = sunken ? COL_WHITE : COL_DARK_GRAY;
    gfx_hline(x, y, w, tl); gfx_vline(x, y, h, tl);
    gfx_hline(x, y + h - 1, w, br); gfx_vline(x + w - 1, y, h, br);
}

void gfx_char(int x, int y, char ch, color_t fg, color_t bg, int scale) {
    if (ch < FONT_FIRST || ch > FONT_LAST) ch = '?';
    const uint8_t *glyph = font8x8[(int)ch - FONT_FIRST];
    for (int row = 0; row < FONT_H; row++) {
        uint8_t bits = glyph[row];
        int col = 0;
        while (col < FONT_W) {
            int run_bit = (bits >> (FONT_W - 1 - col)) & 1;
            int run_end = col + 1;
            while (run_end < FONT_W && ((bits >> (FONT_W - 1 - run_end)) & 1) == run_bit) run_end++;
            gfx_fill(x + col * scale, y + row * scale, (run_end - col) * scale, scale, run_bit ? fg : bg);
            col = run_end;
        }
    }
}
void gfx_text(int x, int y, const char *s, color_t fg, color_t bg, int scale) {
    if (!s) return;
    for (int cx = x; *s; s++, cx += FONT_W * scale) gfx_char(cx, y, *s, fg, bg, scale);
}
void gfx_text_t(int x, int y, const char *s, color_t fg, int scale) {
    if (!s) return;
    for (int cx = x; *s; s++, cx += FONT_W * scale) {
        if (*s < FONT_FIRST || *s > FONT_LAST) continue;
        const uint8_t *g = font8x8[(int)*s - FONT_FIRST];
        for (int row = 0; row < FONT_H; row++) {
            uint8_t bits = g[row];
            int col = 0;
            while (col < FONT_W) {
                int run_bit = (bits >> (FONT_W - 1 - col)) & 1;
                int run_end = col + 1;
                while (run_end < FONT_W && ((bits >> (FONT_W - 1 - run_end)) & 1) == run_bit) run_end++;
                if (run_bit) gfx_fill(cx + col * scale, y + row * scale, (run_end - col) * scale, scale, fg);
                col = run_end;
            }
        }
    }
}
int gfx_text_width(const char *s, int scale) { return s ? (int)strlen(s) * 8 * scale : 0; }
void gfx_text_clip(int x, int y, int maxw, const char *s, color_t fg, color_t bg, int scale) {
    if (!s) return;
    int step = 8 * scale;
    if (step <= 0 || maxw < step) return;
    int len = (int)strlen(s), fit = maxw / step;
    if (len <= fit) { gfx_text(x, y, s, fg, bg, scale); return; }
    int keep = fit - 3; if (keep < 0) keep = 0;
    int cx = x;
    for (int i = 0; i < keep; i++) { gfx_char(cx, y, s[i], fg, bg, scale); cx += step; }
    for (int k = 0; k < 3 && cx + step <= x + maxw; k++) { gfx_char(cx, y, '.', fg, bg, scale); cx += step; }
}
void gfx_text_shadow(int x, int y, const char *s, color_t fg, color_t shadow, int scale) {
    gfx_text_t(x + 1, y + 1, s, shadow, scale); gfx_text_t(x, y, s, fg, scale);
}
void gfx_text_bold(int x, int y, const char *s, color_t fg, int scale) {
    gfx_text_t(x, y, s, fg, scale); gfx_text_t(x + 1, y, s, fg, scale);
}

void gfx_gradient_h(int x, int y, int w, int h, color_t a, color_t b) {
    if (w <= 0 || h <= 0) return;
    int ar = (a >> 16) & 255, ag = (a >> 8) & 255, ab = a & 255;
    int br = (b >> 16) & 255, bg = (b >> 8) & 255, bb = b & 255;
    for (int i = 0; i < w; i++) {
        color_t c = ((color_t)(ar + (br - ar) * i / w) << 16) | ((color_t)(ag + (bg - ag) * i / w) << 8) | (color_t)(ab + (bb - ab) * i / w);
        gfx_fill(x + i, y, 1, h, c);
    }
}
void gfx_gradient_v(int x, int y, int w, int h, color_t a, color_t b) {
    if (w <= 0 || h <= 0) return;
    int ar = (a >> 16) & 255, ag = (a >> 8) & 255, ab = a & 255;
    int br = (b >> 16) & 255, bg = (b >> 8) & 255, bb = b & 255;
    for (int j = 0; j < h; j++) {
        color_t c = ((color_t)(ar + (br - ar) * j / h) << 16) | ((color_t)(ag + (bg - ag) * j / h) << 8) | (color_t)(ab + (bb - ab) * j / h);
        gfx_fill(x, y + j, w, 1, c);
    }
}
static const uint8_t inset_tab[9][8] = {
    {0}, {1}, {1,0}, {2,1,0}, {2,1,1,0}, {3,2,1,1,0},
    {4,2,1,1,0,0}, {4,3,2,1,1,0,0}, {5,3,2,2,1,1,0,0},
};
void gfx_fill_round(int x, int y, int w, int h, int r, color_t c) {
    if (w <= 0 || h <= 0) return;
    if (r > 8) r = 8;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r <= 0) { gfx_fill(x, y, w, h, c); return; }
    for (int j = 0; j < h; j++) {
        int d = j < r ? j : (j >= h - r ? h - 1 - j : r);
        int in = (d < r) ? inset_tab[r][d] : 0;
        gfx_fill(x + in, y + j, w - 2 * in, 1, c);
    }
}
void gfx_gradient_v_round(int x, int y, int w, int h, int r, int corners, color_t a, color_t b) {
    if (w <= 0 || h <= 0) return;
    if (r > 8) r = 8;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r < 0) r = 0;
    int ar = (a >> 16) & 255, ag = (a >> 8) & 255, ab = a & 255;
    int br = (b >> 16) & 255, bg = (b >> 8) & 255, bb = b & 255;
    for (int j = 0; j < h; j++) {
        int in = 0;
        if (r > 0) {
            if ((corners & 1) && j < r)          in = inset_tab[r][j];
            else if ((corners & 2) && j >= h - r) in = inset_tab[r][h - 1 - j];
        }
        color_t c = ((color_t)(ar + (br - ar) * j / h) << 16) | ((color_t)(ag + (bg - ag) * j / h) << 8) | (color_t)(ab + (bb - ab) * j / h);
        gfx_fill(x + in, y + j, w - 2 * in, 1, c);
    }
}
void gfx_dotted_rect(int x, int y, int w, int h, color_t c) {
    for (int i = 0; i < w; i += 2) { put_px(x + i, y, c); put_px(x + i, y + h - 1, c); }
    for (int j = 0; j < h; j += 2) { put_px(x, y + j, c); put_px(x + w - 1, y + j, c); }
}
void gfx_blit32(int x, int y, int w, int h, const uint32_t *src, int src_stride) {
    if (!src || w <= 0 || h <= 0) return;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) put_px(x + i, y + j, src[(size_t)j * src_stride + i]);
}
int gfx_image_decode(const smol_img_t *img, uint8_t *out, size_t cap) {
    if (!img || !out) return -1;
    size_t need = (size_t)img->w * img->h;
    if (cap < need) return -1;
    size_t o = 0;
    for (uint32_t i = 0; i + 1 < img->rle_len; i += 2) {
        uint32_t n = img->rle[i]; uint8_t v = img->rle[i + 1];
        if (o + n > need) return -1;
        for (uint32_t k = 0; k < n; k++) out[o++] = v;
    }
    return (o == need) ? 0 : -1;
}
void gfx_image_draw(int x, int y, const smol_img_t *img) {
    if (!img) return;
    int w = img->w, px = 0, py = 0;
    for (uint32_t i = 0; i + 1 < img->rle_len; i += 2) {
        int n = img->rle[i]; uint8_t v = img->rle[i + 1];
        if (n == 0) continue;
        if (px + n > w) n = w - px;
        if (v != img->transparent && v < img->ncol) {
            const uint8_t *p = img->pal + (size_t)v * 3;
            gfx_fill(x + px, y + py, n, 1, ((color_t)p[0] << 16) | ((color_t)p[1] << 8) | p[2]);
        }
        px += n;
        if (px >= w) { px = 0; py++; if (py >= img->h) return; }
    }
}
