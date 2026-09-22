// SmolOS — Calculator. Fixed-point 6-decimal arithmetic (no SSE in
// the kernel). 5x5 keypad with Win98 chrome.

#include "kernel.h"
#include "wm.h"

#define FP_SCALE 1000000LL          // 10^6

typedef struct {
    char    display[32];
    int64_t acc;                    // running accumulator * FP_SCALE
    char    op;                     // 0, '+', '-', '*', '/'
    int     fresh;                  // start fresh on next digit
    int64_t memory;
    int     err;
    int     pressed_key;
} cal_state_t;

#define BTN_W 44
#define BTN_H 30
#define KEYS  (5 * 5)

typedef struct {
    int        col, row, w;
    const char *label;
    char       op;
    color_t    fg;
} key_t;

static const key_t keys[KEYS] = {
    {0,0,1,"MC",'M', COL_RED}, {1,0,1,"MR",'r', COL_RED}, {2,0,1,"MS",'s', COL_RED}, {3,0,1,"M+",'a', COL_RED},
    {4,0,1,"sqrt",'q', COL_BLUE},

    {0,1,1,"7",'7', COL_BLACK}, {1,1,1,"8",'8', COL_BLACK}, {2,1,1,"9",'9', COL_BLACK},
    {3,1,1,"/",'/', COL_RED},   {4,1,1,"%",'%', COL_BLUE},

    {0,2,1,"4",'4', COL_BLACK}, {1,2,1,"5",'5', COL_BLACK}, {2,2,1,"6",'6', COL_BLACK},
    {3,2,1,"*",'*', COL_RED},   {4,2,1,"1/x",'i', COL_BLUE},

    {0,3,1,"1",'1', COL_BLACK}, {1,3,1,"2",'2', COL_BLACK}, {2,3,1,"3",'3', COL_BLACK},
    {3,3,1,"-",'-', COL_RED},   {4,3,1,"=",'=', COL_RED},

    {0,4,2,"0",'0', COL_BLACK},
    {2,4,1,".",'.', COL_BLACK}, {3,4,1,"+",'+', COL_RED},
    {4,4,1,"C",'C', COL_RED},
};

static void cal_set_display_fp(cal_state_t *s, int64_t v) {
    int neg = 0;
    if (v < 0) { neg = 1; v = -v; }
    int64_t whole = v / FP_SCALE;
    int64_t frac  = v % FP_SCALE;
    char tmp[32];
    int n = 0;
    if (whole == 0) tmp[n++] = '0';
    else {
        char d[24]; int dn = 0;
        while (whole) { d[dn++] = '0' + (int)(whole % 10); whole /= 10; }
        while (dn--) tmp[n++] = d[dn];
    }
    if (frac > 0) {
        tmp[n++] = '.';
        char fd[8]; int fn = 0;
        for (int i = 0; i < 6; i++) { fd[fn++] = '0' + (int)(frac % 10); frac /= 10; }
        // print most-significant digit first; trim trailing zeros (least-sig first)
        int trim = 0;
        for (int i = 0; i < fn; i++) if (fd[i] != '0') { trim = i; break; }
        // we filled fd as least-sig-first (frac%10 first), so reverse:
        for (int i = fn - 1; i >= trim; i--) tmp[n++] = fd[i];
        while (n > 0 && tmp[n - 1] == '0') n--;
        if (n > 0 && tmp[n - 1] == '.') n--;
    }
    int o = 0;
    if (neg) s->display[o++] = '-';
    for (int i = 0; i < n && o < (int)sizeof(s->display) - 1; i++) s->display[o++] = tmp[i];
    s->display[o] = 0;
    s->err = 0;
}

static int64_t cal_parse(cal_state_t *s) {
    const char *p = s->display;
    int neg = 0;
    if (*p == '-') { neg = 1; p++; }
    int64_t w = 0;
    while (*p && *p != '.') {
        if (*p < '0' || *p > '9') break;
        w = w * 10 + (*p - '0');
        p++;
    }
    int64_t v = w * FP_SCALE;
    if (*p == '.') {
        p++;
        int64_t mul = FP_SCALE / 10;
        while (*p >= '0' && *p <= '9' && mul > 0) {
            v += (*p - '0') * mul;
            mul /= 10;
            p++;
        }
    }
    return neg ? -v : v;
}

