// SmolOS - Clock & Calendar. Reads real wall time from the CMOS RTC
// and renders an analog face with a Win98-style calendar to its right.

#include "kernel.h"
#include "wm.h"

typedef struct {
    int     show_calendar;
    int     month;       // 0..11
    int     year;        // displayed
} ck_state_t;

static const char *month_names[] = {
    "January", "February", "March", "April", "May", "June",
    "July", "August", "September", "October", "November", "December",
};

static int days_in_month(int m, int year) {
    static const int dim[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (m == 1 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0)) return 29;
    return dim[m];
}

// Zeller-ish: weekday for the 1st of (month, year). 0=Sunday.
static int weekday_of_first(int m, int year) {
    int Y = year, M = m + 1;
    if (M < 3) { M += 12; Y--; }
    int K = Y % 100, J = Y / 100;
    int h = (1 + (13 * (M + 1)) / 5 + K + K / 4 + J / 4 + 5 * J) % 7;
    // h: 0=Sat,1=Sun,...,6=Fri  -> we want 0=Sun
    return (h + 6) % 7;
}

static int isqrt_simple_(int n) {
    if (n < 2) return n;
    int lo = 0, hi = n, r = 0;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if ((long)mid * mid <= n) { r = mid; lo = mid + 1; } else hi = mid - 1;
    }
    return r;
}

// Approx sin/cos with a 64-entry table (degrees). 1024 = 1.0
static const int16_t sin_tab[64] = {
       0,  100,  200,  299,  397,  494,  590,  683,
     773,  860,  944, 1024, 1099, 1170, 1236, 1297,
    1352, 1402, 1446, 1484, 1516, 1542, 1561, 1574,
    1581, 1581, 1574, 1561, 1542, 1516, 1484, 1446,
    1402, 1352, 1297, 1236, 1170, 1099, 1024,  944,
     860,  773,  683,  590,  494,  397,  299,  200,
     100,    0, -100, -200, -299, -397, -494, -590,
    -683, -773, -860, -944,-1024,-1099,-1170,-1236
};
static int my_sin(int deg_64) {
    while (deg_64 < 0) deg_64 += 64;
    while (deg_64 >= 64) deg_64 -= 64;
    return sin_tab[deg_64];
}
static int my_cos(int deg_64) { return my_sin(deg_64 + 16); }

static void draw_analog(int cx, int cy, int r) {
    // dial
    for (int j = -r; j <= r; j++)
        for (int i = -r; i <= r; i++) {
            int d = i * i + j * j;
            if (d <= r * r) gfx_put_px(cx + i, cy + j, COL_WHITE);
        }
    for (int j = -r - 2; j <= r + 2; j++)
        for (int i = -r - 2; i <= r + 2; i++) {
            int d = i * i + j * j;
            if (d > (r - 1) * (r - 1) && d <= (r + 2) * (r + 2))
                gfx_put_px(cx + i, cy + j, COL_BLACK);
        }
    // tick marks
    for (int t = 0; t < 12; t++) {
        int ang = (t * 64) / 12;
        int x1 = cx + (my_sin(ang) * (r - 4)) / 1024;
        int y1 = cy - (my_cos(ang) * (r - 4)) / 1024;
        int x2 = cx + (my_sin(ang) * (r - 12)) / 1024;
        int y2 = cy - (my_cos(ang) * (r - 12)) / 1024;
        // crude: draw a few pixels along the segment
        for (int k = 0; k <= 8; k++) {
            int xx = x2 + (x1 - x2) * k / 8;
            int yy = y2 + (y1 - y2) * k / 8;
            gfx_put_px(xx, yy, COL_BLACK);
        }
    }
    // hands - real wall time from RTC
    rtc_time_t rt;
    rtc_read(&rt);
    int sec = rt.second;
    int mn  = rt.minute;
    int hr  = rt.hour % 12;
    int sang = (sec * 64) / 60;
    int mang = (mn * 64) / 60;
    int hang = ((hr * 64) / 12) + (mn * 64) / (60 * 12);

    int sx = cx + (my_sin(sang) * (r - 8))  / 1024;
    int sy = cy - (my_cos(sang) * (r - 8))  / 1024;
    int mx = cx + (my_sin(mang) * (r - 16)) / 1024;
    int my_ = cy - (my_cos(mang) * (r - 16)) / 1024;
    int hx = cx + (my_sin(hang) * (r - 32)) / 1024;
    int hy = cy - (my_cos(hang) * (r - 32)) / 1024;

    for (int k = 0; k <= 32; k++) {
        gfx_put_px(cx + (mx - cx) * k / 32, cy + (my_ - cy) * k / 32, COL_BLUE);
        gfx_put_px(cx + (hx - cx) * k / 32, cy + (hy - cy) * k / 32, COL_BLACK);
    }
    for (int k = 0; k <= 32; k++)
        gfx_put_px(cx + (sx - cx) * k / 32, cy + (sy - cy) * k / 32, COL_RED);
    gfx_fill(cx - 2, cy - 2, 4, 4, COL_BLACK);
    (void)isqrt_simple_;
}

