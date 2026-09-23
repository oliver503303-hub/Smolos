// SmolOS Web Browser — drawing: toolbar, page, form controls, scroll bar,
// status bar. All coordinates here are content-relative; the gfx layer
// takes screen coordinates, so everything is offset by the window's
// content origin, and the page is clipped to its viewport by pointing
// the gfx target at that rectangle only.
#include <string.h>
#include <stdio.h>
#include "ui.h"
#include "font.h"

#define NBSP '\x1F'
static int OX, OY;                  // content origin on the screen

// ---------------------------------------------------------------
// Geometry
// ---------------------------------------------------------------
void ui_view(rect_t *r) {
    r->x = 0; r->y = TB_H;
    r->w = U.win->cw - SCROLL_W; r->h = U.win->ch - TB_H - SB_H;
    if (r->w < 16) r->w = 16;
    if (r->h < 16) r->h = 16;
}
rect_t ui_button(int id) {
    rect_t r = { 0, 5, 0, 24 };
    int cw = U.win->cw;
    switch (id) {
    case BTN_BACK:   r.x = 4;   r.w = 44; break;
    case BTN_FWD:    r.x = 50;  r.w = 36; break;
    case BTN_RELOAD: r.x = 88;  r.w = 56; break;
    case BTN_HOME:   r.x = 146; r.w = 44; break;
    case BTN_LOCK:   r.x = 196; r.w = 22; break;
    case BTN_ADDR:   r.x = 220; r.w = cw - 220 - 42; if (r.w < 40) r.w = 40; break;
    case BTN_GO:     r.x = cw - 38; r.w = 34; break;
    }
    return r;
}
int ui_max_scroll(void) {
    rect_t v; ui_view(&v);
    int m = U.lay.height - v.h;
    return m > 0 ? m : 0;
}
void ui_scrollbar(rect_t *track, rect_t *thumb) {
    rect_t v; ui_view(&v);
    track->x = v.x + v.w; track->y = v.y; track->w = SCROLL_W; track->h = v.h;
    int total = U.lay.height > v.h ? U.lay.height : v.h;
    int th = (int)((int64_t)v.h * v.h / (total ? total : 1));
    if (th < 20) th = 20;
    if (th > v.h) th = v.h;
    int maxs = ui_max_scroll();
    int ty = maxs ? (int)((int64_t)(v.h - th) * U.scroll / maxs) : 0;
    thumb->x = track->x + 1; thumb->y = track->y + ty; thumb->w = SCROLL_W - 2; thumb->h = th;
}

// ---------------------------------------------------------------
// Text
// ---------------------------------------------------------------
static void glyph(int x, int y, char ch, rgb_t fg, int scale, int italic) {
    if (ch < FONT_FIRST || ch > FONT_LAST) return;
    const uint8_t *g = font8x8[(int)ch - FONT_FIRST];
    for (int row = 0; row < FONT_H; row++) {
        uint8_t bits = g[row];
        if (!bits) continue;
        int dx = italic ? (FONT_H - 1 - row) / 3 : 0;
        int col = 0;
        while (col < FONT_W) {
            if (!((bits >> (FONT_W - 1 - col)) & 1)) { col++; continue; }
            int e = col + 1;
            while (e < FONT_W && ((bits >> (FONT_W - 1 - e)) & 1)) e++;
            gfx_fill(x + (col + dx) * scale, y + row * scale, (e - col) * scale, scale, fg);
            col = e;
        }
    }
}
static void text_run(int x, int y, const char *s, int len, rgb_t fg, int scale, int flags) {
    int step = 8 * scale;
    for (int i = 0; i < len; i++) {
        char ch = s[i];
        if (ch == ' ' || ch == NBSP || (unsigned char)ch < 32) continue;
        glyph(x + i * step, y, ch, fg, scale, flags & F_ITALIC);
        if (flags & F_BOLD) glyph(x + i * step + 1, y, ch, fg, scale, flags & F_ITALIC);
    }
}
static void text_clip(int x, int y, int maxw, const char *s, rgb_t fg) {
    int n = (int)strlen(s);
    int fit = maxw / 8;
    if (fit <= 0) return;
    if (n > fit) n = fit;
    text_run(x, y, s, n, fg, 1, 0);
}

