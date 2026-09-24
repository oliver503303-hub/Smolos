// SmolOS Web Browser — pictures (stb_image, lib/stb) and gzip bodies.
//
// Pictures from the web are untrusted input. stb_image is compiled
// without file I/O, HDR, SIMD or thread-locals, for PNG / JPEG / GIF /
// BMP only, and with STBI_MAX_DIMENSIONS so a picture that claims to be
// huge is refused before memory is reserved for it. The size is checked
// again here against the browser's own limit and pixel budget.
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "browser.h"

#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_SIMD
#define STBI_NO_THREAD_LOCALS
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#define STBI_ONLY_BMP
#define STBI_MAX_DIMENSIONS IMG_MAX_DIM
#define STB_IMAGE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#pragma GCC diagnostic ignored "-Wtype-limits"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#include "../../lib/stb/stb_image.h"
#pragma GCC diagnostic pop

int image_sniff(const uint8_t *d, size_t n) {
    if (n >= 8 && !memcmp(d, "\x89PNG\r\n\x1a\n", 8)) return 1;
    if (n >= 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) return 1;
    if (n >= 6 && (!memcmp(d, "GIF87a", 6) || !memcmp(d, "GIF89a", 6))) return 1;
    if (n >= 2 && d[0] == 'B' && d[1] == 'M') return 1;
    return 0;
}

int image_decode(const uint8_t *data, size_t n, rgb_t bg, uint32_t **px, int *w, int *h, char *err, size_t errcap) {
    *px = 0; *w = *h = 0;
    if (n == 0 || n > 0x7FFFFFFF) { snprintf(err, errcap, "empty or too large"); return -1; }
    int iw, ih, comp;
    if (!stbi_info_from_memory(data, (int)n, &iw, &ih, &comp)) {
        snprintf(err, errcap, "not a PNG, JPEG, GIF or BMP picture (%s)", stbi_failure_reason() ? stbi_failure_reason() : "?");
        return -1;
    }
    if (iw <= 0 || ih <= 0 || iw > IMG_MAX_DIM || ih > IMG_MAX_DIM) { snprintf(err, errcap, "picture too large (%dx%d)", iw, ih); return -1; }
    int cw, ch, cc;
    uint8_t *rgba = stbi_load_from_memory(data, (int)n, &cw, &ch, &cc, 4);
    if (!rgba) { snprintf(err, errcap, "broken picture (%s)", stbi_failure_reason() ? stbi_failure_reason() : "?"); return -1; }
    if (cw != iw || ch != ih) { stbi_image_free(rgba); snprintf(err, errcap, "inconsistent picture size"); return -1; }
    uint32_t *out = (uint32_t *)malloc((size_t)cw * (size_t)ch * 4);
    if (!out) { stbi_image_free(rgba); snprintf(err, errcap, "out of memory"); return -1; }
    uint32_t br = (bg >> 16) & 255, bgg = (bg >> 8) & 255, bb = bg & 255;
    size_t np = (size_t)cw * (size_t)ch;
    for (size_t i = 0; i < np; i++) {
        uint32_t r = rgba[i * 4], g = rgba[i * 4 + 1], b = rgba[i * 4 + 2], a = rgba[i * 4 + 3];
        if (a != 255) {
            r = (r * a + br * (255 - a)) / 255;
            g = (g * a + bgg * (255 - a)) / 255;
            b = (b * a + bb * (255 - a)) / 255;
        }
        out[i] = (r << 16) | (g << 8) | b;
    }
    stbi_image_free(rgba);
    *px = out; *w = cw; *h = ch;
    return 0;
}