static void draw_calendar(int x, int y, int w, int h, int month, int year) {
    // Defensive: month indexes month_names[] / dim[] below.
    if (month < 0 || month > 11) month = 0;
    gfx_fill(x, y, w, h, COL_LIGHT_GRAY);
    wm_draw_panel_sunken(x, y, w, h);
    char hdr[40];
    ksnprintf(hdr, sizeof(hdr), "%s %d", month_names[month], year);
    int hw = gfx_text_width(hdr, 1);
    gfx_text(x + (w - hw) / 2, y + 6, hdr, COL_BLACK, COL_LIGHT_GRAY, 1);
    static const char *days[] = { "Su","Mo","Tu","We","Th","Fr","Sa" };
    for (int i = 0; i < 7; i++) {
        gfx_text(x + 16 + i * 28, y + 24, days[i], COL_BLUE, COL_LIGHT_GRAY, 1);
    }
    int wd = weekday_of_first(month, year);
    int dim = days_in_month(month, year);
    int day = 1;
    for (int row = 0; row < 6; row++) {
        for (int col = 0; col < 7; col++) {
            if (row == 0 && col < wd) continue;
            if (day > dim) break;
            char buf[4];
            ksnprintf(buf, sizeof(buf), "%2d", day);
            int dx = x + 14 + col * 28;
            int dy = y + 40 + row * 16;
            gfx_text(dx, dy, buf, COL_BLACK, COL_LIGHT_GRAY, 1);
            day++;
        }
    }
}

static int ck_event(window_t *w, wm_msg_t *m) {
    ck_state_t *s = (ck_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);

    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
            int r = (cw < ch ? cw : (ch * 3 / 4)) / 2 - 16;
            draw_analog(cx + cw / 4, cy + ch / 2, r);
            // digital below the analog face
            char buf[16];
            rtc_time_t rt2;
            rtc_read(&rt2);
            ksnprintf(buf, sizeof(buf), "%02d:%02d:%02d",
                      rt2.hour, rt2.minute, rt2.second);
            int tw = gfx_text_width(buf, 2);
            gfx_text(cx + cw / 4 - tw / 2, cy + ch - 30,
                     buf, COL_BLACK, COL_LIGHT_GRAY, 2);
            // calendar on the right
            draw_calendar(cx + cw / 2, cy + 12, cw / 2 - 12, ch - 28,
                          s->month, s->year);
            return 0;
        }
        case WM_EVT_TIMER:
            wm_invalidate(w);
            return 0;
        case WM_EVT_KEY:
            if (m->ch == 'n' || m->ch == 'N') {
                s->month++;
                if (s->month > 11) { s->month = 0; s->year++; }
                wm_invalidate(w);
            } else if (m->ch == 'p' || m->ch == 'P') {
                s->month--;
                if (s->month < 0) { s->month = 11; s->year--; }
                wm_invalidate(w);
            }
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void clock_launch(void) {
    ck_state_t *s = (ck_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    rtc_time_t t; rtc_read(&t);
    // A flaky CMOS can hand back nonsense; clamp before it indexes
    // month_names[] / dim[].
    int mon = t.month;
    if (mon < 1)  mon = 1;
    if (mon > 12) mon = 12;
    s->month = mon - 1;
    s->year  = t.year;
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("Clock", (W - 480) / 2, (H - 280) / 2,
                   480, 280, COL_LIGHT_GRAY, ck_event, s)) { kfree(s); return; }
}