// ---------------------------------------------------------------
// Controls
// ---------------------------------------------------------------
void paint_control_label(const control_t *c, char *out, size_t cap) {
    if (c->label) { snprintf(out, cap, "%s", c->label); return; }
    // <button>: its text content, whitespace collapsed
    size_t o = 0;
    int sp = 1;
    const node_t *stack[64]; int sd = 0;
    const node_t *n = c->node->first;
    while (n && o + 1 < cap) {
        if (n->is_text) {
            for (const char *p = n->text; *p && o + 1 < cap && o < 60; p++) {
                char ch = *p == NBSP ? ' ' : *p;
                if (ch == ' ' || ch == '\n' || ch == '\t' || ch == '\r') { if (!sp) out[o++] = ' '; sp = 1; }
                else { out[o++] = ch; sp = 0; }
            }
        } else if (n->first && sd < 64) { stack[sd++] = n; n = n->first; continue; }
        while (n && !n->next && sd) n = stack[--sd];
        n = n ? n->next : 0;
    }
    while (o && out[o - 1] == ' ') o--;
    out[o] = 0;
}

// Line starts of a textarea's value wrapped at cols characters.
void textarea_lines(const control_t *c, int cols, int *starts, int max, int *n) {
    const char *v = c->value ? c->value : "";
    int len = (int)strlen(v);
    int k = 0, i = 0;
    if (cols < 1) cols = 1;
    starts[k++] = 0;
    while (i < len && k < max) {
        int ls = starts[k - 1];
        if (v[i] == '\n') { starts[k++] = i + 1; i++; continue; }
        if (i - ls >= cols) { starts[k++] = i; continue; }
        i++;
    }
    *n = k;
}

static void draw_field(int x, int y, int w, int h, int focused) {
    gfx_fill(x, y, w, h, COL_WHITE);
    gfx_rect(x, y, w, h, focused ? 0x3A6EA5 : COL_XP_FIELD_BRD);
}

