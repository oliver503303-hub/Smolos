// SmolOS Web Browser — layout: the document tree becomes positioned boxes.
//
// Normal flow with block and inline elements, whitespace collapsing,
// word wrap, left / centre / right alignment, lists, block quotes, <pre>,
// horizontal rules, pictures (sized by their attributes, their real size
// once loaded, and the window width), form controls, and tables with the
// automatic column width algorithm of HTML 4 (minimum / maximum content
// width per column, colspan, rowspan, cellpadding, cellspacing, border,
// widths in pixels or percent). A little inline CSS is understood
// (display:none, color, background-color, text-align, font-weight,
// font-style, text-decoration, white-space); style sheets are not.
//
// The font is 8x8 pixels; text is drawn at scale 1 (headings h1/h2 at 2).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "browser.h"

#define NBSP        '\x1F'
#define MAX_BOXES   400000
#define MEASURE_W   100000
#define MAX_TABLE_DEPTH 5
#define PAGE_MARGIN 8

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int is_space(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

typedef struct {
    rgb_t fg, bg;
    int   has_bg;
    int   scale;
    int   flags;
    int   pre, nowrap;
    int   align;                    // 0 left, 1 centre, 2 right
    int   link;                     // index into links, -1
    int   list_ordered;             // current list type
    char  list_style;               // '1', 'a', 'A', 'i', 'I', or 'd'isc 'c'ircle 's'quare 'n'one
} style_t;

typedef struct {
    layout_t *lay;
    doc_t    *d;
    int left, right;                // content box of the current block
    int y;                          // top of the current line
    int x;                          // next position on the line
    int line_start;                 // first box of the current line
    int pending_margin;
    int space;                      // whitespace seen, not emitted yet
    int space_scale;
    int align;
    int measure;                    // measuring a table cell: max_x / min_w wanted
    int max_x;                      // right-most content edge
    int min_w;                      // widest thing that cannot be broken
    int table_depth;
    int list_depth;
    int line_min_h;                 // a <br> on an empty line still has a height
    int marker_boxes;               // the line holds only a list marker (wait for the item's text)
} lc_t;

// ---------------------------------------------------------------
// Boxes, links, anchors
// ---------------------------------------------------------------
static box_t *add_box(lc_t *c) {
    layout_t *l = c->lay;
    if (l->nbox >= MAX_BOXES) { l->overflow = 1; return 0; }
    if (l->nbox >= l->capbox) {
        int nc = l->capbox ? l->capbox * 2 : 1024;
        box_t *b = (box_t *)realloc(l->box, sizeof(box_t) * (size_t)nc);
        if (!b) { l->overflow = 1; return 0; }
        l->box = b; l->capbox = nc;
    }
    box_t *b = &l->box[l->nbox++];
    memset(b, 0, sizeof(*b));
    b->link = -1;
    b->ref = -1;
    b->scale = 1;
    return b;
}
static int add_link(layout_t *l, const char *href, const char *target) {
    if (l->nlinks >= l->caplinks) {
        int nc = l->caplinks ? l->caplinks * 2 : 64;
        link_t *k = (link_t *)realloc(l->links, sizeof(link_t) * (size_t)nc);
        if (!k) return -1;
        l->links = k; l->caplinks = nc;
    }
    l->links[l->nlinks].href = href;
    l->links[l->nlinks].target = target;
    return l->nlinks++;
}
static void add_anchor(lc_t *c, const char *name) {
    layout_t *l = c->lay;
    if (c->measure || !name || !*name) return;
    if (l->nanch >= l->capanch) {
        int nc = l->capanch ? l->capanch * 2 : 64;
        anchor_t *a = (anchor_t *)realloc(l->anchors, sizeof(anchor_t) * (size_t)nc);
        if (!a) return;
        l->anchors = a; l->capanch = nc;
    }
    l->anchors[l->nanch].name = name;
    l->anchors[l->nanch].y = c->y + c->pending_margin;
    l->nanch++;
}
int layout_anchor_y(const layout_t *l, const char *name) {
    for (int i = 0; i < l->nanch; i++) if (!strcmp(l->anchors[i].name, name)) return l->anchors[i].y;
    return -1;
}

// ---------------------------------------------------------------
// Lines
// ---------------------------------------------------------------
static int pad_of(const box_t *b) { return b->kind == B_TEXT ? 4 * b->scale : b->kind == B_BULLET ? 4 : 2; }

static void flush_line(lc_t *c, int force) {
    layout_t *l = c->lay;
    int n0 = c->line_start, n1 = l->nbox;
    if (n1 == n0 && !force) { c->space = 0; return; }
    if (!force && c->marker_boxes && n1 - n0 <= c->marker_boxes) return;   // "<li><p>": marker joins the text
    c->marker_boxes = 0;
    int lh = 0;
    for (int i = n0; i < n1; i++) { int oh = l->box[i].h + pad_of(&l->box[i]); if (oh > lh) lh = oh; }
    if (n1 == n0) lh = c->line_min_h ? c->line_min_h : 12;
    int right = c->left;
    for (int i = n0; i < n1; i++) {
        box_t *b = &l->box[i];
        int oh = b->h + pad_of(b);
        b->y = c->y + lh - oh + pad_of(b) / 2;
        if (b->x + b->w > right) right = b->x + b->w;
    }
    int shift = 0;
    if (c->align && right < c->right) shift = c->align == 1 ? (c->right - right) / 2 : c->right - right;
    if (shift > 0) for (int i = n0; i < n1; i++) l->box[i].x += shift;
    if (right + shift > c->max_x) c->max_x = right + shift;
    c->y += lh;
    c->x = c->left;
    c->line_start = l->nbox;
    c->space = 0;
}

static void block_break(lc_t *c, int margin) {
    flush_line(c, 0);
    if (margin > c->pending_margin) c->pending_margin = margin;
}
static void start_content(lc_t *c) {
    if (c->x == c->left && c->lay->nbox == c->line_start && c->pending_margin) {
        c->y += c->pending_margin;
        c->pending_margin = 0;
    }
}

// Place an inline box of w x h (text or object) on the current line.
static box_t *place(lc_t *c, int kind, int w, int h, const style_t *st, int breakable_before) {
    start_content(c);
    int sp = c->space && c->x > c->left ? 8 * c->space_scale : 0;
    if (c->x + sp + w > c->right && c->x > c->left && breakable_before && !st->nowrap) { flush_line(c, 0); sp = 0; start_content(c); }
    if (sp) {
        // underline / background continue through the space inside one link
        layout_t *l = c->lay;
        if (l->nbox > c->line_start) {
            box_t *p = &l->box[l->nbox - 1];
            if (p->kind == B_TEXT && p->link >= 0 && p->link == st->link && p->x + p->w == c->x) p->w += sp;
        }
        c->x += sp;
    }
    c->space = 0;
    c->marker_boxes = 0;
    box_t *b = add_box(c);
    if (!b) return 0;
    b->kind = (uint8_t)kind;
    b->x = c->x; b->w = w; b->h = h;
    b->fg = st->fg; b->bg = st->bg;
    b->flags = (uint16_t)st->flags;
    if (st->has_bg) b->flags |= F_HASBG;
    b->link = st->link;
    c->x += w;
    if (w > c->min_w && !st->nowrap) c->min_w = w;
    return b;
}

static void emit_text(lc_t *c, const char *t, int len, const style_t *st) {
    int cw = 8 * st->scale;
    int avail = c->right - c->left;
    while (len > 0) {
        int w = len * cw;
        if (w > avail && !c->measure) {
            // a word longer than the line: break it (at the line end)
            start_content(c);
            int room = (c->right - c->x - (c->space && c->x > c->left ? cw : 0)) / cw;
            if (room < 4 && c->x > c->left) { flush_line(c, 0); continue; }
            if (room < 1) room = 1;
            if (room > len) room = len;
            box_t *b = place(c, B_TEXT, room * cw, 8 * st->scale, st, 0);
            if (!b) return;
            b->text = t; b->len = room; b->scale = (uint8_t)st->scale;
            t += room; len -= room;
            if (len) flush_line(c, 0);
            continue;
        }
        box_t *b = place(c, B_TEXT, w, 8 * st->scale, st, 1);
        if (!b) return;
        b->text = t; b->len = len; b->scale = (uint8_t)st->scale;
        return;
    }
}

static void text_node(lc_t *c, const char *s, const style_t *st) {
    if (st->pre) {
        // keep spaces and newlines; tabs to the next multiple of 8
        const char *p = s;
        int col = (c->x - c->left) / (8 * st->scale);
        while (*p) {
            if (*p == '\n') { flush_line(c, 1); col = 0; p++; continue; }
            if (*p == '\r') { p++; continue; }
            if (*p == '\t') { int nx = (col / 8 + 1) * 8; start_content(c); c->x += (nx - col) * 8 * st->scale; col = nx; p++; continue; }
            const char *q = p;
            while (*q && *q != '\n' && *q != '\t' && *q != '\r') q++;
            int len = (int)(q - p);
            // wrap long lines at the window edge
            while (len > 0) {
                start_content(c);
                int room = (c->right - c->x) / (8 * st->scale);
                if (c->measure) room = len;
                if (room <= 0) { flush_line(c, 1); col = 0; continue; }
                int k = len < room ? len : room;
                box_t *b = add_box(c);
                if (!b) return;
                c->marker_boxes = 0;
                b->kind = B_TEXT; b->x = c->x; b->w = k * 8 * st->scale; b->h = 8 * st->scale;
                b->fg = st->fg; b->bg = st->bg; b->flags = (uint16_t)(st->flags | (st->has_bg ? F_HASBG : 0));
                b->link = st->link; b->text = p; b->len = k; b->scale = (uint8_t)st->scale;
                c->x += b->w; col += k;
                if (b->w > c->min_w) c->min_w = b->w > 600 ? 600 : b->w;
                p += k; len -= k;
                if (len) { flush_line(c, 1); col = 0; }
            }
            p = q;
        }
        return;
    }
    const char *p = s;
    while (*p) {
        if (is_space((unsigned char)*p)) {
            while (*p && is_space((unsigned char)*p)) p++;
            if (c->x > c->left || c->lay->nbox > c->line_start) { c->space = 1; c->space_scale = st->scale; }
            continue;
        }
        const char *q = p;
        while (*q && !is_space((unsigned char)*q)) q++;
        emit_text(c, p, (int)(q - p), st);
        p = q;
    }
}

// ---------------------------------------------------------------
// Styles
// ---------------------------------------------------------------
static int parse_len(const char *v, int base, int *pct) {
    if (!v) return -1;
    while (*v == ' ') v++;
    char *end;
    long x = strtol(v, &end, 10);
    if (end == v) return -1;
    while (*end == '.' || (*end >= '0' && *end <= '9')) end++;
    if (*end == '%') { if (pct) *pct = 1; return base > 0 ? (int)(x * base / 100) : -1; }
    if (x < 0) return -1;
    if (!strncmp(end, "em", 2) || !strncmp(end, "rem", 3)) x *= 8;
    return x > 20000 ? 20000 : (int)x;
}

// A few CSS properties of the style attribute. Returns 1 for display:none
// (or visibility:hidden); *block set for display:block & co.
static int inline_css(const char *css, style_t *st, int *block, int *inl) {
    if (!css) return 0;
    const char *p = css;
    while (*p) {
        while (*p == ' ' || *p == ';' || *p == '\n' || *p == '\t') p++;
        const char *pn = p;
        while (*p && *p != ':' && *p != ';') p++;
        if (*p != ':') { while (*p && *p != ';') p++; continue; }
        char prop[32]; size_t pl = 0;
        for (const char *q = pn; q < p && pl + 1 < sizeof(prop); q++) if (*q != ' ' && *q != '\t' && *q != '\n') prop[pl++] = (char)lower((unsigned char)*q);
        prop[pl] = 0;
        p++;
        while (*p == ' ') p++;
        char val[64]; size_t vl = 0;
        while (*p && *p != ';' && vl + 1 < sizeof(val)) val[vl++] = (char)lower((unsigned char)*p++);
        while (*p && *p != ';') p++;
        while (vl && val[vl - 1] == ' ') vl--;
        val[vl] = 0;
        int important = strstr(val, "!important") != 0;
        (void)important;
        if (!strcmp(prop, "display")) {
            if (!strncmp(val, "none", 4)) return 1;
            if (!strncmp(val, "block", 5) || !strncmp(val, "flex", 4) || !strncmp(val, "grid", 4) || !strncmp(val, "list-item", 9) || !strncmp(val, "table", 5)) *block = 1;
            else if (!strncmp(val, "inline", 6)) *inl = 1;
        } else if (!strcmp(prop, "visibility")) {
            if (!strncmp(val, "hidden", 6) || !strncmp(val, "collapse", 8)) return 1;
        } else if (!strcmp(prop, "color")) {
            rgb_t col; if (parse_color(val, &col) == 0) st->fg = col;
        } else if (!strcmp(prop, "background-color") || !strcmp(prop, "background")) {
            rgb_t col;
            // "background: #fff url(...)" -> the colour part
            char *tok = val;
            while (*tok) {
                while (*tok == ' ') tok++;
                char save[64]; size_t k = 0;
                while (tok[k] && tok[k] != ' ' && k + 1 < sizeof(save)) { save[k] = tok[k]; k++; }
                save[k] = 0;
                if (k && parse_color(save, &col) == 0) { st->bg = col; st->has_bg = 1; break; }
                if (!strncmp(tok, "rgb", 3)) { if (parse_color(tok, &col) == 0) { st->bg = col; st->has_bg = 1; } break; }
                tok += k;
            }
        } else if (!strcmp(prop, "text-align")) {
            if (!strncmp(val, "center", 6)) st->align = 1;
            else if (!strncmp(val, "right", 5) || !strncmp(val, "end", 3)) st->align = 2;
            else if (!strncmp(val, "left", 4) || !strncmp(val, "start", 5) || !strncmp(val, "justify", 7)) st->align = 0;
        } else if (!strcmp(prop, "font-weight")) {
            if (!strncmp(val, "bold", 4) || atoi(val) >= 600) st->flags |= F_BOLD;
            else if (!strncmp(val, "normal", 6) || (atoi(val) > 0 && atoi(val) < 600)) st->flags &= ~F_BOLD;
        } else if (!strcmp(prop, "font-style")) {
            if (!strncmp(val, "italic", 6) || !strncmp(val, "oblique", 7)) st->flags |= F_ITALIC;
            else if (!strncmp(val, "normal", 6)) st->flags &= ~F_ITALIC;
        } else if (!strcmp(prop, "text-decoration") || !strcmp(prop, "text-decoration-line")) {
            if (strstr(val, "underline")) st->flags |= F_UNDER;
            if (strstr(val, "line-through")) st->flags |= F_STRIKE;
            if (!strncmp(val, "none", 4)) st->flags &= ~(F_UNDER | F_STRIKE);
        } else if (!strcmp(prop, "white-space")) {
            if (!strncmp(val, "pre", 3)) st->pre = 1;
            else if (!strncmp(val, "nowrap", 6)) st->nowrap = 1;
            else if (!strncmp(val, "normal", 6)) { st->pre = 0; st->nowrap = 0; }
        } else if (!strcmp(prop, "font-size")) {
            int px = parse_len(val, 16, 0);
            if (strstr(val, "large") && !strstr(val, "x-large") ) px = 18;
            if (strstr(val, "x-large")) px = 24;
            if (px >= 22) st->scale = 2;
            else if (px > 0) st->scale = 1;
        } else if (!strcmp(prop, "font-family")) {
            if (strstr(val, "mono") || strstr(val, "courier")) st->flags |= F_MONO;
        }
    }
    return 0;
}

static int is_block(int t) {
    switch (t) {
    case T_P: case T_DIV: case T_H1: case T_H2: case T_H3: case T_H4: case T_H5: case T_H6: case T_UL: case T_OL:
    case T_LI: case T_DL: case T_DT: case T_DD: case T_BLOCKQUOTE: case T_PRE: case T_XMP: case T_LISTING: case T_HR:
    case T_TABLE: case T_CENTER: case T_ADDRESS: case T_ARTICLE: case T_ASIDE: case T_FOOTER: case T_HEADER:
    case T_MAIN: case T_NAV: case T_SECTION: case T_HGROUP: case T_FORM: case T_FIELDSET: case T_LEGEND:
    case T_FIGURE: case T_FIGCAPTION: case T_DETAILS: case T_SUMMARY: case T_MENU: case T_DIR: case T_BODY:
    case T_HTML: case T_CAPTION: case T_NOSCRIPT: case T_DIALOG:
        return 1;
    }
    return 0;
}

static void apply_align_attr(const node_t *n, style_t *st) {
    const char *a = node_attr(n, "align");
    if (!a) return;
    if (lower((unsigned char)a[0]) == 'c' || lower((unsigned char)a[0]) == 'm') st->align = 1;
    else if (lower((unsigned char)a[0]) == 'r') st->align = 2;
    else if (lower((unsigned char)a[0]) == 'l' || lower((unsigned char)a[0]) == 'j') st->align = 0;
}

// ---------------------------------------------------------------
// Controls
// ---------------------------------------------------------------
static int text_len_of(const node_t *n, int max) {
    int len = 0;
    for (const node_t *c = n->first; c && len < max; c = c->next) {
        if (c->is_text) len += (int)strlen(c->text);
        else len += text_len_of(c, max - len);
    }
    return len;
}

int layout_control_size(const doc_t *d, const control_t *c, int *w, int *h) {
    (void)d;
    switch (c->type) {
    case C_HIDDEN: *w = *h = 0; return 0;
    case C_CHECKBOX: case C_RADIO: *w = 13; *h = 13; return 1;
    case C_SUBMIT: case C_RESET: case C_BUTTON: case C_FILE: {
        int len = c->label ? (int)strlen(c->label) : 0;
        if (!c->label) {
            // <button>: its text content, collapsed
            len = text_len_of(c->node, 80);
            if (len > 60) len = 60;
        }
        if (len == 0 && c->type == C_BUTTON) len = 1;
        *w = len * 8 + 16; *h = 20;
        return 1;
    }
    case C_SELECT: {
        int m = 4;
        for (int i = 0; i < c->nopt; i++) { int l = (int)strlen(c->opt_text[i]); if (l > m) m = l; }
        if (m > 50) m = 50;
        *w = m * 8 + 26; *h = 20;
        return 1;
    }
    case C_TEXTAREA: *w = c->size * 8 + 8 + 12; *h = c->rows * 11 + 6; if (*w > 800) *w = 800; return 1;
    case C_IMAGE: *w = 60; *h = 20; return 1;
    default: *w = c->size * 8 + 8; if (*w > 480) *w = 480; *h = 20; return 1;
    }
}

// ---------------------------------------------------------------
// Pictures
// ---------------------------------------------------------------
static void image_box(lc_t *c, const node_t *n, const style_t *st, int avail) {
    doc_t *d = c->d;
    image_t *im = n->img >= 0 && n->img < d->nimg ? &d->img[n->img] : 0;
    int pw = 0, ph = 0, wpct = 0, hpct = 0;
    int aw = parse_len(node_attr(n, "width"), avail, &wpct);
    int ah = parse_len(node_attr(n, "height"), 0, &hpct);
    if (im && im->state == 2 && im->w > 0) {
        pw = im->w; ph = im->h;
        if (aw > 0 && ah > 0) { pw = aw; ph = ah; }
        else if (aw > 0) { ph = (int)((int64_t)ph * aw / pw); pw = aw; }
        else if (ah > 0) { pw = (int)((int64_t)pw * ah / ph); ph = ah; }
    } else if (aw > 0 && ah > 0) {
        pw = aw; ph = ah;
    } else {
        // not loaded: its alt text in a frame (or a small square)
        const char *alt = node_attr(n, "alt");
        int len = alt ? (int)strlen(alt) : 0;
        if (len > 40) len = 40;
        pw = len ? len * 8 + 6 : (aw > 0 ? aw : 16);
        ph = ah > 0 ? ah : (len ? 14 : 16);
        if (im && im->state == 0 && !len) { pw = aw > 0 ? aw : 16; ph = ah > 0 ? ah : 16; }
    }
    if (pw > avail && avail > 16 && !c->measure) { ph = (int)((int64_t)ph * avail / pw); pw = avail; }
    if (pw < 1) pw = 1;
    if (ph < 1) ph = 1;
    if (pw > IMG_MAX_DIM) pw = IMG_MAX_DIM;
    if (ph > IMG_MAX_DIM) ph = IMG_MAX_DIM;
    box_t *b = place(c, B_IMAGE, pw, ph, st, 1);
    if (!b) return;
    b->ref = n->img;
    if (!(im && im->state == 2)) {
        b->flags |= F_ALT;
        const char *alt = node_attr(n, "alt");
        b->text = alt; b->len = alt ? (int)strlen(alt) : 0;
        if (b->len > 40) b->len = 40;
    }
    // in a table cell being measured, a picture's width is its minimum
    if (c->measure && pw > c->min_w) c->min_w = pw;
}

// ---------------------------------------------------------------
// Node layout
// ---------------------------------------------------------------
static void layout_children(lc_t *c, const node_t *n, const style_t *st, int depth);
static void layout_table(lc_t *c, const node_t *t, const style_t *st, int depth);

static const char *roman(int v, int upper, char *out) {
    static const char *ones[] = { "", "i", "ii", "iii", "iv", "v", "vi", "vii", "viii", "ix" };
    static const char *tens[] = { "", "x", "xx", "xxx", "xl", "l", "lx", "lxx", "lxxx", "xc" };
    if (v <= 0 || v >= 400) { snprintf(out, 16, "%d", v); return out; }
    int h = v / 100;
    snprintf(out, 16, "%.*s%s%s", h, "ccc", tens[(v / 10) % 10], ones[v % 10]);
    if (upper) for (char *p = out; *p; p++) *p = (char)(*p - 32);
    return out;
}

static void list_marker(lc_t *c, const style_t *st, int index) {
    // the marker hangs left of the item's first line
    start_content(c);
    if (st->list_style == 'n') return;
    if (!st->list_ordered) {
        box_t *b = add_box(c);
        if (!b) return;
        b->kind = B_BULLET; b->x = c->left - 12; b->w = 5; b->h = 5; b->fg = st->fg;
        b->ref = st->list_style == 'c' ? 1 : st->list_style == 's' ? 2 : 0;
        c->marker_boxes = c->lay->nbox - c->line_start;
        return;
    }
    char num[24], tmp[16];
    switch (st->list_style) {
    case 'a': case 'A': {
        int v = index; char s[8]; int k = 0;
        while (v > 0 && k < 7) { s[k++] = (char)((st->list_style == 'a' ? 'a' : 'A') + (v - 1) % 26); v = (v - 1) / 26; }
        int o = 0; while (k) num[o++] = s[--k];
        num[o] = 0;
        break;
    }
    case 'i': case 'I': snprintf(num, sizeof(num), "%s", roman(index, st->list_style == 'I', tmp)); break;
    default: snprintf(num, sizeof(num), "%d", index); break;
    }
    size_t l = strlen(num);
    num[l++] = '.'; num[l] = 0;
    char *txt = ar_strndup(&c->lay->ar, num, l);
    if (!txt) return;
    box_t *b = add_box(c);
    if (!b) return;
    b->kind = B_TEXT; b->text = txt; b->len = (int)l; b->scale = 1;
    b->w = (int)l * 8; b->h = 8; b->x = c->left - 6 - b->w; b->fg = st->fg;
    b->flags = (uint16_t)(st->flags & (F_BOLD));
    c->marker_boxes = c->lay->nbox - c->line_start;
}

static void layout_node(lc_t *c, const node_t *n, const style_t *pst, int depth) {
    if (depth > 180) return;
    if (n->is_text) { text_node(c, n->text, pst); return; }
    int t = n->tag;
    switch (t) {
    case T_HEAD: case T_TITLE: case T_META: case T_LINK: case T_BASE: case T_SCRIPT: case T_STYLE:
    case T_TEMPLATE: case T_SVG: case T_OPTION: case T_OPTGROUP: case T_PARAM: case T_SOURCE: case T_TRACK:
    case T_AREA: case T_MAP: case T_COL: case T_COLGROUP: case T_CANVAS: case T_VIDEO: case T_AUDIO: case T_EMBED:
    case T_OBJECT: case T_DIALOG:
        return;
    }
    if (node_attr(n, "hidden")) return;
    const char *aria = node_attr(n, "aria-hidden");
    (void)aria;
    style_t st = *pst;
    int css_block = 0, css_inline = 0;
    if (inline_css(node_attr(n, "style"), &st, &css_block, &css_inline)) return;
    int block = (is_block(t) || css_block) && !css_inline;
    if (t == T_TABLE && (css_inline || c->table_depth >= MAX_TABLE_DEPTH)) block = 1;
    const char *id = node_attr(n, "id");
    if (id) add_anchor(c, id);

    switch (t) {
    case T_BR: {
        if (c->lay->nbox == c->line_start) { c->line_min_h = 4 + 8 * st.scale; start_content(c); flush_line(c, 1); c->line_min_h = 0; }
        else flush_line(c, 1);
        return;
    }
    case T_WBR: return;
    case T_HR: {
        block_break(c, 6);
        start_content(c);
        int w = c->right - c->left;
        int pct = 0;
        int aw = parse_len(node_attr(n, "width"), w, &pct);
        if (aw > 0 && aw < w) w = aw;
        box_t *b = add_box(c);
        if (b) {
            b->kind = B_HR; b->w = w; b->h = 2;
            b->x = c->left + (st.align == 1 || !node_attr(n, "align") ? (c->right - c->left - w) / 2 : st.align == 2 ? c->right - c->left - w : 0);
            b->y = c->y + 1;
            rgb_t col;
            b->fg = parse_color(node_attr(n, "color"), &col) == 0 ? col : 0xA0A0A0;
            b->bg = 0xFFFFFF;
            b->ref = node_attr(n, "noshade") ? 1 : 0;
        }
        c->y += 4;
        c->line_start = c->lay->nbox;
        if (c->left + w > c->max_x) c->max_x = c->left + w;
        block_break(c, 6);
        return;
    }
    case T_IMG: {
        image_box(c, n, &st, c->right - c->left);
        return;
    }
    case T_INPUT: case T_TEXTAREA: case T_SELECT: case T_BUTTON: {
        if (n->ctl < 0) { if (t == T_BUTTON) layout_children(c, n, &st, depth); return; }
        control_t *ct = &c->d->ctl[n->ctl];
        if (ct->type == C_IMAGE && n->img >= 0) {
            image_box(c, n, &st, c->right - c->left);
            if (c->lay->nbox) c->lay->box[c->lay->nbox - 1].ref = n->img;
            box_t *b = c->lay->nbox ? &c->lay->box[c->lay->nbox - 1] : 0;
            // an image button: the picture box stands for the control
            if (b && b->kind == B_IMAGE) { b->kind = B_CONTROL; b->ref = n->ctl; }
            return;
        }
        int w, h;
        if (!layout_control_size(c->d, ct, &w, &h)) return;
        style_t cs = st; cs.link = -1;
        box_t *b = place(c, B_CONTROL, w, h, &cs, 1);
        if (b) b->ref = n->ctl;
        return;
    }
    case T_IFRAME: {
        const char *src = node_attr(n, "src");
        if (!src || !*src) return;
        style_t ls = st;
        ls.link = add_link(c->lay, src, 0);
        ls.fg = c->d->link;
        ls.flags |= F_UNDER;
        block_break(c, 4);
        text_node(c, "[embedded page]", &ls);
        block_break(c, 4);
        return;
    }
    case T_TABLE:
        if (!block || c->table_depth >= MAX_TABLE_DEPTH) break;     // flattened: fall through to blocks
        layout_table(c, n, &st, depth);
        return;
    }

    // inline formatting
    switch (t) {
    case T_A: {
        const char *href = node_attr(n, "href");
        const char *name = node_attr(n, "name");
        if (name) add_anchor(c, name);
        if (href) {
            st.link = add_link(c->lay, href, node_attr(n, "target"));
            if (!(st.flags & F_LINK)) {
                // keep an explicit style colour, otherwise the link colour
                int own = 0;
                const char *css = node_attr(n, "style");
                if (css && strstr(css, "color") && !strstr(css, "background-color")) own = 1;
                if (!own) st.fg = c->d->link;
                st.flags |= F_LINK | F_UNDER;
                if (css && strstr(css, "text-decoration") && strstr(css, "none")) st.flags &= ~F_UNDER;
            }
        }
        break;
    }
    case T_B: case T_STRONG: case T_TH: case T_DT: case T_SUMMARY: case T_LEGEND: st.flags |= F_BOLD; break;
    case T_I: case T_EM: case T_CITE: case T_VAR: case T_ADDRESS: st.flags |= F_ITALIC; break;
    case T_U: case T_INS: st.flags |= F_UNDER; break;
    case T_S: case T_STRIKE: case T_DEL: st.flags |= F_STRIKE; break;
    case T_CODE: case T_TT: case T_KBD: case T_SAMP: st.flags |= F_MONO; break;
    case T_BIG: st.flags |= F_BOLD; break;
    case T_MARK: st.bg = 0xFFFF80; st.has_bg = 1; break;
    case T_NOBR: st.nowrap = 1; break;
    case T_FONT: {
        rgb_t col;
        if (parse_color(node_attr(n, "color"), &col) == 0) st.fg = col;
        const char *sz = node_attr(n, "size");
        if (sz) {
            int v = atoi(sz);
            if (sz[0] == '+') v = 3 + atoi(sz + 1);
            else if (sz[0] == '-') v = 3 - atoi(sz + 1);
            st.scale = v >= 6 ? 2 : 1;
            if (v >= 5) st.flags |= F_BOLD;
        }
        const char *face = node_attr(n, "face");
        if (face && (strstr(face, "ourier") || strstr(face, "ono"))) st.flags |= F_MONO;
        break;
    }
    case T_Q: {
        text_node(c, "\"", &st);
        layout_children(c, n, &st, depth);
        text_node(c, "\"", &st);
        c->space = 0;
        return;
    }
    }
    if (!block) {
        // an inline element with its own background colour (e.g. span style)
        layout_children(c, n, &st, depth);
        return;
    }

    // ---- block elements ----
    int margin = 0, indent_l = 0, indent_r = 0;
    int saved_left = c->left, saved_right = c->right, saved_align = c->align;
    switch (t) {
    case T_P: margin = 10; break;
    case T_H1: st.scale = 2; st.flags |= F_BOLD; margin = 14; break;
    case T_H2: st.scale = 2; margin = 12; break;
    case T_H3: st.flags |= F_BOLD | F_UNDER; margin = 12; break;
    case T_H4: case T_H5: case T_H6: st.flags |= F_BOLD; margin = 10; break;
    case T_UL: case T_OL: case T_MENU: case T_DIR: {
        margin = c->list_depth ? 0 : 10;
        indent_l = 28;
        st.list_ordered = t == T_OL;
        const char *ty = node_attr(n, "type");
        st.list_style = t == T_OL ? '1' : (c->list_depth % 3 == 0 ? 'd' : c->list_depth % 3 == 1 ? 'c' : 's');
        if (ty && t == T_OL && strchr("aAiI1", ty[0])) st.list_style = ty[0];
        if (ty && t != T_OL) st.list_style = ty[0] == 'c' ? 'c' : ty[0] == 's' ? 's' : 'd';
        const char *css = node_attr(n, "style");
        if (css && strstr(css, "list-style") && strstr(css, "none")) st.list_style = 'n';
        break;
    }
    case T_LI: margin = 0; break;
    case T_DL: margin = 10; break;
    case T_DD: indent_l = 32; break;
    case T_BLOCKQUOTE: margin = 10; indent_l = 32; indent_r = 32; break;
    case T_FIGURE: margin = 10; indent_l = 32; indent_r = 32; break;
    case T_PRE: case T_XMP: case T_LISTING: margin = 10; st.pre = 1; st.flags |= F_MONO; break;
    case T_CENTER: st.align = 1; break;
    case T_FORM: margin = 0; break;
    case T_FIELDSET: margin = 8; indent_l = 10; indent_r = 10; break;
    case T_CAPTION: st.align = 1; break;
    case T_BODY: {
        rgb_t col;
        if (parse_color(node_attr(n, "text"), &col) == 0) st.fg = col;
        break;
    }
    }
    apply_align_attr(n, &st);
    block_break(c, margin);
    if (c->right - (c->left + indent_l + indent_r) >= 40) { c->left += indent_l; c->right -= indent_r; }
    c->x = c->left;
    c->align = st.align;
    rgb_t bgc;
    int bg_box = -1;
    if (parse_color(node_attr(n, "bgcolor"), &bgc) == 0) { st.bg = bgc; st.has_bg = 1; }
    if (st.has_bg && !(pst->has_bg && pst->bg == st.bg) && t != T_BODY && !c->measure) {
        // background: a rectangle under the block, sized when it ends
        start_content(c);
        box_t *b = add_box(c);
        if (b) { b->kind = B_RECT; b->x = c->left - 2; b->y = c->y; b->w = c->right - c->left + 4; b->fg = st.bg; bg_box = c->lay->nbox - 1; }
        c->line_start = c->lay->nbox;
    }
    int frame_box = -1;
    if (t == T_FIELDSET && !c->measure) {
        start_content(c);
        box_t *b = add_box(c);
        if (b) { b->kind = B_FRAME; b->x = c->left - 6; b->y = c->y; b->w = c->right - c->left + 12; b->fg = 0xB0B0B0; frame_box = c->lay->nbox - 1; }
        c->line_start = c->lay->nbox;
        c->y += 6;
    }
    if (t == T_LI) {
        const char *v = node_attr(n, "value");
        style_t ps = *pst;
        if (!ps.list_style) { ps.list_ordered = 0; ps.list_style = 'd'; }     // <li> outside a list
        // numbering: count earlier <li> siblings (or value=)
        int idx = 1;
        const node_t *par = n->parent;
        const char *start = par ? node_attr(par, "start") : 0;
        if (start) idx = atoi(start);
        for (const node_t *s = par ? par->first : 0; s && s != n; s = s->next) if (!s->is_text && s->tag == T_LI) idx++;
        if (v) idx = atoi(v);
        list_marker(c, &ps, idx);
    }
    int was_list = (t == T_UL || t == T_OL || t == T_MENU || t == T_DIR);
    if (was_list) c->list_depth++;
    layout_children(c, n, &st, depth);
    if (was_list) c->list_depth--;
    block_break(c, margin);
    if (frame_box >= 0 && frame_box < c->lay->nbox) { c->y += 6; c->lay->box[frame_box].h = c->y - c->lay->box[frame_box].y; }
    if (bg_box >= 0 && bg_box < c->lay->nbox) {
        int y1 = c->y;
        c->lay->box[bg_box].h = y1 - c->lay->box[bg_box].y;
    }
    c->left = saved_left; c->right = saved_right; c->align = saved_align;
    c->x = c->left;
}

static void layout_children(lc_t *c, const node_t *n, const style_t *st, int depth) {
    for (const node_t *ch = n->first; ch; ch = ch->next) {
        if (c->lay->overflow) return;
        layout_node(c, ch, st, depth + 1);
    }
}

// ---------------------------------------------------------------
// Tables
// ---------------------------------------------------------------
#define TMAX_COLS 64
#define TMAX_ROWS 3000

typedef struct {
    const node_t *node;
    int row, col, colspan, rowspan;
    int minw, maxw;
    int fixw;                       // width attribute in pixels (or -1)
    int pctw;                       // width in percent (or 0)
    int box0, box1;                 // boxes of its content
    int bg_box, frame_box;
    int y0, h;                      // content top and height
    int valign;                     // 0 top 1 middle 2 bottom
} cell_t;

// Lay out a subtree in a scratch context to learn its minimum and
// maximum widths, then throw the boxes away.
static void measure(lc_t *c, const node_t *n, const style_t *st, int depth, int *minw, int *maxw) {
    layout_t *l = c->lay;
    int nb = l->nbox, nl = l->nlinks, na = l->nanch, ov = l->overflow;
    lc_t m;
    memset(&m, 0, sizeof(m));
    m.lay = l; m.d = c->d;
    m.left = 0; m.right = MEASURE_W; m.x = 0; m.y = 0;
    m.line_start = l->nbox;
    m.measure = 1;
    m.table_depth = c->table_depth;
    m.list_depth = c->list_depth;
    style_t s = *st;
    s.align = 0;
    layout_children(&m, n, &s, depth);
    flush_line(&m, 0);
    *minw = m.min_w;
    *maxw = m.max_x;
    l->nbox = nb; l->nlinks = nl; l->nanch = na;
    l->overflow = ov;
}

static void layout_table(lc_t *c, const node_t *t, const style_t *pst, int depth) {
    layout_t *l = c->lay;
    style_t st = *pst;
    st.align = 0;
    block_break(c, 4);
    // caption first
    for (const node_t *ch = t->first; ch; ch = ch->next)
        if (!ch->is_text && ch->tag == T_CAPTION) layout_node(c, ch, pst, depth + 1);
    // collect rows
    const node_t **rows = (const node_t **)malloc(sizeof(node_t *) * TMAX_ROWS);
    if (!rows) return;
    int nrows = 0;
    for (const node_t *ch = t->first; ch && nrows < TMAX_ROWS; ch = ch->next) {
        if (ch->is_text) continue;
        if (ch->tag == T_TR) rows[nrows++] = ch;
        else if (ch->tag == T_THEAD || ch->tag == T_TBODY || ch->tag == T_TFOOT)
            for (const node_t *r = ch->first; r && nrows < TMAX_ROWS; r = r->next) if (!r->is_text && r->tag == T_TR) rows[nrows++] = r;
    }
    if (!nrows) { free(rows); block_break(c, 4); return; }
    // cells and the column grid (rowspan aware)
    int capcells = 256, ncells = 0;
    cell_t *cells = (cell_t *)malloc(sizeof(cell_t) * (size_t)capcells);
    uint8_t *busy = (uint8_t *)calloc((size_t)nrows * TMAX_COLS, 1);   // grid slot taken by a rowspan
    if (!cells || !busy) { free(rows); free(cells); free(busy); return; }
    int ncols = 0;
    for (int r = 0; r < nrows; r++) {
        int col = 0;
        for (const node_t *ch = rows[r]->first; ch; ch = ch->next) {
            if (ch->is_text || (ch->tag != T_TD && ch->tag != T_TH)) continue;
            while (col < TMAX_COLS && busy[r * TMAX_COLS + col]) col++;
            if (col >= TMAX_COLS) break;
            if (ncells >= capcells) {
                cell_t *nc = (cell_t *)realloc(cells, sizeof(cell_t) * (size_t)capcells * 2);
                if (!nc) break;
                cells = nc; capcells *= 2;
            }
            cell_t *ce = &cells[ncells++];
            memset(ce, 0, sizeof(*ce));
            ce->node = ch; ce->row = r; ce->col = col;
            const char *cs = node_attr(ch, "colspan"), *rs = node_attr(ch, "rowspan");
            ce->colspan = cs ? atoi(cs) : 1;
            ce->rowspan = rs ? atoi(rs) : 1;
            if (ce->colspan < 1) ce->colspan = 1;
            if (ce->colspan > 16) ce->colspan = 16;
            if (col + ce->colspan > TMAX_COLS) ce->colspan = TMAX_COLS - col;
            if (ce->rowspan < 1) ce->rowspan = 1;
            if (r + ce->rowspan > nrows) ce->rowspan = nrows - r;
            for (int rr = r; rr < r + ce->rowspan; rr++)
                for (int cc = col; cc < col + ce->colspan; cc++) busy[rr * TMAX_COLS + cc] = 1;
            ce->fixw = -1;
            const char *va = node_attr(ch, "valign");
            if (!va) va = node_attr(rows[r], "valign");
            ce->valign = va ? (lower((unsigned char)va[0]) == 't' ? 0 : lower((unsigned char)va[0]) == 'b' && va[1] == 'o' ? 2 : lower((unsigned char)va[0]) == 'b' ? 0 : 1) : 1;
            col += ce->colspan;
            if (col > ncols) ncols = col;
        }
    }
    free(busy);
    if (!ncells || !ncols) { free(rows); free(cells); block_break(c, 4); return; }

    const char *bs = node_attr(t, "border");
    int border = bs ? (*bs ? atoi(bs) : 1) : 0;
    if (border < 0) border = 0;
    if (border > 8) border = 8;
    const char *ps = node_attr(t, "cellpadding"), *ss = node_attr(t, "cellspacing");
    int pad = ps ? atoi(ps) : 1, spc = ss ? atoi(ss) : 2;
    if (pad < 0) pad = 0;
    if (pad > 40) pad = 40;
    if (spc < 0) spc = 0;
    if (spc > 40) spc = 40;
    int cb = border ? 1 : 0;                    // cell border
    int avail = c->right - c->left;
    int pct = 0;
    int tw = parse_len(node_attr(t, "width"), avail, &pct);
    const char *css = node_attr(t, "style");
    if (tw < 0 && css && strstr(css, "width:100%")) tw = avail;
    if (tw > avail && !c->measure) tw = avail;

    // measure cells
    c->table_depth++;
    int colmin[TMAX_COLS], colmax[TMAX_COLS], colfix[TMAX_COLS], colpct[TMAX_COLS];
    for (int i = 0; i < ncols; i++) { colmin[i] = 0; colmax[i] = 0; colfix[i] = -1; colpct[i] = 0; }
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < ncells; i++) {
            cell_t *ce = &cells[i];
            if ((pass == 0) != (ce->colspan == 1)) continue;
            if (pass == 0) {
                style_t cs = st;
                if (ce->node->tag == T_TH) { cs.flags |= F_BOLD; }
                measure(c, ce->node, &cs, depth, &ce->minw, &ce->maxw);
                ce->minw += 2 * pad + 2 * cb;
                ce->maxw += 2 * pad + 2 * cb;
                int cp = 0;
                int fw = parse_len(node_attr(ce->node, "width"), 0, &cp);
                if (cp) { const char *wv = node_attr(ce->node, "width"); ce->pctw = wv ? atoi(wv) : 0; }
                else if (fw > 0) ce->fixw = fw;
            }
            if (ce->colspan == 1) {
                int k = ce->col;
                if (ce->minw > colmin[k]) colmin[k] = ce->minw;
                if (ce->maxw > colmax[k]) colmax[k] = ce->maxw;
                if (ce->fixw > 0 && ce->fixw > colfix[k]) colfix[k] = ce->fixw;
                if (ce->pctw > colpct[k]) colpct[k] = ce->pctw;
            } else {
                // spread what the spanned columns lack
                int smin = 0, smax = 0;
                for (int k = ce->col; k < ce->col + ce->colspan; k++) { smin += colmin[k]; smax += colmax[k]; }
                int gap = spc * (ce->colspan - 1);
                if (ce->minw > smin + gap) { int extra = ce->minw - smin - gap; for (int k = ce->col; k < ce->col + ce->colspan; k++) colmin[k] += extra / ce->colspan + (k == ce->col ? extra % ce->colspan : 0); }
                if (ce->maxw > smax + gap) { int extra = ce->maxw - smax - gap; for (int k = ce->col; k < ce->col + ce->colspan; k++) colmax[k] += extra / ce->colspan + (k == ce->col ? extra % ce->colspan : 0); }
            }
            (void)pass;
        }
        // the colspan pass needs the per-column values first: measure them now
        if (pass == 0) for (int i = 0; i < ncells; i++) {
            cell_t *ce = &cells[i];
            if (ce->colspan == 1) continue;
            style_t cs = st;
            if (ce->node->tag == T_TH) cs.flags |= F_BOLD;
            measure(c, ce->node, &cs, depth, &ce->minw, &ce->maxw);
            ce->minw += 2 * pad + 2 * cb;
            ce->maxw += 2 * pad + 2 * cb;
            ce->fixw = -1;
        }
    }
    for (int k = 0; k < ncols; k++) {
        if (colfix[k] > 0) { if (colfix[k] > colmax[k]) colmax[k] = colfix[k]; if (colmax[k] < colmin[k]) colmax[k] = colmin[k]; }
        if (colmax[k] < colmin[k]) colmax[k] = colmin[k];
    }
    int spacing = spc * (ncols + 1) + 2 * border;
    int summin = 0, summax = 0;
    for (int k = 0; k < ncols; k++) { summin += colmin[k]; summax += colmax[k]; }
    // percentages
    int target;
    if (tw > 0) target = tw;
    else target = summax + spacing < avail || c->measure ? summax + spacing : avail;
    for (int k = 0; k < ncols; k++) if (colpct[k] > 0 && !c->measure) {
        int want = (target - spacing) * colpct[k] / 100;
        if (want > colmax[k]) { summax += want - colmax[k]; colmax[k] = want; }
    }
    if (tw <= 0) target = summax + spacing < avail || c->measure ? summax + spacing : avail;
    int colw[TMAX_COLS];
    int inner = target - spacing;
    if (summax <= inner) {
        int extra = inner - summax;
        for (int k = 0; k < ncols; k++) colw[k] = colmax[k] + (summax > 0 ? (int)((int64_t)extra * colmax[k] / summax) : extra / ncols);
    } else if (summin >= inner) {
        for (int k = 0; k < ncols; k++) colw[k] = colmin[k];
    } else {
        int d = summax - summin;
        for (int k = 0; k < ncols; k++) colw[k] = colmin[k] + (int)((int64_t)(colmax[k] - colmin[k]) * (inner - summin) / (d ? d : 1));
    }
    int total = spacing;
    for (int k = 0; k < ncols; k++) total += colw[k];
    if (c->measure) {
        // measuring an enclosing cell: report our own widths
        int tmin = summin + spacing;
        if (tmin > c->min_w) c->min_w = tmin;
    }
    int tx = c->left;
    const char *al = node_attr(t, "align");
    if (al && (lower((unsigned char)al[0]) == 'c') && total < avail) tx += (avail - total) / 2;
    else if (al && lower((unsigned char)al[0]) == 'r' && total < avail) tx += avail - total;
    else if (pst->align == 1 && total < avail) tx += (avail - total) / 2;
    int colx[TMAX_COLS + 1];
    colx[0] = tx + border + spc;
    for (int k = 0; k < ncols; k++) colx[k + 1] = colx[k] + colw[k] + spc;

    rgb_t tbg;
    int has_tbg = parse_color(node_attr(t, "bgcolor"), &tbg) == 0;
    style_t tst = st;
    int dummy_b = 0, dummy_i = 0;
    inline_css(node_attr(t, "style"), &tst, &dummy_b, &dummy_i);
    if (!has_tbg && tst.has_bg && !(pst->has_bg && pst->bg == tst.bg)) { has_tbg = 1; tbg = tst.bg; }
    start_content(c);
    int ty = c->y;
    int table_box = -1;
    if (!c->measure && (has_tbg || border)) {
        box_t *b = add_box(c);
        if (b) { b->kind = has_tbg ? B_RECT : B_FRAME; b->x = tx; b->y = ty; b->w = total; b->fg = has_tbg ? tbg : 0x808080; table_box = l->nbox - 1; }
    }
    int *rowy = (int *)malloc(sizeof(int) * (size_t)(nrows + 1));
    if (!rowy) { free(rows); free(cells); c->table_depth--; return; }
    int y = ty + border + spc;
    int ci = 0;
    int spans[256], nspans = 0;         // cells with rowspan > 1 still open
    for (int r = 0; r < nrows; r++) {
        rowy[r] = y;
        rgb_t rbg;
        int has_rbg = parse_color(node_attr(rows[r], "bgcolor"), &rbg) == 0;
        int row_h = 0;
        int first = ci;
        for (; ci < ncells && cells[ci].row == r; ci++) {
            cell_t *ce = &cells[ci];
            int x0 = colx[ce->col], x1 = colx[ce->col + ce->colspan] - spc;
            style_t cs = st;
            if (ce->node->tag == T_TH) { cs.flags |= F_BOLD; cs.align = 1; }
            rgb_t cbg;
            if (parse_color(node_attr(ce->node, "bgcolor"), &cbg) == 0) { cs.bg = cbg; cs.has_bg = 1; }
            else if (has_rbg) { cs.bg = rbg; cs.has_bg = 1; }
            else if (has_tbg) { cs.bg = tbg; cs.has_bg = 1; }
            int cb2 = 0, ci2 = 0;
            if (inline_css(node_attr(ce->node, "style"), &cs, &cb2, &ci2)) { ce->box0 = ce->box1 = l->nbox; ce->bg_box = ce->frame_box = -1; continue; }
            apply_align_attr(ce->node, &cs);
            ce->bg_box = ce->frame_box = -1;
            if (!c->measure && cs.has_bg && !(pst->has_bg && cs.bg == pst->bg)) {
                box_t *b = add_box(c);
                if (b) { b->kind = B_RECT; b->x = x0; b->y = y; b->w = x1 - x0; b->fg = cs.bg; ce->bg_box = l->nbox - 1; }
            }
            if (!c->measure && border) {
                box_t *b = add_box(c);
                if (b) { b->kind = B_FRAME; b->x = x0; b->y = y; b->w = x1 - x0; b->fg = 0xA0A0A0; ce->frame_box = l->nbox - 1; }
            }
            lc_t sub;
            memset(&sub, 0, sizeof(sub));
            sub.lay = l; sub.d = c->d;
            sub.left = x0 + pad + cb; sub.right = x1 - pad - cb;
            if (sub.right <= sub.left) sub.right = sub.left + 1;
            sub.x = sub.left; sub.y = y + pad + cb;
            sub.line_start = l->nbox;
            sub.align = cs.align;
            sub.measure = c->measure;
            sub.table_depth = c->table_depth;
            sub.list_depth = c->list_depth;
            ce->box0 = l->nbox;
            ce->y0 = sub.y;
            layout_children(&sub, ce->node, &cs, depth + 1);
            flush_line(&sub, 0);
            ce->box1 = l->nbox;
            ce->h = sub.y - ce->y0;
            if (sub.max_x > c->max_x) c->max_x = sub.max_x;
            int need = ce->h + 2 * pad + 2 * cb;
            if (ce->rowspan == 1 && need > row_h) row_h = need;
        }
        if (row_h < 2 * pad + 2 * cb + 2) row_h = 2 * pad + 2 * cb + 2;
        // cells of this row, and rowspan cells ending in this row
        for (int pass = 0; pass < 2; pass++) {
            int from = pass == 0 ? first : 0, to = pass == 0 ? ci : nspans;
            for (int k = from; k < to; k++) {
                cell_t *ce = pass == 0 ? &cells[k] : &cells[spans[k]];
                if (ce->row + ce->rowspan - 1 != r) continue;
                if (ce->rowspan > 1) {
                    int have = y + row_h - rowy[ce->row];
                    int need = ce->h + 2 * pad + 2 * cb;
                    if (need > have) row_h += need - have;
                }
            }
        }
        rowy[r + 1] = y + row_h + spc;
        for (int pass = 0; pass < 2; pass++) {
            int from = pass == 0 ? first : 0, to = pass == 0 ? ci : nspans;
            for (int k = from; k < to; k++) {
                cell_t *ce = pass == 0 ? &cells[k] : &cells[spans[k]];
                if (ce->row + ce->rowspan - 1 != r) continue;
                if (pass == 0 && ce->rowspan > 1) continue;      // handled in the span pass
                int top = rowy[ce->row], hh = y + row_h - top;
                if (ce->bg_box >= 0) l->box[ce->bg_box].h = hh;
                if (ce->frame_box >= 0) l->box[ce->frame_box].h = hh;
                int slack = hh - (ce->h + 2 * pad + 2 * cb);
                int shift = ce->valign == 1 ? slack / 2 : ce->valign == 2 ? slack : 0;
                if (shift > 0) for (int b = ce->box0; b < ce->box1; b++) l->box[b].y += shift;
            }
        }
        // remember the new rowspan cells, forget the finished ones
        for (int k = first; k < ci; k++) if (cells[k].rowspan > 1 && nspans < 256) spans[nspans++] = k;
        for (int k = 0; k < nspans; ) { if (cells[spans[k]].row + cells[spans[k]].rowspan - 1 <= r) spans[k] = spans[--nspans]; else k++; }
        (void)first;
        y += row_h + spc;
        if (l->overflow) break;
    }
    int th = y - ty + border;
    if (table_box >= 0) l->box[table_box].h = th;
    if (border && has_tbg && !c->measure) {
        box_t *b = add_box(c);
        if (b) { b->kind = B_FRAME; b->x = tx; b->y = ty; b->w = total; b->h = th; b->fg = 0x808080; }
    }
    c->y = ty + th;
    c->line_start = l->nbox;
    c->x = c->left;
    if (tx + total > c->max_x) c->max_x = tx + total;
    c->table_depth--;
    free(rowy);
    free(rows);
    free(cells);
    block_break(c, 4);
}

// ---------------------------------------------------------------
void layout_free(layout_t *l) {
    free(l->box); free(l->links); free(l->anchors);
    ar_free(&l->ar);
    memset(l, 0, sizeof(*l));
}

void layout_doc(doc_t *d, int width, layout_t *l) {
    layout_free(l);
    l->bg = d->bg;
    if (width < 80) width = 80;
    lc_t c;
    memset(&c, 0, sizeof(c));
    c.lay = l; c.d = d;
    c.left = PAGE_MARGIN; c.right = width - PAGE_MARGIN;
    c.x = c.left; c.y = PAGE_MARGIN;
    c.line_start = 0;
    style_t st;
    memset(&st, 0, sizeof(st));
    st.fg = d->fg; st.bg = d->bg; st.scale = 1; st.link = -1;
    if (d->plain) st.flags |= F_MONO;
    layout_children(&c, d->root, &st, 0);
    flush_line(&c, 0);
    l->width = c.max_x + PAGE_MARGIN > width ? c.max_x + PAGE_MARGIN : width;
    l->height = c.y + c.pending_margin + PAGE_MARGIN;
}