static void cal_apply(cal_state_t *s) {
    int64_t cur = cal_parse(s);
    int64_t r = cur;
    if (s->op == '+') r = s->acc + cur;
    else if (s->op == '-') r = s->acc - cur;
    else if (s->op == '*') r = (s->acc * cur) / FP_SCALE;
    else if (s->op == '/') {
        if (cur == 0) { s->err = 1; ksnprintf(s->display, sizeof(s->display), "Cannot divide by zero"); return; }
        r = (s->acc * FP_SCALE) / cur;
    }
    s->acc = r;
    cal_set_display_fp(s, r);
}

static void cal_input_digit(cal_state_t *s, char d) {
    if (s->err) { s->display[0] = 0; s->err = 0; }
    if (s->fresh) { s->display[0] = 0; s->fresh = 0; }
    int n = (int)strlen(s->display);
    if (n >= 16) return;
    if (n == 0 && d == '.') { s->display[n++] = '0'; }
    if (d == '.' && strchr(s->display, '.')) return;
    if (n == 1 && s->display[0] == '0' && d != '.') n = 0;
    s->display[n++] = d;
    s->display[n] = 0;
}

static void cal_op(cal_state_t *s, char op) {
    if (s->op && !s->fresh) cal_apply(s);
    else                    s->acc = cal_parse(s);
    s->op = op;
    s->fresh = 1;
}

// integer sqrt via binary search; returns floor(sqrt(n)).
static int64_t isqrt_i(int64_t n) {
    if (n < 2) return n;
    int64_t lo = 1, hi = 0x100000000LL, r = 0;
    while (lo <= hi) {
        int64_t mid = lo + (hi - lo) / 2;
        // mid >= 1 here, so n / mid is well-defined. Use mid <= n/mid
        // to test mid*mid <= n without risking 64-bit overflow.
        if (mid <= n / mid) { r = mid; lo = mid + 1; }
        else                  hi = mid - 1;
    }
    return r;
}

// fp result for sqrt(x) where x is in fp units.
static int64_t isqrt_fp(int64_t n) {
    if (n <= 0) return 0;
    // result^2 = n in fp:  (r/F)^2 * F = n/F  ->  r^2 = n*F
    // so r = isqrt(n*F). We can't form n*F directly without overflow for
    // big n, but for our calculator's range (<= 10^9 in fp = 10^15 raw)
    // it fits in int64 if n <= 9.22e18 / FP_SCALE = 9.22e12. Plenty.
    return isqrt_i(n * FP_SCALE);
}

static void cal_press(cal_state_t *s, char op) {
    if (op >= '0' && op <= '9') cal_input_digit(s, op);
    else if (op == '.')         cal_input_digit(s, '.');
    else if (op == 'C') {
        s->display[0] = '0'; s->display[1] = 0;
        s->acc = 0; s->op = 0; s->fresh = 1; s->err = 0;
    } else if (op == '=') {
        if (s->op) cal_apply(s);
        s->op = 0; s->fresh = 1;
    } else if (op == '+' || op == '-' || op == '*' || op == '/') {
        cal_op(s, op);
    } else if (op == 'q') {
        int64_t v = cal_parse(s);
        if (v < 0) { s->err = 1; ksnprintf(s->display, sizeof(s->display), "Invalid input"); }
        else cal_set_display_fp(s, isqrt_fp(v));
        s->fresh = 1;
    } else if (op == 'i') {
        int64_t v = cal_parse(s);
        if (v == 0) { s->err = 1; ksnprintf(s->display, sizeof(s->display), "Cannot divide by zero"); }
        else cal_set_display_fp(s, (FP_SCALE * FP_SCALE) / v);
        s->fresh = 1;
    } else if (op == '%') {
        int64_t v = cal_parse(s);
        cal_set_display_fp(s, v / 100);
        s->fresh = 1;
    } else if (op == 'M') {
        s->memory = 0;
    } else if (op == 'r') {
        cal_set_display_fp(s, s->memory);
        s->fresh = 1;
    } else if (op == 's') {
        s->memory = cal_parse(s);
    } else if (op == 'a') {
        s->memory += cal_parse(s);
    }
}

