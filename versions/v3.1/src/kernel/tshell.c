// SmolOS — text-mode shell.
//
// Only spawned when stage2 fell back to VGA text 0x03 (BOOT_FLAG_TEXT_ONLY).
// No window manager, no graphics, no scheduler — just a polled keyboard
// loop on the boot stack that dispatches the same command set the
// graphical terminal exposes. Intentionally minimal: this is a recovery
// console, not a desktop replacement.

#include "kernel.h"
#include "smolos/version.h"

#define TS_LINE_MAX 80

static void ts_print(const char *s) { tcon_puts(s); tcon_putc('\n'); }
static void ts_prompt(void) { tcon_puts("smolos$ "); }

static int ts_streq(const char *a, const char *b) {
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == 0 && *b == 0;
}

static int ts_starts(const char *s, const char *pfx) {
    while (*pfx) { if (*s++ != *pfx++) return 0; }
    return 1;
}

static void ts_dec(uint64_t v) {
    char buf[24];
    int n = 0;
    if (v == 0) { tcon_putc('0'); return; }
    while (v && n < (int)sizeof(buf)) { buf[n++] = (char)('0' + v % 10); v /= 10; }
    while (n--) tcon_putc(buf[n]);
}

static void cmd_help(void) {
    ts_print("commands: help clear ls cat write rm touch ver free ps date");
}

static void cmd_ls(void) {
    fs_file_t *files[FS_MAX_FILES];
    int n = fs_list(files, FS_MAX_FILES);
    if (n == 0) { ts_print("(no files)"); return; }
    for (int i = 0; i < n; i++) {
        tcon_puts("  ");
        ts_dec(files[i]->size);
        tcon_puts("  ");
        tcon_puts(files[i]->name);
        tcon_putc('\n');
    }
}

static void cmd_cat(const char *name) {
    if (!name || !*name) { ts_print("usage: cat <file>"); return; }
    fs_file_t *f = fs_find(name);
    if (!f) { ts_print("no such file"); return; }
    for (uint32_t i = 0; i < f->size; i++) tcon_putc((char)f->data[i]);
    if (f->size == 0 || f->data[f->size - 1] != '\n') tcon_putc('\n');
}

static void cmd_rm(const char *name) {
    if (!name || !*name) { ts_print("usage: rm <file>"); return; }
    if (fs_unlink(name) < 0) ts_print("no such file");
}

// write <file> <text...>: replace the file's contents with the rest of
// the line (was advertised in `help` but never implemented).
static void cmd_write(char *rest) {
    while (*rest == ' ') rest++;
    char *name = rest;
    while (*rest && *rest != ' ') rest++;
    if (*rest) { *rest = 0; rest++; }
    while (*rest == ' ') rest++;
    if (!*name) { ts_print("usage: write <file> <text>"); return; }
    size_t n = strlen(rest);
    if (fs_write(name, rest, (uint32_t)n) < 0) ts_print("write failed");
}

static void cmd_touch(const char *name) {
    if (!name || !*name) { ts_print("usage: touch <file>"); return; }
    if (!fs_create(name)) ts_print("touch failed");
}

static void cmd_ver(void) {
    tcon_puts(SMOLOS_NAME " " SMOLOS_VERSION_TAG " (text-only fallback, build "
              SMOLOS_BUILD_DATE ")\n");
}

static void cmd_free(void) {
    uint64_t fr = pmm_free_count_frames();
    uint64_t tt = pmm_total_frames();
    tcon_puts("frames: ");
    ts_dec(fr); tcon_puts(" free / "); ts_dec(tt); tcon_puts(" total (");
    ts_dec((tt * PAGE_SIZE) >> 20); tcon_puts(" MiB)\n");
}

static void cmd_ps(void) {
    int ids[16]; const char *names[16];
    task_list_snapshot(ids, names, 16);
    if (!ids[0]) { ts_print("(no scheduler in text-only mode)"); return; }
    for (int i = 0; i < 16 && ids[i]; i++) {
        ts_dec((uint64_t)ids[i]); tcon_puts("  "); tcon_puts(names[i]); tcon_putc('\n');
    }
}

static void cmd_date(void) {
    rtc_time_t t; rtc_read(&t);
    ts_dec((uint64_t)t.year); tcon_putc('-');
    ts_dec((uint64_t)t.month); tcon_putc('-');
    ts_dec((uint64_t)t.day); tcon_putc(' ');
    ts_dec((uint64_t)t.hour); tcon_putc(':');
    ts_dec((uint64_t)t.minute); tcon_putc(':');
    ts_dec((uint64_t)t.second); tcon_putc('\n');
}

static void run_one(char *line) {
    while (*line == ' ') line++;
    if (!*line) return;
    if (ts_streq(line, "help"))         { cmd_help(); return; }
    if (ts_streq(line, "clear"))        { tcon_clear(); return; }
    if (ts_streq(line, "ls"))           { cmd_ls(); return; }
    if (ts_streq(line, "ver"))          { cmd_ver(); return; }
    if (ts_streq(line, "free"))         { cmd_free(); return; }
    if (ts_streq(line, "ps"))           { cmd_ps(); return; }
    if (ts_streq(line, "date"))         { cmd_date(); return; }
    if (ts_streq(line, "reboot"))       { power_reboot(); }
    if (ts_streq(line, "shutdown"))     { power_off(); }
    if (ts_starts(line, "cat "))        { cmd_cat(line + 4); return; }
    if (ts_starts(line, "rm "))         { cmd_rm(line + 3); return; }
    if (ts_starts(line, "touch "))      { cmd_touch(line + 6); return; }
    if (ts_starts(line, "write "))      { cmd_write(line + 6); return; }
    ts_print("unknown command (try 'help')");
}

void text_shell_run(void) {
    cmd_ver();
    ts_print("Type 'help' for commands. This is the "
             SMOLOS_VERSION_TAG " text-mode fallback.");
    char line[TS_LINE_MAX];
    int  n = 0;
    ts_prompt();
    for (;;) {
        char c = kbd_getc();
        if (c == KEY_ENTER) {
            tcon_putc('\n');
            line[n] = 0;
            run_one(line);
            n = 0;
            ts_prompt();
        } else if (c == KEY_BACKSPACE) {
            if (n > 0) { n--; tcon_putc('\b'); }
        } else if (c >= 0x20 && c <= 0x7E && n < TS_LINE_MAX - 1) {
            line[n++] = c;
            tcon_putc(c);
        }
    }
}
