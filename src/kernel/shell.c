// SmolOS — interactive shell. Lives as a kernel task; later commits will
// flesh out its command set + filesystem integration.

#include "kernel.h"

#define CON_X        16
#define CON_Y        420
#define CON_W        980
#define CON_H        220
#define LINE_H       12
#define MAX_COLS     120
#define MAX_LINES    18
#define PROMPT_PFX   "smolos$ "

static char  con[MAX_LINES][MAX_COLS + 1];
static int   con_top = 0;        // index of oldest line
static int   con_used = 0;       // number of lines in the ring

static int   prompt_y;

static void redraw_console(void) {
    extern uint32_t gfx_w(void);
    extern void gfx_fill(int, int, int, int, color_t);
    extern void gfx_rect(int, int, int, int, color_t);
    extern void gfx_bevel(int, int, int, int, bool);
    extern void gfx_text(int, int, const char *, color_t, color_t, int);

    gfx_fill(CON_X, CON_Y, CON_W, CON_H, COL_BLACK);
    gfx_bevel(CON_X, CON_Y, CON_W, CON_H, true);

    int y = CON_Y + 6;
    for (int i = 0; i < con_used; i++) {
        int idx = (con_top + i) % MAX_LINES;
        gfx_text(CON_X + 6, y, con[idx], COL_GREEN, COL_BLACK, 1);
        y += LINE_H;
    }
    prompt_y = y;
}

static void con_push(const char *line) {
    int idx;
    if (con_used < MAX_LINES) {
        idx = (con_top + con_used) % MAX_LINES;
        con_used++;
    } else {
        idx = con_top;
        con_top = (con_top + 1) % MAX_LINES;
    }
    int n = 0;
    while (line[n] && n < MAX_COLS) { con[idx][n] = line[n]; n++; }
    con[idx][n] = 0;
    redraw_console();
}

void shell_print(const char *s) {
    // split on \n
    char buf[MAX_COLS + 1];
    int n = 0;
    while (*s) {
        if (*s == '\n' || n == MAX_COLS) {
            buf[n] = 0;
            con_push(buf);
            n = 0;
            if (*s == '\n') { s++; continue; }
        }
        buf[n++] = *s++;
    }
    if (n > 0) { buf[n] = 0; con_push(buf); }
}

void shell_printf(const char *fmt, ...) {
    char buf[256];
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    // dumb: route through ksnprintf-ish, then push
    // ksnprintf is variadic, we want a vsnprintf — for simplicity we
    // just handle %s/%d/%lu like ksnprintf via a wrapper.
    extern int ksnprintf(char *, size_t, const char *, ...);
    (void)ap;
    __builtin_va_end(ap);
    // Re-call ksnprintf with the same fmt + args. Since C doesn't let us
    // forward varargs without va_list, we just use the buffer + per-arg
    // helpers. As a shortcut, callers should format their own strings
    // and use shell_print. Keep this for trivial single-string lines.
    int i = 0;
    while (fmt[i] && i < (int)sizeof(buf) - 1) { buf[i] = fmt[i]; i++; }
    buf[i] = 0;
    shell_print(buf);
}

static void draw_prompt(const char *line) {
    extern void gfx_fill(int, int, int, int, color_t);
    extern void gfx_text(int, int, const char *, color_t, color_t, int);

    gfx_fill(CON_X + 6, prompt_y, CON_W - 12, LINE_H, COL_BLACK);
    char buf[MAX_COLS + 16];
    int n = 0;
    const char *p = PROMPT_PFX;
    while (*p && n < (int)sizeof(buf) - 1) buf[n++] = *p++;
    int i = 0;
    while (line[i] && n < (int)sizeof(buf) - 2) buf[n++] = line[i++];
    buf[n++] = '_';
    buf[n] = 0;
    gfx_text(CON_X + 6, prompt_y, buf, COL_WHITE, COL_BLACK, 1);
}

static void run_command(char *line) {
    while (*line == ' ') line++;
    if (!*line) return;

    char buf[MAX_COLS + 16];
    int n = 0;
    const char *p = PROMPT_PFX;
    while (*p && n < (int)sizeof(buf) - 1) buf[n++] = *p++;
    int i = 0;
    while (line[i] && n < (int)sizeof(buf) - 1) buf[n++] = line[i++];
    buf[n] = 0;
    con_push(buf);

    if (!strcmp(line, "help")) {
        shell_print("commands: help clear ps uptime echo ver hi");
    } else if (!strcmp(line, "clear")) {
        con_top = con_used = 0;
        redraw_console();
    } else if (!strcmp(line, "ps")) {
        int ids[16]; const char *names[16];
        task_list_snapshot(ids, names, 16);
        shell_print(" PID  NAME");
        for (int j = 0; j < 16 && ids[j]; j++) {
            char b[64];
            ksnprintf(b, sizeof(b), " %3d  %s", ids[j], names[j]);
            shell_print(b);
        }
    } else if (!strcmp(line, "uptime")) {
        uint64_t s = pit_ticks() / 100;
        char b[64];
        ksnprintf(b, sizeof(b), "up %lu seconds", (unsigned long)s);
        shell_print(b);
    } else if (!strncmp(line, "echo ", 5)) {
        shell_print(line + 5);
    } else if (!strcmp(line, "ver")) {
        shell_print("SmolOS dev — 64-bit, preemptive kernel");
    } else if (!strcmp(line, "hi")) {
        shell_print("hi back!");
    } else {
        char b[64];
        ksnprintf(b, sizeof(b), "unknown command: %s", line);
        shell_print(b);
    }
}

void shell_main(void *arg) {
    const char *user = (const char *)arg;

    redraw_console();
    char welcome[80];
    ksnprintf(welcome, sizeof(welcome),
              "SmolOS shell. Type 'help' for commands. user=%s",
              user ? user : "?");
    con_push(welcome);

    char line[MAX_COLS + 1];
    int  n = 0;
    line[0] = 0;
    draw_prompt(line);

    for (;;) {
        char c = kbd_getc();
        if (c == KEY_ENTER) {
            line[n] = 0;
            run_command(line);
            n = 0;
            line[0] = 0;
            draw_prompt(line);
        } else if (c == KEY_BACKSPACE) {
            if (n > 0) { n--; line[n] = 0; draw_prompt(line); }
        } else if (c >= 0x20 && c <= 0x7E && n < MAX_COLS) {
            line[n++] = c;
            line[n] = 0;
            draw_prompt(line);
        }
    }
}