static void draw_control(const box_t *b, int x, int y) {
    control_t *c = &U.doc->ctl[b->ref];
    int focused = U.focus == FOC_CTL && U.focus_ctl == b->ref;
    int w = b->w, h = b->h;
    char label[128];
    switch (c->type) {
    case C_TEXT: case C_PASSWORD: {
        draw_field(x, y, w, h, focused);
        int vis = (w - 8) / 8;
        if (vis < 1) vis = 1;
        const char *v = c->value ? c->value : "";
        int len = (int)strlen(v);
        if (c->cursor > len) c->cursor = len;
        if (c->cursor < c->scroll) c->scroll = c->cursor;
        if (c->cursor > c->scroll + vis) c->scroll = c->cursor - vis;
        if (c->scroll > len) c->scroll = len;
        int n = len - c->scroll; if (n > vis) n = vis;
        if (c->type == C_PASSWORD) { char stars[128]; int k = n < 127 ? n : 127; memset(stars, '*', (size_t)k); text_run(x + 4, y + (h - 8) / 2, stars, k, COL_BLACK, 1, 0); }
        else text_run(x + 4, y + (h - 8) / 2, v + c->scroll, n, c->disabled ? COL_GRAY : COL_BLACK, 1, 0);
        if (focused) gfx_fill(x + 4 + (c->cursor - c->scroll) * 8, y + 3, 1, h - 6, COL_BLACK);
        break;
    }
    case C_TEXTAREA: {
        draw_field(x, y, w, h, focused);
        int cols = (w - 8 - 12) / 8, rows = (h - 6) / 11;
        if (cols < 1) cols = 1;
        if (rows < 1) rows = 1;
        static int starts[4096];
        int n;
        textarea_lines(c, cols, starts, 4096, &n);
        const char *v = c->value ? c->value : "";
        int len = (int)strlen(v);
        // the line holding the cursor stays visible
        int cl = 0;
        for (int i = 0; i < n; i++) if (starts[i] <= c->cursor) cl = i;
        if (cl < c->scroll) c->scroll = cl;
        if (cl >= c->scroll + rows) c->scroll = cl - rows + 1;
        for (int r = 0; r < rows && c->scroll + r < n; r++) {
            int li = c->scroll + r;
            int s = starts[li], e = li + 1 < n ? starts[li + 1] : len;
            if (e > s && v[e - 1] == '\n') e--;
            text_run(x + 4, y + 4 + r * 11, v + s, e - s, COL_BLACK, 1, 0);
            if (focused && li == cl) gfx_fill(x + 4 + (c->cursor - s) * 8, y + 3 + r * 11, 1, 10, COL_BLACK);
        }
        // a thin scroll indicator
        gfx_fill(x + w - 11, y + 1, 10, h - 2, 0xEEEEEE);
        if (n > rows) {
            int th = (h - 2) * rows / n; if (th < 6) th = 6;
            int ty = (h - 2 - th) * c->scroll / (n - rows);
            gfx_fill(x + w - 10, y + 1 + ty, 8, th, 0xB0B0B0);
        }
        break;
    }
    case C_CHECKBOX:
        draw_field(x, y, w, h, focused);
        if (c->checked) {
            for (int i = 0; i < 3; i++) gfx_fill(x + 3 + i, y + 6 + i, 1, 2, 0x21A121);
            for (int i = 0; i < 5; i++) gfx_fill(x + 6 + i, y + 8 - i, 1, 2, 0x21A121);
        }
        break;
    case C_RADIO:
        gfx_fill_round(x, y, 13, 13, 6, focused ? 0x3A6EA5 : COL_XP_FIELD_BRD);
        gfx_fill_round(x + 1, y + 1, 11, 11, 5, COL_WHITE);
        if (c->checked) gfx_fill_round(x + 4, y + 4, 5, 5, 2, 0x21A121);
        break;
    case C_SUBMIT: case C_RESET: case C_BUTTON: case C_FILE:
        paint_control_label(c, label, sizeof(label));
        wm_draw_button(x, y, w, h, label, 0);
        if (c->disabled || c->type == C_FILE) text_clip(x + 8, y + (h - 8) / 2, w - 16, label, COL_GRAY);
        if (focused) gfx_dotted_rect(x + 3, y + 3, w - 6, h - 6, COL_BLACK);
        break;
    case C_SELECT: {
        draw_field(x, y, w, h, focused);
        const char *t = c->nopt ? c->opt_text[c->sel] : "";
        text_clip(x + 4, y + (h - 8) / 2, w - 26, t, COL_BLACK);
        wm_draw_button(x + w - 18, y + 1, 17, h - 2, "v", 0);
        break;
    }
    case C_IMAGE: {
        image_t *im = c->node->img >= 0 && c->node->img < U.doc->nimg ? &U.doc->img[c->node->img] : 0;
        if (im && im->state == 2 && image_scaled(im, w, h) == 0) gfx_blit32(x, y, w, h, im->spx, im->sw);
        else { gfx_rect(x, y, w, h, COL_GRAY); text_clip(x + 3, y + (h - 8) / 2, w - 6, c->label ? c->label : "", COL_BLACK); }
        break;
    }
    default: break;
    }
}

// ---------------------------------------------------------------
// The page
// ---------------------------------------------------------------
static void draw_image_box(const box_t *b, int x, int y) {
    image_t *im = b->ref >= 0 && U.doc && b->ref < U.doc->nimg ? &U.doc->img[b->ref] : 0;
    if (!(b->flags & F_ALT) && im && im->state == 2 && image_scaled(im, b->w, b->h) == 0) {
        gfx_blit32(x, y, b->w, b->h, im->spx, im->sw);
        return;
    }
    gfx_rect(x, y, b->w, b->h, 0xC0C0C0);
    if (b->len > 0 && b->w > 12) {
        char alt[48];
        int n = b->len < 47 ? b->len : 47;
        memcpy(alt, b->text, (size_t)n); alt[n] = 0;
        text_clip(x + 3, y + (b->h - 8) / 2, b->w - 6, alt, b->link >= 0 ? U.doc->link : 0x606060);
    } else if (b->w >= 8 && b->h >= 8) {
        // a tiny "picture" mark
        gfx_fill(x + 2, y + b->h - 5, b->w - 4 > 6 ? 6 : b->w - 4, 3, im && im->state == 3 ? 0xD04040 : 0x70A070);
    }
}

