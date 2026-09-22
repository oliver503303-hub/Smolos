# SmolOS v4.1 — changes vs v4.0

Roadmap item 3: **a libc for user programs**.

## The library (`user/libc/`, headers in `user/include/`)

| Header | What is there |
| --- | --- |
| `<string.h>` | `memset/memcpy/memmove/memcmp/memchr`, `strlen/strnlen`, `strcmp/strncmp/strcasecmp`, `strcpy/strncpy/strcat/strncat`, `strchr/strrchr/strstr/strspn/strcspn`, `strtok/strtok_r`, `strdup`, `strerror` |
| `<ctype.h>` | `isdigit … isxdigit`, `toupper/tolower` |
| `<stdlib.h>` | `malloc/calloc/realloc/free` (first-fit free list over `SYS_BRK`, coalescing, 64 KiB growth steps), `exit/_exit/abort/atexit`, `atoi/atol/strtol/strtoll/strtoul`, `abs/labs/div`, `rand/srand` (seeded from the kernel RNG), `qsort` (shell sort), `bsearch`, `getenv` (empty), `system("prog args")` (spawn + wait) |
| `<stdio.h>` | `FILE`, `stdin/stdout/stderr`, `printf/fprintf/sprintf/snprintf/v*` with flags `-+0`, width, precision, `%c %s %d %i %u %x %X %o %p %f %e %g %%` and `l/ll/z` modifiers, `puts/fputs/putchar/fputc`, `getchar/fgetc/ungetc/fgets`, `fopen` (`r w a` and `+`), `fclose/fflush`, `fread/fwrite`, `fseek/ftell/rewind`, `feof/ferror/clearerr`, `remove`, `perror`, `sscanf/scanf` (`%d %i %u %x %s %c %[…]`-less subset) |
| `<errno.h>` | `errno` + the usual constants |
| `<time.h>` | `time` (RTC), `clock`, `difftime`, `gmtime/localtime` (UTC), `asctime/ctime` |
| `<unistd.h>` | `sleep/usleep`, `getpid` |
| `<assert.h>` | `assert` → message on stderr + `abort` |
| `smolos.h` | `console_set_title/console_open/console_clear`, `smol_spawn/smol_wait`, `smol_ticks_ms` |

Files are whole-file buffers (SmolFS is a flat 50 KiB-per-file system):
`fopen("r")` reads the file into memory, writes go to the buffer and
`fflush/fclose` write it back with `SYS_FSWRITE`.

### The console (`user/libc/console.c`)

A text program does not know about windows, so the first byte written
to `stdout` (or read from `stdin`) opens one: 80x25 characters, 200
lines of scrollback (PgUp/PgDn), built on the same runtime the GUI apps
use. `stdout` is line-buffered; the window repaints at most every 30 ms
so a chatty program is not bounded by the blit. `stdin` reads a typed
line (Backspace works) and blocks in the event loop while waiting, so
the window stays responsive. Closing the window ends the program. When
the program exits the window stays with `[process exited with code N]`
until it is closed.

### Program start (`user/libc/start.c`)

`crt0.S` → `runtime_main(arg, exe)` → the argument string is split into
`argv` (double quotes group words, `argv[0]` is the program name) →
`main(argc, argv)` → `exit(ret)`.

## Programs (`user/progs/`)

| Program | What it shows |
| --- | --- |
| `hello_c` | `printf`, `argc/argv`, `fgets(stdin)` |
| `cat [-n] file…` | `fopen/fgets`, `stderr`, `strerror(errno)` |
| `wc [file…]` | `fgetc`, `isspace`, `perror`; with no files counts typed lines |
| `guess` | `scanf("%d")`, `rand`, input error recovery |
| `primes [limit]` | `calloc` of a 200 KiB sieve, `atol`, `smol_ticks_ms` |
| `libctest` | 447 checks of strings, ctype, numbers, heap (200 mixed blocks, 300 KiB block, realloc), printf/scanf, files (write 100 lines, read back, seek, append, remove), time; prints `ALL PASS` and exits 0 |

Start them from the Terminal: `run <name> [args]`; `run list` lists the
app pack. The Run dialog accepts `name args` too.

## Build (`Makefile`)

- `USER_PROGS := hello_c cat guess primes wc libctest`; a program is
  `user/progs/<name>.c` linked with `user/libc/start.c`.
- `user/libc/*.c` is compiled once and linked into **every** program;
  `user/lib/libsmol.c` lost its own strings, printf and heap and now
  wraps the libc (`kmalloc` = zero-filled `malloc`, `ksnprintf` =
  `vsnprintf`) so the 22 GUI apps compile unchanged.
- `-ffunction-sections -fdata-sections` + `--gc-sections`: programs
  shrink from ~41 KiB to ~21–25 KiB; the pack is 724 KiB for 28
  programs.
- Header dependencies now include `user/include/*.h` and `syscall.h`.

## Kernel

- **`wm.c`**: `wm_redraw()` clears `g_global_dirty` *before* the full
  repaint and `draw_window()` clears `w->dirty` before drawing. A
  process calling `SYS_WIN_FLUSH` while the WM task was mid-repaint had
  both flags cleared under it at the end of the repaint and the flush
  was never honoured — text programs showed only their first line.
- **`proc.c`**: `uwin_event` ignores callbacks until `u->w` is stored.
  `wm_create()` focuses the new window (a FOCUS callback) before
  `proc_win_create()` had assigned the pointer, so `ev_fill_window`
  read `w->x …` through NULL — the process received a rectangle made
  of real-mode IVT bytes and painted nothing. `ev_fill_window` also
  guards NULL, and the runtime ignores events without geometry.
- **Terminal** `run`: registry apps first; otherwise any program in the
  app pack is spawned with the rest of the line as its argument;
  `run list`. The Run dialog falls back the same way. Banner uses `-`
  instead of an em dash (the 8x8 font has no such glyph).
- `sys_exit` is declared `noreturn` in `syscall.h`.

## Tests

- `tools/qemu_libc.txt`: boots the disk image, runs `libctest` (waits
  for `[libctest] … ALL PASS` on serial), `hello_c one two` + typed
  input, `guess` with a number and a non-number, `primes 200000`,
  `cat -n welcome.txt VERSION.TXT`, `run nosuch`, `run list`.
- `tools/qemu_proc.txt` (Crash Test) and `tools/qemu_smoke.txt` rerun
  clean on the release image: all six faults handled, 90 s soak,
  `faults=0`.

## Sizes

| | v4.0 | v4.1 |
| --- | --- | --- |
| kernel | 318 KiB | 319 KiB |
| app pack | 597 KiB (22 programs) | 724 KiB (28 programs) |
| installer ISO | 1.40 MiB | 1.45 MiB |
| Pi-hole kernel | 558 KiB | 558 KiB (no user programs) |