static int btn_rect(int idx, int cx, int cy, int *x, int *y, int *w, int *h) {
    const key_t *k = &keys[idx];
    *x = cx + 8 + k->col * (BTN_W + 4);
    *y = cy + 64 + k->row * (BTN_H + 4);
    *w = BTN_W * k->w + (k->w - 1) * 4;
    *h = BTN_H;
    return 1;
}

static int cal_event(window_t *w, wm_msg_t *m) {
    cal_state_t *s = (cal_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    (void)ch;

    switch (m->type) {
        case WM_EVT_PAINT: {
            int dy = cy + 14;
            int dh = 32;
            int dw = 220;
            int dx = cx + (cw - dw) / 2;
            wm_draw_panel_sunken(dx, dy, dw, dh);
            int tw = gfx_text_width(s->display, 2);
            gfx_text(dx + dw - tw - 8, dy + (dh - 16) / 2,
                     s->display, COL_BLACK, COL_LIGHT_GRAY, 2);

            for (int i = 0; i < KEYS; i++) {
                if (!keys[i].label) continue;       // unused slot in the table
                int x, y, ww, hh;
                btn_rect(i, cx, cy, &x, &y, &ww, &hh);
                int pressed = (s->pressed_key == i);
                if (pressed) wm_draw_panel_sunken(x, y, ww, hh);
                else         wm_draw_panel_raised(x, y, ww, hh);
                int lw = gfx_text_width(keys[i].label, 1);
                gfx_text(x + (ww - lw) / 2 + (pressed ? 1 : 0),
                         y + (hh - 8) / 2 + (pressed ? 1 : 0),
                         keys[i].label, keys[i].fg, COL_LIGHT_GRAY, 1);
            }
            return 0;
        }
        case WM_EVT_MOUSE_DOWN:
            // Only the left button latches a key; a right-click gets no
            // matching MOUSE_UP and would otherwise fire on the next one.
            if (m->button != 1) return 0;
            for (int i = 0; i < KEYS; i++) {
                if (!keys[i].label) continue;
                int x, y, ww, hh;
                btn_rect(i, cx, cy, &x, &y, &ww, &hh);
                if (m->x >= x && m->x < x + ww &&
                    m->y >= y && m->y < y + hh) {
                    s->pressed_key = i;
                    wm_invalidate(w);
                    return 0;
                }
            }
            return 0;
        case WM_EVT_MOUSE_UP:
            if (s->pressed_key >= 0) {
                cal_press(s, keys[s->pressed_key].op);
                s->pressed_key = -1;
                wm_invalidate(w);
            }
            return 0;
        case WM_EVT_KEY: {
            char c = m->ch;
            if ((c >= '0' && c <= '9') || c == '.') cal_press(s, c);
            else if (c == '+' || c == '-' || c == '*' || c == '/') cal_press(s, c);
            else if (c == '\n' || c == '=') cal_press(s, '=');
            else if (c == 'c' || c == 'C' || c == KEY_ESC) cal_press(s, 'C');
            else if (c == KEY_BACKSPACE) {
                int n = (int)strlen(s->display);
                if (n > 0) { s->display[n - 1] = 0; }
                if (n <= 1) { s->display[0] = '0'; s->display[1] = 0; }
            }
            wm_invalidate(w);
            return 0;
        }
        case WM_EVT_BLUR:
            if (s->pressed_key >= 0) { s->pressed_key = -1; wm_invalidate(w); }
            return 0;
        case WM_EVT_CLOSE:
            kfree(s); return 0;
        default: return 0;
    }
}

void calculator_launch(void) {
    cal_state_t *s = (cal_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    s->display[0] = '0'; s->display[1] = 0;
    s->op = 0; s->fresh = 1;
    s->pressed_key = -1;
    if (!wm_create("Calculator", 200, 100, 260, 290,
                   COL_LIGHT_GRAY, cal_event, s)) { kfree(s); return; }
}
