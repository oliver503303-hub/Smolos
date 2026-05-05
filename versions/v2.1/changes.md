# SmolOS v2.1 — changes vs v1.4

A two-priority release:

- **P1.** Bug fix in `printf.c::ksnprintf` so the panic register
  dump renders pointer values instead of literal `%p`.
- **P2.** New shell built-in: `mv` / `move`.

Plus a version-string bump (`2.0` → `2.1`).

The `2.0 → 2.1` jump matches the unified kernel version. The Ubuntu
desktop line skipped `2.0` (only `pihole-v2.0` shipped at that
kernel version, and it was source-only). v2.1 is the first Ubuntu
desktop release on the `2.x` kernel.

On-disk SmolFS layout, build flow, and chrome are unchanged. v1.4
disks mount in v2.1 and vice versa.

## P1. `ksnprintf` learns `%p`  (`src/kernel/printf.c`)

`kprintf` (via `kvprintf`) has always handled `%p`:

```c
// kvprintf
case 'p':
    serial_puts("0x");
    put_uint((uint64_t)(uintptr_t)__builtin_va_arg(ap, void *), 16, 0, 16, '0');
    break;
```

`ksnprintf`, the formatter the panic path uses to pre-build each
register-dump line, did **not** have a `%p` case. A format like
`"RAX=%p  RBX=%p  RCX=%p"` fell through to the default branch and
emitted a literal `%p` per spec, while never consuming the `void *`
arguments. The leaked args were harmless (no UB; nothing was read
from the va_list past the format string) but the user-visible panic
screen — exactly the moment when reading register values matters
most — looked like:

```
*** KERNEL PANIC ***  requested by user
RAX=%p  RBX=%p  RCX=%p
RDX=%p  RSI=%p  RDI=%p
RBP=%p  RSP=%p  RIP=%p
R8 =%p  R9 =%p  R10=%p
...
```

with no register values rendered. The serial path printed via
`kprintf` *is* fine (kprintf has %p), but the on-screen renderer in
panic.c uses pre-formatted strings from ksnprintf to avoid forwarding
its own va_list, so the on-screen dump was useless.

The fix is one new case in `ksnprintf`:

```c
case 'p': {
    uint64_t v = (uint64_t)(uintptr_t)__builtin_va_arg(ap, void *);
    EMIT('0'); EMIT('x');
    for (int i = 0; i < 16 && ni < (int)sizeof(numbuf); i++) {
        numbuf[ni++] = "0123456789abcdef"[v & 0xF];
        v >>= 4;
    }
    while (ni--) EMIT(numbuf[ni]);
    break;
}
```

Same output format as `kvprintf`'s `%p` (always 16-digit hex with
`0x` prefix and lowercase digits). No change to the function
signature, no change to callers. Verified by code review: the only
callers of `ksnprintf` with `%p` in the format string are the
register-dump and backtrace lines in `panic.c`; they all expect
16-digit hex and now get it.

## P2. `mv` / `move` shell built-in  (`src/kernel/shell.c`)

A new command in the windowed terminal:

```
smolos$ mv old.txt new.txt
smolos$ ls
total 1
      8  new.txt
```

SmolFS exposes no in-place rename op, so the implementation is the
obvious copy-then-unlink:

```c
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
        shell_print("mv: warning: dst written but src unlink failed");
    }
}
```

Wired up:

- `cmd_help()` — adds `  mv / move <src> <dst>  rename a file`.
- `run_command()` — dispatches `mv` and the `move` alias to
  `cmd_mv`.

Edge cases handled:

- `mv x x` → no-op (the rename-to-self degenerate case; without
  this guard the code would write a fresh inode for `x`, then
  unlink the same name, leaving the FS effectively empty).
- `mv missing dst` → "mv: source not found".
- `mv x dst` where the destination write fails → "mv: write
  failed". Source is unchanged; nothing is unlinked.
- `mv x dst` where the destination write succeeds but the source
  unlink then fails (this is a degenerate path that real SmolFS
  basically never produces — `fs_unlink` only fails if the source
  isn't found, which can't happen since we just looked it up) →
  "mv: warning: dst written but src unlink failed". Both files
  exist with identical contents; no data lost.

Same-name overwrite (`mv a b` where `b` already exists) overwrites
`b` because that is what `fs_create` / `fs_write` already do for the
existing-name case. That matches Unix `mv -f` more than POSIX `mv`,
but it is consistent with how the existing `cp` command behaves on
the same shell.

The recovery text-mode shell (`tshell.c`) deliberately does **not**
gain `mv` — it stays minimal (cat / rm / touch only) so a recovery
boot doesn't get fancier than it has to.

## P0. Version bump to 2.1  (`include/smolos/version.h`)

```c
 #define SMOLOS_VERSION_MAJOR 2
-#define SMOLOS_VERSION_MINOR 0
-#define SMOLOS_VERSION_STR   "2.0"
+#define SMOLOS_VERSION_MINOR 1
+#define SMOLOS_VERSION_STR   "2.1"
```

Everything that consumes those macros — boot splash, login chrome,
About dialog, Help text, terminal `ver`, shell `ver`, the seed-file
content in `fs.c`, ISO/IMG filenames, generated `VERSION.TXT` — picks
up the new number on the next build.

## What does NOT change

- `src/boot/boot.asm` (stage1) — byte-for-byte identical to v1.4.
- `src/boot/stage2.asm` — identical to v1.4.
- All kernel modules other than `printf.c` and `shell.c`.
- App set, chrome, palette, syscall numbers, scheduler.
- Disk image size (16 MiB), partition table, SmolFS layout, SmolFS
  block / inode geometry.
- Build toolchain (host gcc + nasm + xorriso + python3).
- Default username `ubuntu` for the GUI login.
- `Makefile`, `scripts/`, `tools/`, `iso_root/`.

## On-disk compat

Strict superset of v1.4. v1.4 ↔ v2.1 disks mount cleanly in either
direction.

## Edge project shipped alongside

- `edge-projects/v2.1-mv-demo/` — a tiny shell-script-style demo
  that exercises the new `mv` command end-to-end. **Mode A** small
  companion demo (the kernel work today was minor).

## Known issues remaining

- BIOS-only.
- Single CPU.
- ATA PIO still synchronous.
- No TCP. ICMP + UDP only.
- For the Desktop edition only: networking still requires
  `virtio-net-pci`.
- SMAP detected but not enforced.
- VBE 1.x BIOSes drop into the text-mode fallback (no GUI).
- Real hardware unsupported.
- `iso_root/BOOT.TXT` recovery section still says `v1.4` — text on
  the CD doc, not the running kernel; the recovery shell itself
  prints the macro-derived `v2.1` tag.
