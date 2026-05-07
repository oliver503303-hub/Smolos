# SmolOS v2.3 — changes vs v2.2

A two-priority release:

- **P1.** Bug fix in `shell.c::cmd_cat` so a multi-line file no
  longer has lines torn into multiple console rows when the old
  256-byte streaming chunk boundary fell mid-line.
- **P2.** New shell built-in: `wc [-l|-w|-c] <f>` — POSIX-style
  line / word / byte count. Pairs with last release's `head` /
  `tail` to round out the file-utility command set.

Plus a version-string bump (`2.2` → `2.3`).

The on-disk SmolFS layout, MBR partition table, and bootloaders
are byte-for-byte identical to v2.2. v2.2 disks mount in v2.3 and
vice versa.

## P1. `cmd_cat` chunk-boundary line tearing  (`src/kernel/shell.c`)

### What was broken

`cmd_cat`, before v2.3, streamed the file through `shell_print`
in 256-byte chunks:

```c
char chunk[257];
uint32_t off = 0;
while (off < n) {
    uint32_t take = n - off > 256 ? 256 : n - off;
    for (uint32_t i = 0; i < take; i++) chunk[i] = (char)f->data[off + i];
    chunk[take] = 0;
    shell_print(chunk);   // <-- problematic
    off += take;
}
```

The chunking itself was fine (avoiding a 4 KiB stack buffer is the
right move on the 16 KiB kernel stack). The problem was
`shell_print`'s end-of-input behaviour:

```c
void shell_print(const char *s) {
    char buf[MAX_COLS + 1];
    int n = 0;
    while (*s) {
        if (*s == '\n' || n == MAX_COLS) {
            buf[n] = 0; con_push(buf); n = 0;
            if (*s == '\n') { s++; continue; }
        }
        buf[n++] = *s++;
    }
    if (n > 0) { buf[n] = 0; con_push(buf); }   // <-- tail flush
}
```

If a chunk ended on a non-newline byte (the common case — a 256-
byte chunk almost never lines up with a `\n` in a real file), the
trailing partial line was pushed as a *complete* console row. The
next chunk then resumed on a fresh row. Net effect: any file line
crossing a 256-byte boundary was rendered as two console rows.

For LICENSE.TXT (1089 bytes, ~14 lines averaging ~75 chars) that
meant up to four mid-line tears per `cat`. The blank-line behaviour
turned out to be safe — a leading `'\n'` in a chunk does push an
empty `con_push("")` row — but the line-tear was unambiguously
wrong and is what the v2.2 handoff flagged as "the next bug to
hunt."

### The fix

`cmd_cat` now defers to `print_lines_range`, the helper introduced
for `head` / `tail` in v2.2. That function walks `f->data`
directly, splits at every real `\n` (including blank-line `\n\n`
runs), wraps at `MAX_COLS`, and pushes each row through `con_push`
— never `shell_print`. There is no chunking and no end-of-input
flush, so a line is split onto two console rows only when it
actually exceeds `MAX_COLS = 120` characters.

```c
static void cmd_cat(const char *name) {
    if (!name) { shell_print("usage: cat <file>"); return; }
    fs_file_t *f = fs_find(name);
    if (!f) { shell_print("no such file"); return; }
    print_lines_range(f, 0, FS_MAX_SIZE);   // FS_MAX_SIZE caps line count
}
```

`FS_MAX_SIZE = 4096` is the per-file size cap, and a file holds at
most that many lines (one byte each), so the cap is effectively
"all lines."

`print_lines_range`'s definition was already in `shell.c` further
down the file; only a forward declaration was needed at the top
of the built-in section.

### Verifying

- `cat README.TXT`, `cat LICENSE.TXT`, `cat CHANGELOG.TXT` now
  render with one console row per source line, matching `head -n
  100 <file>` output exactly.
- Stack pressure drops from a 257-byte chunk buffer to the 121-
  byte `row[]` inside `print_lines_range`.
- A `cat <empty-file>` is still a no-op (the `for` loop in
  `print_lines_range` iterates over `[0, f->size)` which is empty,
  and the trailing `printed < lines_cap && row_n > 0` guard is
  false because `row_n == 0`).
- A blank-line-only file (`hi\n\n\nthere\n`) renders three lines
  as expected.

## P2. `wc` shell built-in  (`src/kernel/shell.c`)

POSIX-style word/line/byte count. Single linear pass over
`f->data`, no allocation:

```
smolos$ wc README.TXT
     38     268    1561 README.TXT

smolos$ wc -l LICENSE.TXT
     23 LICENSE.TXT

smolos$ wc -w LICENSE.TXT
    169 LICENSE.TXT

smolos$ wc -c LICENSE.TXT
   1089 LICENSE.TXT
```

Definitions:

- **lines** — count of `\n` characters. A trailing partial line
  with no terminator does NOT increment the line count. (POSIX
  matches.)
- **words** — count of maximal runs of non-whitespace, where
  whitespace is `' '`, `'\t'`, `'\n'`, `'\r'` (the same set
  `tokenize()` uses).
- **bytes** — `f->size`.

Argument parser:

- `wc <f>` — print all three counts and the name.
- `wc -l <f>` / `wc -w <f>` / `wc -c <f>` — print only the
  matching count and the name.
- Unknown flags (`wc -x foo.txt`) print the usage line.
- Missing file (`wc`, `wc -l`) prints the usage line.

Wired up:

- `cmd_help()` — adds one help line:
  `wc [-l|-w|-c] <f> count lines / words / bytes`.
- `run_command()` — dispatches `wc` to `cmd_wc`.

The text-mode recovery shell (`tshell.c`) deliberately does NOT
gain `wc` — same call as v2.2 made for `head` / `tail`.

## P0. Version bump

- `include/smolos/version.h` `2.2` → `2.3`. Boot splash, login
  chrome, About dialog, Help text, terminal `ver`, shell `ver`,
  and the generated `VERSION.TXT` all stamp `v2.3` on the next
  build.

## What does NOT change

- `src/boot/boot.asm` (stage1) — byte-for-byte identical to v2.2.
- `src/boot/stage2.asm` — identical to v2.2.
- All kernel modules other than `shell.c`.
- SmolFS atomicity fix from v2.2 carries over unchanged.
- App set, chrome, palette, syscall numbers, scheduler.
- Disk image size (16 MiB), partition table, SmolFS layout, SmolFS
  block / inode geometry.
- Build toolchain (host gcc + nasm + xorriso + python3).
- Default username `ubuntu` for the GUI login.
- `Makefile`, `scripts/`, `tools/`, `iso_root/`.

## On-disk compat

Strict superset of v2.2. v2.2 ↔ v2.3 disks mount cleanly in either
direction. (The SmolFS layout has not changed since v1.0.)

## Edge project shipped alongside

- `edge-projects/v2.3-wc-demo/` — a tiny shell-script-style
  transcript that exercises `wc` end-to-end on the seeded ISO doc
  files. **Mode A** small companion demo (the kernel work today
  was minor — one bug fix + one paired feature).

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
