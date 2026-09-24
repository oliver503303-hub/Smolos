// SmolOS libc — the console window behind stdin/stdout.
//
// A text program does not know about windows, so the first byte it
// prints (or the first byte it reads) opens one: an 80x25 character
// grid with scrollback, rendered with the same runtime the GUI apps
// use (uwm.c / ugfx.c). Reads block by pumping window events until a
// line has been typed; the X button ends the program.

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "kernel.h"
#include "wm.h"
#include "smolos.h"
#include "syscall.h"

#define CON_COLS   80
#define CON_ROWS   25
#define CON_HIST   200        // rows of scrollback kept
#define CH_W       8
#define CH_H       11

static char      g_text[CON_HIST][CON_COLS + 1];
static int       g_top;              // first row of the ring
static int       g_rows;             // rows in use (<= CON_HIST)
static int       g_cx;               // cursor column in the last row
static int       g_scroll;           // rows scrolled back from the bottom (0 = live)
static window_t *g_win;
static int       g_alive;
static char      g_title[40] = "Console";
static char      g_inbuf[256];
static int       g_inlen, g_inready;
static int       g_exited, g_exit_code;

void app_pump(int block);            // uwm.c

// v5.1: daemon mode (smol_daemon): no window; output to the serial log.
// v5.6: also a program that asked for its console window and got none
// (the Server's screen shows its status page, not a desktop): it goes on
// without one. Its lines go to the log as they are when an account
// started it (the kernel puts "[app <name>]" in front of them), else
// with the program's name in front.
static int  g_daemon;
static char g_dtag[16];
static char g_dline[160];
static int  g_dlen;
void smol_daemon(const char *tag) {
    g_daemon = 1;
    strncpy(g_dtag, tag ? tag : "daemon", sizeof(g_dtag) - 1);
}
int smol_is_daemon(void) { return g_daemon; }
static void go_headless(void) {
    smol_identity_t id;
    memset(&id, 0, sizeof(id));
    sys_identity(&id);
    g_daemon = 2;
    if (id.user[0]) g_dtag[0] = 0;                 // the kernel names it
    else strncpy(g_dtag, g_title, sizeof(g_dtag) - 1);
}
static void daemon_flush(void) {
    char out[200];
    int n = g_dtag[0] ? snprintf(out, sizeof(out), "[%s] %.*s\n", g_dtag, g_dlen, g_dline)
                      : snprintf(out, sizeof(out), "%.*s\n", g_dlen, g_dline);
    if (n > (int)sizeof(out) - 1) n = (int)sizeof(out) - 1;
    sys_write(1, out, (uint64_t)n);
    g_dlen = 0;
}
static void daemon_write(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '\n') { daemon_flush(); continue; }
        if (c == '\r') continue;
        if ((unsigned char)c < 0x20 || (unsigned char)c > 0x7E) c = '?';
        if (g_dlen == (int)sizeof(g_dline)) daemon_flush();
        g_dline[g_dlen++] = c;
    }
}

static char *row_ptr(int i) { return g_text[(g_top + i) % CON_HIST]; }

static void newline(void) {
    if (g_rows < CON_HIST) g_rows++;
    else g_top = (g_top + 1) % CON_HIST;
    memset(row_ptr(g_rows - 1), 0, CON_COLS + 1);
    g_cx = 0;
}

static void put_char(char c) {
    if (g_rows == 0) newline();
    if (c == '\n') { newline(); return; }
    if (c == '\r') { g_cx = 0; return; }
    if (c == '\b') { if (g_cx > 0) { g_cx--; row_ptr(g_rows - 1)[g_cx] = 0; } return; }
    if (c == '\t') { do put_char(' '); while (g_cx % 8); return; }
    if ((unsigned char)c < 0x20 || (unsigned char)c > 0x7E) c = '?';
    if (g_cx >= CON_COLS) newline();
    char *r = row_ptr(g_rows - 1);
    r[g_cx++] = c;
}