static void paint_page(void) {
    rect_t v;
    ui_view(&v);
    window_t *w = U.win;
    // clip to the viewport
    ugfx_set_target(w->fb + (size_t)v.y * w->fb_w + v.x, w->fb_w, OX + v.x, OY + v.y, v.w, v.h);
    rgb_t bg = U.doc ? U.lay.bg : COL_WHITE;
    gfx_fill(OX + v.x, OY + v.y, v.w, v.h, bg);
    if (!U.doc) return;
    int top = U.scroll, bottom = U.scroll + v.h;
    const box_t *sel_box = 0;
    for (int i = 0; i < U.lay.nbox; i++) {
        const box_t *b = &U.lay.box[i];
        if (b->y + b->h < top - 2 || b->y > bottom + 2) continue;
        int x = OX + v.x + b->x, y = OY + v.y + b->y - U.scroll;
        switch (b->kind) {
        case B_RECT: gfx_fill(x, y, b->w, b->h, b->fg); break;
        case B_FRAME: gfx_rect(x, y, b->w, b->h, b->fg); break;
        case B_HR:
            if (b->ref == 1) gfx_fill(x, y, b->w, 2, b->fg);
            else { gfx_hline(x, y, b->w, 0xA0A0A0); gfx_hline(x, y + 1, b->w, 0xF0F0F0); }
            break;
        case B_BULLET:
            if (b->ref == 2) gfx_fill(x, y, 5, 5, b->fg);
            else if (b->ref == 1) { gfx_rect(x, y, 5, 5, b->fg); }
            else { gfx_fill(x + 1, y, 3, 5, b->fg); gfx_fill(x, y + 1, 5, 3, b->fg); }
            break;
        case B_TEXT: {
            int sc = b->scale ? b->scale : 1;
            if (b->flags & F_HASBG) gfx_fill(x, y - sc, b->w, b->h + 2 * sc, b->bg);
            text_run(x, y, b->text, b->len, b->fg, sc, b->flags);
            if (b->flags & F_UNDER) gfx_fill(x, y + 8 * sc, b->w, sc, b->fg);
            if (b->flags & F_STRIKE) gfx_fill(x, y + 4 * sc - 1, b->w, sc, b->fg);
            break;
        }
        case B_IMAGE: draw_image_box(b, x, y); break;
        case B_CONTROL:
            draw_control(b, x, y);
            if (U.select_open == b->ref) sel_box = b;
            break;
        }
        if (U.focus == FOC_LINK && b->link >= 0 && b->link == U.focus_link && b->kind != B_RECT)
            gfx_dotted_rect(x - 1, y - 2, b->w + 2, b->h + 4, 0x404040);
    }
    // an open drop-down list goes over everything
    if (sel_box) {
        control_t *c = &U.doc->ctl[sel_box->ref];
        int x = OX + v.x + sel_box->x, y = OY + v.y + sel_box->y - U.scroll + sel_box->h;
        int n = c->nopt > 15 ? 15 : c->nopt;
        int first = c->sel - 7; if (first + n > c->nopt) first = c->nopt - n; if (first < 0) first = 0;
        int wdt = sel_box->w;
        gfx_fill(x, y, wdt, n * 14 + 2, COL_WHITE);
        gfx_rect(x, y, wdt, n * 14 + 2, COL_BLACK);
        for (int k = 0; k < n; k++) {
            int o = first + k;
            int hl = o == U.select_hover;
            if (hl) gfx_fill(x + 1, y + 1 + k * 14, wdt - 2, 14, COL_XP_HILITE);
            text_clip(x + 4, y + 4 + k * 14, wdt - 8, c->opt_text[o], hl ? COL_WHITE : COL_BLACK);
        }
    }
}

// ---------------------------------------------------------------
// Chrome
// ---------------------------------------------------------------
static void draw_lock(rect_t r) {
    int x = OX + r.x, y = OY + r.y;
    if (U.secure == 0) {
        if (!strncmp(U.url, "http:", 5)) {
            // open padlock: not encrypted
            gfx_rect(x + 7, y + 3, 7, 8, 0x909090);
            gfx_fill(x + 5, y + 10, 12, 9, 0xB0B0B0);
            gfx_fill(x + 13, y + 3, 2, 3, COL_XP_FACE);
        }
        return;
    }
    rgb_t col = U.secure == 1 ? 0x2E8B2E : 0xD02020;
    gfx_rect(x + 7, y + 3, 8, 8, col);
    gfx_rect(x + 8, y + 4, 6, 7, col);
    gfx_fill(x + 5, y + 10, 12, 10, col);
    gfx_fill(x + 10, y + 13, 2, 4, COL_WHITE);
    if (U.secure == 2) { gfx_fill(x + 3, y + 1, 2, 2, col); gfx_fill(x + 17, y + 1, 2, 2, col); }
}

