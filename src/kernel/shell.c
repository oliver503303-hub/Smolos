// SmolOS — interactive shell. Runs as a kernel task and renders an in-
// kernel terminal pane over the desktop. Supports a small command set
// and can spawn a ring-3 user program to demonstrate the syscall path.

#include "kernel.h"

#define CON_X        16
#define CON_Y        420
#define CON_W        980
#define CON_H        220
#define LINE_H       12
#define MAX_COLS     120
#define MAX_LINES    18
#define PROMPT_PFX   "smolos$ "

extern void gfx_fill(int, int, int, int, color_t);
extern void gfx_bevel(int, int, int, int, bool);
extern void gfx_text(int, int, const char *, color_t, color_t, int);

static char  con[MAX_LINES][MAX_COLS + 1];
static int   con_top = 0;
static int   con_used = 0;
static int   prompt_y;

static void redraw_console(void) {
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

static void draw_prompt(const char *line) {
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

// --- argv tokenizer (in-place; mutates `line`) ---
static int tokenize(char *line, char *argv[], int max) {
    int n = 0;
    char *save = 0;
    char *t = strtok_r(line, " \t", &save);
    while (t && n < max - 1) {
        argv[n++] = t;
        t = strtok_r(0, " \t", &save);
    }
    argv[n] = 0;
    return n;
}

// ----------------------------------------------------------------------
// Built-in commands
// ----------------------------------------------------------------------
extern void usertest_run(void);

static void cmd_help(void) {
    shell_print("Built-in commands:");
    shell_print("  help           show this help");
    shell_print("  clear          clear the screen");
    shell_print("  ps             list tasks");
    shell_print("  uptime         seconds since boot");
    shell_print("  ver            kernel info");
    shell_print("  echo <text>    print arguments");
    shell_print("  free           memory stats");
    shell_print("  ls             list files in ramfs");
    shell_print("  cat <name>     print file contents");
    shell_print("  write <n> <s>  write string to file");
    shell_print("  rm <name>      delete file");
    shell_print("  touch <name>   create empty file");
    shell_print("  date           ticks/seconds counter");
    shell_print("  usertest       launch a ring-3 user task");
    shell_print("  reboot         force a triple fault");
    shell_print("  panic          deliberately crash");
}

static void cmd_ps(void) {
    int ids[16]; const char *names[16];
    task_list_snapshot(ids, names, 16);
    shell_print(" PID  NAME");
    for (int j = 0; j < 16 && ids[j]; j++) {
        char b[64];
        ksnprintf(b, sizeof(b), " %3d  %s", ids[j], names[j]);
        shell_print(b);
    }
}

static void cmd_free(void) {
    uint64_t f = pmm_free_count_frames();
    uint64_t t = pmm_total_frames();
    char b[80];
    ksnprintf(b, sizeof(b),
              "frames: %lu free / %lu total (%lu MiB / %lu MiB)",
              (unsigned long)f, (unsigned long)t,
              (unsigned long)((f * PAGE_SIZE) >> 20),
              (unsigned long)((t * PAGE_SIZE) >> 20));
    shell_print(b);
}

static void cmd_ls(void) {
    fs_file_t *files[FS_MAX_FILES];
    int n = fs_list(files, FS_MAX_FILES);
    if (n == 0) { shell_print("(no files)"); return; }
    char b[80];
    ksnprintf(b, sizeof(b), "total %d", n);
    shell_print(b);
    for (int i = 0; i < n; i++) {
        ksnprintf(b, sizeof(b), "  %5u  %s", files[i]->size, files[i]->name);
        shell_print(b);
    }
}

static void cmd_cat(const char *name) {
    if (!name) { shell_print("usage: cat <file>"); return; }
    fs_file_t *f = fs_find(name);
    if (!f) { shell_print("no such file"); return; }
    char buf[FS_MAX_SIZE + 1];
    uint32_t n = f->size < FS_MAX_SIZE ? f->size : FS_MAX_SIZE;
    for (uint32_t i = 0; i < n; i++) buf[i] = (char)f->data[i];
    buf[n] = 0;
    shell_print(buf);
}

static void cmd_write(int argc, char *argv[]) {
    if (argc < 3) { shell_print("usage: write <name> <text...>"); return; }
    char buf[FS_MAX_SIZE];
    int n = 0;
    for (int i = 2; i < argc; i++) {
        const char *p = argv[i];
        while (*p && n < FS_MAX_SIZE - 1) buf[n++] = *p++;
        if (i + 1 < argc && n < FS_MAX_SIZE - 1) buf[n++] = ' ';
    }
    if (fs_write(argv[1], buf, n) < 0) { shell_print("write failed"); return; }
    char ok[64];
    ksnprintf(ok, sizeof(ok), "wrote %d bytes to %s", n, argv[1]);
    shell_print(ok);
}

static void cmd_rm(const char *name) {
    if (!name) { shell_print("usage: rm <file>"); return; }
    if (fs_unlink(name) < 0) shell_print("no such file");
}

static void cmd_touch(const char *name) {
    if (!name) { shell_print("usage: touch <file>"); return; }
    if (!fs_create(name)) shell_print("touch failed");
}

static void cmd_date(void) {
    uint64_t t = pit_ticks();
    uint64_t s = t / 100;
    char b[64];
    ksnprintf(b, sizeof(b), "ticks=%lu  seconds=%lu",
              (unsigned long)t, (unsigned long)s);
    shell_print(b);
}

static void cmd_reboot(void) {
    shell_print("rebooting via triple fault...");
    // load null IDT and int — boom.
    struct { uint16_t l; uint64_t b; } __attribute__((packed)) idt = {0, 0};
    __asm__ __volatile__("lidt %0; int $0x03" : : "m"(idt));
    for (;;) { }
}

// ----------------------------------------------------------------------
// Command parser
// ----------------------------------------------------------------------
static void run_command(char *line) {
    while (*line == ' ') line++;
    if (!*line) return;

    // Echo prompt+command into the scrollback first.
    char echo[MAX_COLS + 16];
    ksnprintf(echo, sizeof(echo), "%s%s", PROMPT_PFX, line);
    con_push(echo);

    // tokenise (mutates line)
    char *argv[16];
    int argc = tokenize(line, argv, 16);
    if (argc == 0) return;

    if      (!strcmp(argv[0], "help"))    cmd_help();
    else if (!strcmp(argv[0], "clear"))   { con_top = con_used = 0; redraw_console(); }
    else if (!strcmp(argv[0], "ps"))      cmd_ps();
    else if (!strcmp(argv[0], "uptime")) {
        uint64_t s = pit_ticks() / 100;
        char b[64];
        ksnprintf(b, sizeof(b), "up %lu seconds", (unsigned long)s);
        shell_print(b);
    }
    else if (!strcmp(argv[0], "ver"))     shell_print("SmolOS dev — 64-bit preemptive kernel, ramfs, ring-3 userspace");
    else if (!strcmp(argv[0], "echo")) {
        char buf[MAX_COLS + 1];
        int n = 0;
        for (int i = 1; i < argc; i++) {
            const char *p = argv[i];
            while (*p && n < MAX_COLS - 1) buf[n++] = *p++;
            if (i + 1 < argc && n < MAX_COLS - 1) buf[n++] = ' ';
        }
        buf[n] = 0;
        shell_print(buf);
    }
    else if (!strcmp(argv[0], "free"))    cmd_free();
    else if (!strcmp(argv[0], "ls"))      cmd_ls();
    else if (!strcmp(argv[0], "cat"))     cmd_cat(argc > 1 ? argv[1] : 0);
    else if (!strcmp(argv[0], "write"))   cmd_write(argc, argv);
    else if (!strcmp(argv[0], "rm"))      cmd_rm(argc > 1 ? argv[1] : 0);
    else if (!strcmp(argv[0], "touch"))   cmd_touch(argc > 1 ? argv[1] : 0);
    else if (!strcmp(argv[0], "date"))    cmd_date();
    else if (!strcmp(argv[0], "usertest")) usertest_run();
    else if (!strcmp(argv[0], "reboot"))  cmd_reboot();
    else if (!strcmp(argv[0], "panic"))   panic("requested by user");
    else {
        char b[80];
        ksnprintf(b, sizeof(b), "unknown command: %s (try 'help')", argv[0]);
        shell_print(b);
    }
}

// ----------------------------------------------------------------------
// Entry
// ----------------------------------------------------------------------
void shell_main(void *arg) {
    const char *user = (const char *)arg;

    redraw_console();
    char welcome[80];
    ksnprintf(welcome, sizeof(welcome),
              "SmolOS shell. Type 'help' for commands.  user=%s",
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
            // copy then run, since run_command mutates
            char copy[MAX_COLS + 1];
            for (int i = 0; i <= n; i++) copy[i] = line[i];
            run_command(copy);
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