static int con_event(window_t *w, wm_msg_t *m) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_BLACK);
            int vis = ch / CH_H; if (vis > CON_ROWS) vis = CON_ROWS;
            int last = g_rows - g_scroll;                    // exclusive
            int first = last - vis; if (first < 0) first = 0;
            int y = cy + 2;
            for (int i = first; i < last; i++, y += CH_H)
                gfx_text_t(cx + 4, y, row_ptr(i), 0xD8D8D8, 1);
            // cursor
            if (g_scroll == 0 && g_rows > 0 && !g_exited) {
                int cur_y = cy + 2 + (last - 1 - first) * CH_H;
                gfx_fill(cx + 4 + g_cx * CH_W, cur_y, CH_W, CH_H - 1, 0xA0A0A0);
            }
            if (g_exited) {
                char b[64];
                snprintf(b, sizeof(b), "[process exited with code %d - close this window]", g_exit_code);
                gfx_fill(cx, cy + ch - 12, cw, 12, 0x303030);
                gfx_text_t(cx + 4, cy + ch - 10, b, 0xF0D060, 1);
            }
            return 0;
        }
        case WM_EVT_KEY: {
            char c = m->ch;
            if (c == KEY_PGUP) { g_scroll += 10; if (g_scroll > g_rows - 1) g_scroll = g_rows > 0 ? g_rows - 1 : 0; wm_invalidate(w); return 0; }
            if (c == KEY_PGDN) { g_scroll -= 10; if (g_scroll < 0) g_scroll = 0; wm_invalidate(w); return 0; }
            if (g_exited) return 0;
            g_scroll = 0;
            if (c == KEY_ENTER) { put_char('\n'); g_inbuf[g_inlen] = 0; g_inready = 1; }
            else if (c == KEY_BACKSPACE) { if (g_inlen > 0) { g_inlen--; put_char('\b'); } }
            else if (c >= 0x20 && c <= 0x7E && g_inlen < (int)sizeof(g_inbuf) - 2) { g_inbuf[g_inlen++] = c; put_char(c); }
            else return 0;
            wm_invalidate(w);
            return 0;
        }
        case WM_EVT_CLOSE:
            g_alive = 0;
            return 0;
        default:
            return 0;
    }
}

int console_open(void) {
    if (g_daemon) return -1;
    if (g_win && g_alive) return 0;
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = CON_COLS * CH_W + 8 + 2 * WM_BORDER, h = CON_ROWS * CH_H + 4 + 2 * WM_BORDER + WM_TITLE_H;
    g_win = wm_create(g_title, (W - w) / 2, (H - h) / 2 - 20, w, h, COL_BLACK, con_event, (void *)&g_alive);
    if (!g_win) { go_headless(); return -1; }
    g_alive = 1;
    if (g_rows == 0) newline();
    return 0;
}
void console_set_title(const char *title) {
    strncpy(g_title, title, sizeof(g_title) - 1);
    if (g_win && g_alive) wm_set_title(g_win, g_title);
}
void console_clear(void) { g_top = 0; g_rows = 0; g_cx = 0; g_scroll = 0; newline(); if (g_win) wm_invalidate(g_win); }
int console_alive(void) { return g_win && g_alive; }

// Text arrives here a line (or a buffer) at a time from stdio. The
// window is repainted at most every ~30 ms so a chatty program is not
// bounded by the blit; reads and exit pump the loop anyway, so the last
// line always ends up on screen.
void console_write(const char *s, size_t n) {
    static uint64_t last_pump;
    if (g_daemon) { daemon_write(s, n); return; }
    if (!console_alive() && console_open() < 0) { if (g_daemon) daemon_write(s, n); return; }
    for (size_t i = 0; i < n; i++) put_char(s[i]);
    g_scroll = 0;
    wm_invalidate(g_win);
    uint64_t now = pit_ticks();
    if (now - last_pump >= 3 || last_pump == 0) {
        last_pump = now;
        app_pump(0);                   // paint + drain events without blocking
        if (!g_alive) exit(0);         // window closed under us
    }
}

// Blocking line-oriented read: returns the next byte of the typed line.
int console_getc(void) {
    static int pos;
    if (g_daemon) return -1;
    if (!console_alive() && console_open() < 0) return -1;
    while (!g_inready) {
        app_pump(1);
        if (!g_alive) exit(0);
    }
    if (pos < g_inlen) return (unsigned char)g_inbuf[pos++];
    // end of line
    pos = 0; g_inlen = 0; g_inready = 0;
    return '\n';
}

// exit(): if the program used the console, keep the window until the
// user closes it so the output can be read.
void __libc_exit_console(int code) {
    if (g_daemon && g_dlen) daemon_flush();
    if (!console_alive()) return;
    g_exited = 1; g_exit_code = code;
    wm_invalidate(g_win);
    while (g_alive) app_pump(1);
}
