// SmolOS — interactive shell. Runs as a kernel task and renders an in-
// kernel terminal pane over the desktop. Supports a small command set
// and can spawn a ring-3 user program to demonstrate the syscall path.

#include "kernel.h"
#include "smolos/version.h"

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

// Forward decl — definition lives further down with `head` / `tail`.
static void print_lines_range(const fs_file_t *f, uint32_t start_off,
                              int lines_cap);

static void cmd_help(void) {
    shell_print("Built-in commands:");
    shell_print("  help           show this help");
    shell_print("  clear          clear the screen");
    shell_print("  ps             list tasks");
    shell_print("  uptime         seconds since boot");
    shell_print("  ver            kernel info");
    shell_print("  echo <text>    print arguments");
    shell_print("  free           memory stats");
    shell_print("  heap [classes|leaks|check]  kernel heap stats / leak sites / integrity walk");
    shell_print("  ls / dir       list files");
    shell_print("  cat / type <f> print file contents");
    shell_print("  head [-n N] <f> print the first N lines (default 10)");
    shell_print("  tail [-n N] <f> print the last N lines (default 10)");
    shell_print("  wc [-l|-w|-c] <f> count lines / words / bytes");
    shell_print("  cp / copy <src> <dst>  duplicate a file");
    shell_print("  mv / move <src> <dst>  rename a file");
    shell_print("  write <n> <s>  write string to file");
    shell_print("  rm / del <f>   delete file");
    shell_print("  touch <name>   create empty file");
    shell_print("  mkdir <name>   create directory marker");
    shell_print("  cd [path]      change working directory");
    shell_print("  pwd            print working directory");
    shell_print("  stat <name>    show file metadata");
    shell_print("  hexdump <name> hex+ASCII dump of a file");
    shell_print("  date           wall clock from CMOS RTC");
    shell_print("  beep [hz] [ms] PC speaker tone");
    shell_print("  rand           random 64-bit number");
    shell_print("  cpu            CPU vendor + brand + features");
    shell_print("  disk           ATA / SmolFS info");
    shell_print("  pci            PCI device table");
    shell_print("  sync           flush + report SmolFS state");
    shell_print("  shutdown       power off the machine");
    shell_print("  reboot         restart the machine");
    shell_print("  usertest       launch a ring-3 user task");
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

static void cmd_heap(int argc, char **argv) {
    const char *sub = argc > 1 ? argv[1] : "";
    if (!strcmp(sub, "check")) {
        int f = kheap_check(1);
        char b[80];
        ksnprintf(b, sizeof(b), "heap check: %d fault(s) found (details on serial)", f);
        shell_print(b);
    } else if (!strcmp(sub, "leaks")) {
        kheap_dump(shell_print, KHEAP_DUMP_SITES);
    } else if (!strcmp(sub, "classes")) {
        kheap_dump(shell_print, KHEAP_DUMP_CLASSES);
    } else {
        kheap_dump(shell_print, KHEAP_DUMP_SUMMARY);
    }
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

// cat the whole file into the scrollback. Defers to `print_lines_range`,
// which scans `f->data` directly and emits one console row per `\n` (or
// per MAX_COLS column wrap). The previous implementation streamed the
// file in 256-byte chunks through `shell_print` which had two bugs at
// chunk boundaries: (1) a line spanning the boundary was torn into two
// console rows because shell_print's tail-flush pushed the chunk's
// trailing partial as a complete row, and (2) the same path could
// silently drop an empty line if a file's blank-line `\n\n` straddled
// the boundary in just the wrong way (the trailing chunk's `n==0`
// tail-flush is a no-op). `print_lines_range` works on the in-RAM
// mirror of the file and avoids both — it never emits a row mid-line
// and it pushes blank lines via `con_push` directly. Stack pressure
// is now `MAX_COLS+1 = 121` bytes, well under the 4 KiB the old
// chunked path was already trying to avoid.
static void cmd_cat(const char *name) {
    if (!name) { shell_print("usage: cat <file>"); return; }
    fs_file_t *f = fs_find(name);
    if (!f) { shell_print("no such file"); return; }
    // FS_MAX_SIZE caps file size at 4096 bytes, so a file holds at
    // most FS_MAX_SIZE lines. Pass that as the cap so the loop scans
    // every byte without ever short-circuiting.
    print_lines_range(f, 0, FS_MAX_SIZE);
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

// SmolFS is a flat namespace; "directories" are an illusion the shell
// keeps for the user. mkdir creates a zero-byte marker entry whose name
// ends with '/'. cd/pwd track a path prefix in the shell session; ls
// then filters by that prefix. Schema-compatible with v1.2 disks.
static char g_cwd[FS_MAX_NAME] = "/";

static void cmd_cwd_print(void) { shell_print(g_cwd); }

static void cmd_mkdir(const char *name) {
    if (!name) { shell_print("usage: mkdir <name>"); return; }
    char marker[FS_MAX_NAME];
    int n = 0;
    while (name[n] && n < FS_MAX_NAME - 2) { marker[n] = name[n]; n++; }
    if (n > 0 && marker[n - 1] != '/') { marker[n++] = '/'; }
    marker[n] = 0;
    if (!fs_create(marker)) { shell_print("mkdir failed"); return; }
    fs_write(marker, "", 0);
}

static void cmd_cd(const char *path) {
    if (!path || !*path) { cmd_cwd_print(); return; }
    if (!strcmp(path, "/")) { g_cwd[0] = '/'; g_cwd[1] = 0; return; }
    int n = 0;
    while (path[n] && n < (int)sizeof(g_cwd) - 2) { g_cwd[n] = path[n]; n++; }
    if (n > 0 && g_cwd[n - 1] != '/') g_cwd[n++] = '/';
    g_cwd[n] = 0;
}

static void cmd_cp(int argc, char *argv[]) {
    if (argc < 3) { shell_print("usage: cp <src> <dst>"); return; }
    fs_file_t *src = fs_find(argv[1]);
    if (!src) { shell_print("cp: source not found"); return; }
    if (fs_write(argv[2], src->data, src->size) < 0)
        shell_print("cp: write failed");
}

// mv = rename. SmolFS has no in-place rename op so we do the obvious
// copy-then-unlink. If <src> and <dst> are the same name we treat that
// as a no-op rather than copying onto and then deleting ourselves. The
// new file inherits the source's bytes verbatim; mtime is bumped by
// fs_write (via sfs_write) to "now" — that matches how `mv` behaves on
// an inter-volume move on Unix.
static void cmd_mv(int argc, char *argv[]) {
    if (argc < 3) { shell_print("usage: mv <src> <dst>"); return; }
    if (!strcmp(argv[1], argv[2])) return;     // rename to self -> no-op
    fs_file_t *src = fs_find(argv[1]);
    if (!src) { shell_print("mv: source not found"); return; }
    if (fs_write(argv[2], src->data, src->size) < 0) {
        shell_print("mv: write failed");
        return;
    }
    if (fs_unlink(argv[1]) < 0) {
        // The dst is now created and the src is still around. That's a
        // worse state than not starting, but at least no data is lost.
        shell_print("mv: warning: dst written but src unlink failed");
    }
}

// Print up to `lines_cap` lines starting at byte offset `start_off` of
// the in-memory file mirror. Each line is pushed straight into the
// console scrollback via con_push() rather than shell_print() so that
// blank lines (row_n == 0 at the time we hit '\n') still occupy a row
// in the scrollback — shell_print drops empty top-level strings on
// the floor, which would silently swallow blank lines in the input.
// Lines longer than MAX_COLS get split into multiple scrollback rows
// at the column boundary. A final partial line (no trailing '\n') is
// still printed.
static void print_lines_range(const fs_file_t *f, uint32_t start_off,
                              int lines_cap) {
    char row[MAX_COLS + 1];
    int row_n = 0;
    int printed = 0;
    for (uint32_t i = start_off; i < f->size && printed < lines_cap; i++) {
        char c = (char)f->data[i];
        if (c == '\n') {
            row[row_n] = 0;
            con_push(row);
            row_n = 0;
            printed++;
            continue;
        }
        if (row_n == MAX_COLS) {
            row[row_n] = 0;
            con_push(row);
            row_n = 0;
        }
        row[row_n++] = c;
    }
    if (printed < lines_cap && row_n > 0) {
        row[row_n] = 0;
        con_push(row);
    }
}

// `head [-n N] <file>` and `tail [-n N] <file>`. N defaults to 10 to
// match POSIX. SmolFS files are tiny (≤ 50 KiB) and already mirrored
// in RAM via fs_find(), so a single linear scan over f->data is
// fine — no need for a streaming reader.
//
// tail walks the file backwards counting newlines until it has found
// N+1 of them (or hits the start), then forwards-prints the suffix.
// The +1 is because the newline that terminates a line lives at the
// END of that line, so to print the last N COMPLETE lines we have to
// step back over the boundary newline of line N+1.
static int parse_n_arg(int argc, char *argv[], int *file_idx_out) {
    int n = 10;
    int idx = 1;
    if (argc >= 4 && !strcmp(argv[1], "-n")) {
        n = 0;
        const char *p = argv[2];
        if (!*p) return -1;
        while (*p >= '0' && *p <= '9') {
            n = n * 10 + (*p - '0');
            if (n > 1000000) return -1;      // cap before it can overflow
            p++;
        }
        if (*p) return -1;     // non-numeric trailing chars
        if (n < 0) return -1;
        idx = 3;
    }
    *file_idx_out = idx;
    return n;
}

static void cmd_head(int argc, char *argv[]) {
    int file_idx = 1;
    int n = parse_n_arg(argc, argv, &file_idx);
    if (n < 0 || file_idx >= argc) {
        shell_print("usage: head [-n N] <file>");
        return;
    }
    fs_file_t *f = fs_find(argv[file_idx]);
    if (!f) { shell_print("head: not found"); return; }
    print_lines_range(f, 0, n);
}

static void cmd_tail(int argc, char *argv[]) {
    int file_idx = 1;
    int n = parse_n_arg(argc, argv, &file_idx);
    if (n < 0 || file_idx >= argc) {
        shell_print("usage: tail [-n N] <file>");
        return;
    }
    fs_file_t *f = fs_find(argv[file_idx]);
    if (!f) { shell_print("tail: not found"); return; }
    if (n == 0 || f->size == 0) return;

    // Walk backwards counting line terminators. We want the offset
    // just after the (N+1)-th '\n' from the end so the forward print
    // begins on the first byte of the last N lines. If the file has
    // fewer than N+1 newlines we start at offset 0.
    int seen = 0;
    uint32_t start = 0;
    // i ranges over [0, size-1]. A trailing '\n' at size-1 closes the
    // last line, so we treat it as the boundary of line 1, not line 0.
    // Skip it on the first iteration so it doesn't count.
    int skip_trailing = (f->data[f->size - 1] == '\n') ? 1 : 0;
    for (uint32_t off = f->size; off > 0; ) {
        off--;
        if (skip_trailing) { skip_trailing = 0; continue; }
        if (f->data[off] == '\n') {
            seen++;
            if (seen == n) { start = off + 1; break; }
        }
    }
    print_lines_range(f, start, n);
}

// `wc [-l|-w|-c] <file>` — POSIX line / word / byte count. With no
// flag the output mirrors real `wc`: `<lines> <words> <bytes> <name>`.
// With one flag only the matching count is printed (still followed by
// the filename, again per POSIX).
//
// Definitions follow POSIX:
//   * "lines" is the count of '\n' characters. A trailing partial line
//     with no terminator does NOT increment the line count.
//   * "words" is the count of maximal runs of non-whitespace, where
//     whitespace is space / tab / CR / LF (the same set the rest of the
//     shell treats as a token separator in tokenize()).
//   * "bytes" is f->size.
//
// The whole walk is a single pass over f->data; FS_MAX_SIZE caps a file
// at 4096 bytes so the counters comfortably fit in 32-bit ints.
#define WC_FLAG_LINES 0x1
#define WC_FLAG_WORDS 0x2
#define WC_FLAG_BYTES 0x4
#define WC_FLAG_ALL   (WC_FLAG_LINES | WC_FLAG_WORDS | WC_FLAG_BYTES)

static int wc_is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static void cmd_wc(int argc, char *argv[]) {
    int flags = 0;
    int file_idx = 1;
    if (argc >= 3 && argv[1][0] == '-' && argv[1][1] != 0 && argv[1][2] == 0) {
        switch (argv[1][1]) {
            case 'l': flags = WC_FLAG_LINES; break;
            case 'w': flags = WC_FLAG_WORDS; break;
            case 'c': flags = WC_FLAG_BYTES; break;
            default:  shell_print("usage: wc [-l|-w|-c] <file>"); return;
        }
        file_idx = 2;
    }
    if (file_idx >= argc) {
        shell_print("usage: wc [-l|-w|-c] <file>");
        return;
    }
    if (flags == 0) flags = WC_FLAG_ALL;

    fs_file_t *f = fs_find(argv[file_idx]);
    if (!f) { shell_print("wc: not found"); return; }

    uint32_t lines = 0, words = 0, bytes = f->size;
    int in_word = 0;
    for (uint32_t i = 0; i < f->size; i++) {
        char c = (char)f->data[i];
        if (c == '\n') lines++;
        if (wc_is_space(c)) {
            in_word = 0;
        } else if (!in_word) {
            in_word = 1;
            words++;
        }
    }

    char b[120];
    if (flags == WC_FLAG_ALL) {
        ksnprintf(b, sizeof(b), "%7u %7u %7u %s",
                  lines, words, bytes, f->name);
    } else if (flags == WC_FLAG_LINES) {
        ksnprintf(b, sizeof(b), "%7u %s", lines, f->name);
    } else if (flags == WC_FLAG_WORDS) {
        ksnprintf(b, sizeof(b), "%7u %s", words, f->name);
    } else { // WC_FLAG_BYTES
        ksnprintf(b, sizeof(b), "%7u %s", bytes, f->name);
    }
    shell_print(b);
}

static void cmd_stat(const char *name) {
    if (!name) { shell_print("usage: stat <file>"); return; }
    fs_file_t *f = fs_find(name);
    if (!f) { shell_print("stat: not found"); return; }
    char b[120];
    ksnprintf(b, sizeof(b), "  name : %s", f->name);    shell_print(b);
    ksnprintf(b, sizeof(b), "  size : %u bytes",         f->size); shell_print(b);
    ksnprintf(b, sizeof(b), "  store: %s",
              fs_uses_disk() ? "SmolFS on IDE disk" : "ramfs (volatile)");
    shell_print(b);
}

// Stream a hex+ASCII dump in 16-byte rows. Pre-format each row into a
// stack buffer rather than calling shell_print per cell.
static void cmd_hexdump(const char *name) {
    if (!name) { shell_print("usage: hexdump <file>"); return; }
    fs_file_t *f = fs_find(name);
    if (!f) { shell_print("hexdump: not found"); return; }
    char row[80];
    for (uint32_t off = 0; off < f->size; off += 16) {
        int p = ksnprintf(row, sizeof(row), "%08x  ", off);
        // hex columns
        for (uint32_t i = 0; i < 16; i++) {
            if (off + i < f->size) {
                p += ksnprintf(row + p, sizeof(row) - p, "%02x ",
                               f->data[off + i]);
            } else {
                p += ksnprintf(row + p, sizeof(row) - p, "   ");
            }
            if (i == 7) p += ksnprintf(row + p, sizeof(row) - p, " ");
        }
        // ASCII gutter
        p += ksnprintf(row + p, sizeof(row) - p, " |");
        for (uint32_t i = 0; i < 16 && off + i < f->size; i++) {
            uint8_t c = f->data[off + i];
            char printable = (c >= 0x20 && c <= 0x7E) ? (char)c : '.';
            row[p++] = printable;
            if ((size_t)p >= sizeof(row) - 2) break;
        }
        if ((size_t)p < sizeof(row) - 1) row[p++] = '|';
        row[p] = 0;
        shell_print(row);
    }
}

static void cmd_date(void) {
    rtc_time_t t; rtc_read(&t);
    char b[80];
    ksnprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d:%02d  (uptime %lus)",
              t.year, t.month, t.day, t.hour, t.minute, t.second,
              (unsigned long)(pit_ticks() / 100));
    shell_print(b);
}

static void cmd_beep(int argc, char *argv[]) {
    uint32_t hz = 880, ms = 250;
    if (argc > 1) {
        hz = 0; const char *p = argv[1];
        while (*p >= '0' && *p <= '9' && hz < 100000) { hz = hz * 10 + (uint32_t)(*p - '0'); p++; }
        if (hz < 20 || hz > 20000) hz = 880;
    }
    if (argc > 2) {
        ms = 0; const char *p = argv[2];
        while (*p >= '0' && *p <= '9' && ms < 100000) { ms = ms * 10 + (uint32_t)(*p - '0'); p++; }
        if (ms == 0) ms = 250;
        if (ms > 5000) ms = 5000;           // the shell task sleeps for this long
    }
    char b[40];
    ksnprintf(b, sizeof(b), "beep %u Hz / %u ms", hz, ms);
    shell_print(b);
    pcspk_beep(hz, ms);
}

static void cmd_rand(void) {
    char b[40];
    ksnprintf(b, sizeof(b), "%016lx", (unsigned long)rand64());
    shell_print(b);
}

static void cmd_cpu(void) {
    char b[120];
    ksnprintf(b, sizeof(b), "vendor: %s", cpu_vendor()); shell_print(b);
    ksnprintf(b, sizeof(b), "brand:  %s", cpu_brand());  shell_print(b);
    ksnprintf(b, sizeof(b),
              "feat:   sse=%d sse2=%d avx=%d rdrand=%d hyperv=%d",
              cpu_has_sse(), cpu_has_sse2(), cpu_has_avx(),
              cpu_has_rdrand(), cpu_has_hypervisor());
    shell_print(b);
}

static void cmd_disk(void) {
    char b[120];
    if (ata_present()) {
        ksnprintf(b, sizeof(b), "ata: %s, %u sectors (%u MiB)",
                  ata_model(), ata_total_sectors(), ata_total_sectors() / 2048);
        shell_print(b);
    } else {
        shell_print("ata: <none>");
    }
    if (sfs_mounted()) {
        ksnprintf(b, sizeof(b),
                  "smolfs: %u/%u inodes  %u/%u blocks  mount #%u",
                  sfs_used_inodes(), sfs_inode_count(),
                  sfs_used_blocks(), sfs_total_blocks(), sfs_mount_count());
        shell_print(b);
    } else {
        shell_print("smolfs: not mounted (running ramfs fallback)");
    }
}

static void cmd_pci(void) {
    char b[120];
    ksnprintf(b, sizeof(b), "%d device(s):", pci_count());
    shell_print(b);
    for (int i = 0; i < pci_count(); i++) {
        const pci_dev_t *d = pci_at(i);
        ksnprintf(b, sizeof(b),
                  "  %02x:%02x.%x  %04x:%04x  %-18s  %s",
                  d->bus, d->slot, d->fn,
                  d->vendor, d->device,
                  pci_vendor_name(d->vendor),
                  d->name);
        shell_print(b);
    }
}

static void cmd_sync(void) {
    if (sfs_mounted()) {
        char b[80];
        ksnprintf(b, sizeof(b), "smolfs synced: %u/%u blocks",
                  sfs_used_blocks(), sfs_total_blocks());
        shell_print(b);
    } else {
        shell_print("no disk fs mounted");
    }
}

static void cmd_shutdown(void) {
    shell_print("powering off...");
    power_off();
}

static void cmd_reboot(void) {
    shell_print("rebooting...");
    power_reboot();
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
    else if (!strcmp(argv[0], "ver")) {
        char vb[120];
        ksnprintf(vb, sizeof(vb),
                  "%s %s %s (build %s) - 64-bit kernel, SmolFS, virtio-net, ring-3",
                  SMOLOS_NAME, SMOLOS_EDITION_DESKTOP, SMOLOS_VERSION_TAG,
                  SMOLOS_BUILD_DATE);
        shell_print(vb);
    }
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
    else if (!strcmp(argv[0], "heap"))    cmd_heap(argc, argv);
    else if (!strcmp(argv[0], "ls") || !strcmp(argv[0], "dir"))
                                          cmd_ls();
    else if (!strcmp(argv[0], "cat") || !strcmp(argv[0], "type"))
                                          cmd_cat(argc > 1 ? argv[1] : 0);
    else if (!strcmp(argv[0], "head"))    cmd_head(argc, argv);
    else if (!strcmp(argv[0], "tail"))    cmd_tail(argc, argv);
    else if (!strcmp(argv[0], "wc"))      cmd_wc(argc, argv);
    else if (!strcmp(argv[0], "cp") || !strcmp(argv[0], "copy"))
                                          cmd_cp(argc, argv);
    else if (!strcmp(argv[0], "mv") || !strcmp(argv[0], "move"))
                                          cmd_mv(argc, argv);
    else if (!strcmp(argv[0], "write"))   cmd_write(argc, argv);
    else if (!strcmp(argv[0], "rm") || !strcmp(argv[0], "del"))
                                          cmd_rm(argc > 1 ? argv[1] : 0);
    else if (!strcmp(argv[0], "touch"))   cmd_touch(argc > 1 ? argv[1] : 0);
    else if (!strcmp(argv[0], "mkdir"))   cmd_mkdir(argc > 1 ? argv[1] : 0);
    else if (!strcmp(argv[0], "cd"))      cmd_cd(argc > 1 ? argv[1] : 0);
    else if (!strcmp(argv[0], "pwd"))     cmd_cwd_print();
    else if (!strcmp(argv[0], "stat"))    cmd_stat(argc > 1 ? argv[1] : 0);
    else if (!strcmp(argv[0], "hexdump")) cmd_hexdump(argc > 1 ? argv[1] : 0);
    else if (!strcmp(argv[0], "date"))    cmd_date();
    else if (!strcmp(argv[0], "beep"))    cmd_beep(argc, argv);
    else if (!strcmp(argv[0], "rand"))    cmd_rand();
    else if (!strcmp(argv[0], "cpu"))     cmd_cpu();
    else if (!strcmp(argv[0], "disk"))    cmd_disk();
    else if (!strcmp(argv[0], "pci"))     cmd_pci();
    else if (!strcmp(argv[0], "sync"))    cmd_sync();
    else if (!strcmp(argv[0], "shutdown")) cmd_shutdown();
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
