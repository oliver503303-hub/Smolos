# SmolOS v4.1 — Desktop Edition (classic-XP-style)

Roadmap item 3: **a C library**. Ordinary C programs — `main(argc,
argv)`, `printf`, `fgets`, `fopen`, `malloc` — build against SmolOS and
run as processes with a console window. Same desktop, installer, file
system and process model as v4.0.

Headlines (full list in `changes.md`):

- **`user/libc` + `user/include`**: `<stdio.h>` (printf family with
  width/precision/`%f`, `FILE` streams, `fopen/fgets/fread/fwrite/
  fseek`, `sscanf/scanf`), `<stdlib.h>` (`malloc/calloc/realloc/free`,
  `exit/atexit`, `strtol`, `qsort/bsearch`, `rand`, `system`),
  `<string.h>`, `<ctype.h>`, `<errno.h>`, `<time.h>` (`time/gmtime/
  asctime`), `<unistd.h>` (`sleep/getpid`), `<assert.h>`, plus
  `smolos.h` for the console and process extras.
- **A console window for text programs**: 80x25, 200 lines of
  scrollback (PgUp/PgDn), line editing for `stdin`, stays open after
  the program exits so the output can be read. `stderr` goes to the
  serial log *and* the console.
- **Six C programs in the app pack**: `hello_c` (argv + stdin), `cat`,
  `wc`, `guess` (scanf game), `primes` (a 200 KiB sieve on the heap)
  and `libctest` — 447 self-checks of the library, all passing on the
  release image.
- **Terminal `run <program> [args]`** starts any program in the app
  pack as a process; `run list` shows them. The Run dialog does the
  same (`primes 5000`).
- **Two kernel fixes** found while testing: a window flush that landed
  while the WM was mid-repaint was lost for good (the redraw cleared
  the dirty flags *after* drawing); the first FOCUS event of a fresh
  window was filled from a NULL window pointer (garbage rectangle read
  from page 0).
- The 22 GUI apps now share the libc; section garbage collection makes
  every program ~10 KiB smaller (pack 597 → 724 KiB with six more
  programs).

## Files in this folder

| File                    | What                                                   |
| ----------------------- | ------------------------------------------------------ |
| `smolos-xp-v4.1.iso`    | Installer CD (El Torito, ~1.5 MiB): boot with an empty IDE disk attached |
| `smolos-xp-v4.1.img`    | 16 MiB raw disk image with SmolOS pre-installed (system + app pack) |
| `src/`, `user/`, `include/`, `scripts/`, `tools/`, `iso_root/`, `assets/`, `Makefile` | frozen source snapshot |
| `BUILD.md`              | how to rebuild exactly these binaries                  |
| `proxmox.md`            | full VM spec + QEMU command lines                      |
| `specs.md`              | minimum / recommended VM specs                         |
| `changes.md`            | everything that changed vs v4.0                        |
| `screenshots/`          | QEMU captures: libctest, hello_c, guess, primes, cat, Terminal, Crash Test |

## Try it

Boot `smolos-xp-v4.1.img`, log in, open **Terminal** and type:

```
run libctest
run hello_c one two "three four"
run guess
run primes 200000
run cat -n welcome.txt VERSION.TXT
run list
```

## Writing your own program

```c
#include <stdio.h>
int main(int argc, char **argv) {
    printf("hello, %s\n", argc > 1 ? argv[1] : "world");
    return 0;
}
```

Save it as `user/progs/myprog.c`, add `myprog` to `USER_PROGS` in the
`Makefile`, run `make`, and `run myprog you` from the Terminal.