static void paint_toolbar(void) {
    window_t *w = U.win;
    ugfx_set_target(w->fb, w->fb_w, OX, OY, w->cw, w->ch);
    gfx_fill(OX, OY, w->cw, TB_H, COL_XP_FACE);
    gfx_hline(OX, OY + TB_H - 2, w->cw, COL_XP_FACE_DK);
    gfx_hline(OX, OY + TB_H - 1, w->cw, COL_WHITE);
    static const char *lbl[BTN__N] = { 0, "Back", "Fwd", 0, "Home", "Go" };
    for (int id = BTN_BACK; id <= BTN_GO; id++) {
        rect_t r = ui_button(id);
        const char *l = id == BTN_RELOAD ? (U.loading ? "Stop" : "Reload") : lbl[id];
        wm_draw_button(OX + r.x, OY + r.y, r.w, r.h, l, U.pressed == id);
        int disabled = (id == BTN_BACK && !U.can_back) || (id == BTN_FWD && !U.can_fwd);
        if (disabled) {
            // grey the label
            int tw = (int)strlen(l) * 8;
            gfx_fill(OX + r.x + 3, OY + r.y + 3, r.w - 6, r.h - 6, 0xF4F3EE);
            text_run(OX + r.x + (r.w - tw) / 2, OY + r.y + (r.h - 8) / 2, l, (int)strlen(l), COL_XP_TEXT_DIS, 1, 0);
        }
    }
    draw_lock(ui_button(BTN_LOCK));
    rect_t a = ui_button(BTN_ADDR);
    int focused = U.focus == FOC_ADDR;
    draw_field(OX + a.x, OY + a.y, a.w, a.h, focused);
    int vis = (a.w - 8) / 8;
    int len = (int)strlen(U.addr);
    if (U.addr_cur > len) U.addr_cur = len;
    if (U.addr_cur < U.addr_off) U.addr_off = U.addr_cur;
    if (U.addr_cur > U.addr_off + vis) U.addr_off = U.addr_cur - vis;
    int n = len - U.addr_off; if (n > vis) n = vis; if (n < 0) n = 0;
    if (focused && U.addr_all && len) gfx_fill(OX + a.x + 3, OY + a.y + 4, n * 8 + 2, a.h - 8, COL_XP_HILITE);
    text_run(OX + a.x + 4, OY + a.y + (a.h - 8) / 2, U.addr + U.addr_off, n, focused && U.addr_all && len ? COL_WHITE : COL_BLACK, 1, 0);
    if (focused && !U.addr_all) gfx_fill(OX + a.x + 4 + (U.addr_cur - U.addr_off) * 8, OY + a.y + 4, 1, a.h - 8, COL_BLACK);
}

static void paint_scrollbar(void) {
    window_t *w = U.win;
    ugfx_set_target(w->fb, w->fb_w, OX, OY, w->cw, w->ch);
    rect_t tr, th;
    ui_scrollbar(&tr, &th);
    gfx_fill(OX + tr.x, OY + tr.y, tr.w, tr.h, 0xF0F0EA);
    gfx_vline(OX + tr.x, OY + tr.y, tr.h, 0xD8D8D0);
    if (ui_max_scroll() > 0) wm_draw_button(OX + th.x, OY + th.y, th.w, th.h, "", U.drag_thumb);
}

static void paint_status(void) {
    window_t *w = U.win;
    ugfx_set_target(w->fb, w->fb_w, OX, OY, w->cw, w->ch);
    int y = w->ch - SB_H;
    gfx_fill(OX, OY + y, w->cw, SB_H, COL_XP_FACE);
    gfx_hline(OX, OY + y, w->cw, COL_XP_FACE_DK);
    const char *s = U.hover[0] ? U.hover : U.status;
    text_clip(OX + 6, OY + y + 6, w->cw - 12 - (U.secure ? 96 : 0), s, COL_BLACK);
    if (U.secure) text_clip(OX + w->cw - 92, OY + y + 6, 88, U.secure == 1 ? "Secure" : "NOT SECURE", U.secure == 1 ? 0x2E8B2E : 0xD02020);
}

void paint_window(void) {
    window_t *w = U.win;
    OX = w->cx; OY = w->cy;
    paint_toolbar();
    paint_page();
    paint_scrollbar();
    paint_status();
    // back to the whole window for anyone drawing after us
    ugfx_set_target(w->fb, w->fb_w, OX, OY, w->cw, w->ch);
}