// Scaled copy for display: box filter down, nearest neighbour up.
int image_scaled(image_t *im, int w, int h) {
    if (!im->px || w <= 0 || h <= 0 || w > IMG_MAX_DIM || h > IMG_MAX_DIM) return -1;
    if (im->spx && im->sw == w && im->sh == h) return 0;
    if (im->spx && im->spx != im->px) free(im->spx);
    im->spx = 0;
    if (w == im->w && h == im->h) { im->spx = im->px; im->sw = w; im->sh = h; return 0; }
    uint32_t *o = (uint32_t *)malloc((size_t)w * (size_t)h * 4);
    if (!o) return -1;
    for (int y = 0; y < h; y++) {
        int y0 = (int)((int64_t)y * im->h / h), y1 = (int)((int64_t)(y + 1) * im->h / h);
        if (y1 <= y0) y1 = y0 + 1;
        if (y1 > im->h) y1 = im->h;
        for (int x = 0; x < w; x++) {
            int x0 = (int)((int64_t)x * im->w / w), x1 = (int)((int64_t)(x + 1) * im->w / w);
            if (x1 <= x0) x1 = x0 + 1;
            if (x1 > im->w) x1 = im->w;
            // at most 8x8 samples per output pixel keeps big shrinks quick
            int sx = (x1 - x0 + 7) / 8, sy = (y1 - y0 + 7) / 8;
            uint32_t r = 0, g = 0, b = 0, cnt = 0;
            for (int yy = y0; yy < y1; yy += sy)
                for (int xx = x0; xx < x1; xx += sx) {
                    uint32_t p = im->px[(size_t)yy * im->w + xx];
                    r += p >> 16 & 255; g += p >> 8 & 255; b += p & 255; cnt++;
                }
            o[(size_t)y * w + x] = ((r / cnt) << 16) | ((g / cnt) << 8) | (b / cnt);
        }
    }
    im->spx = o; im->sw = w; im->sh = h;
    return 0;
}

void image_free(image_t *im) {
    if (im->spx && im->spx != im->px) free(im->spx);
    free(im->px);
    im->px = im->spx = 0;
}

// gzip (RFC 1952) or deflate (zlib RFC 1950 / raw RFC 1951) body -> out,
// never more than max_out bytes.
int gunzip(const uint8_t *in, size_t n, int deflate_enc, size_t max_out, buf_t *out) {
    size_t pos = 0;
    int zlib = 0;
    if (n > 0x7FFFFFFF || max_out > 0x7FFFFFFF) return -1;
    if (!deflate_enc) {
        if (n < 18 || in[0] != 0x1F || in[1] != 0x8B || in[2] != 8) return -1;
        uint8_t fl = in[3];
        pos = 10;
        if (fl & 4) { if (pos + 2 > n) return -1; pos += 2 + (size_t)(in[pos] | in[pos + 1] << 8); }
        if (fl & 8) { while (pos < n && in[pos]) pos++; pos++; }
        if (fl & 16) { while (pos < n && in[pos]) pos++; pos++; }
        if (fl & 2) pos += 2;
        if (pos + 8 > n) return -1;
        n -= 8;                                     // CRC32 + ISIZE trailer
    } else {
        zlib = n >= 2 && (in[0] & 0x0F) == 8 && ((in[0] << 8) | in[1]) % 31 == 0;
    }
    size_t size = (n - pos) * 4;
    if (size < 65536) size = 65536;
    if (size > max_out) size = max_out;
    for (;;) {
        char *o = (char *)malloc(size);
        if (!o) return -1;
        int r = zlib ? stbi_zlib_decode_buffer(o, (int)size, (const char *)in + pos, (int)(n - pos))
                     : stbi_zlib_decode_noheader_buffer(o, (int)size, (const char *)in + pos, (int)(n - pos));
        if (r >= 0) {
            int ok = buf_put(out, o, (size_t)r) == 0 && buf_put(out, "", 0) == 0;
            free(o);
            return ok ? 0 : -1;
        }
        free(o);
        const char *why = stbi_failure_reason();
        if (!why || strcmp(why, "output buffer limit") || size >= max_out) return -1;
        size = size * 2 > max_out ? max_out : size * 2;
    }
}
