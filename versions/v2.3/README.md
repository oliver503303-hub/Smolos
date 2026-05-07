# SmolOS v2.3 — Desktop Edition

Eighth release on the **Ubuntu line** (Ubuntu desktop, `v1.MINOR`+).
v2.3 follows v2.2. The desktop folder series so far is
`v1.0 → v1.1 → v1.2 → v1.3 → v1.4 → v2.1 → v2.2 → v2.3`.

The release ships **one bug fix** and **one small new shell command**:

1. **Bug fix — `cat` no longer tears lines at chunk boundaries.**
   `src/kernel/shell.c::cmd_cat` used to stream the file in 256-byte
   chunks through `shell_print()`. `shell_print()` flushes any non-
   empty trailing buffer at the end of its input as a complete
   console row, so any chunk whose final byte was NOT a newline
   would push a partial line as a finished row, and the next chunk
   would continue on a fresh row — splitting a single file line
   into two console rows whenever the 256-byte boundary fell
   mid-line. Fix: `cmd_cat` now defers to `print_lines_range` (the
   helper introduced for `head`/`tail` in v2.2), which scans
   `f->data` directly and only emits a row at a real `\n` or at
   the `MAX_COLS` wrap boundary.

2. **Feature — `wc` shell built-in.**
   New POSIX-flavoured `wc [-l|-w|-c] <file>` command in
   `src/kernel/shell.c`. With no flag prints
   `<lines> <words> <bytes> <name>` like real `wc`. With `-l`,
   `-w`, or `-c` prints just the matching count and the name. Lines
   are `\n` count (a trailing partial line does not count); words
   are runs of non-whitespace; bytes is `f->size`. Single linear
   pass over `f->data`, no scratch allocation.

Apart from those two changes the binary behaves identically to v2.2:
same chrome, same apps, same SmolFS layout, same bootloaders, same
Pi-hole-only code path gated off, and the `head` / `tail` / `mv`
commands from v2.1 / v2.2 carry over unchanged.

## Headline changes

1. **Version bump.** `SMOLOS_VERSION_MAJOR/MINOR/STR` go from
   `2/2/"2.2"` to `2/3/"2.3"`. Boot splash, login chrome, About
   dialog, Help text, terminal `ver`, shell `ver`, and the
   generated `VERSION.TXT` all read `v2.3` on the next build.

2. **`cmd_cat` uses `print_lines_range`.** Multi-line files now
   render with one line per console row regardless of where the
   old chunk boundaries used to fall. Stack pressure drops from a
   257-byte staging buffer to the 121-byte buffer that
   `print_lines_range` already allocates inside its body.

3. **Shell `wc`.** New built-in:
   - `wc <file>` — `<lines> <words> <bytes> <name>`.
   - `wc -l <file>` — line count only.
   - `wc -w <file>` — word count only.
   - `wc -c <file>` — byte count only.
   Help text and the parser learn the new word; the text-mode
   recovery shell (`tshell.c`) intentionally stays minimal and
   does not gain it (matches the v2.2 call on `head`/`tail`).

## What did NOT change vs v2.2

- Disk geometry — superblock at LBA 2048, 128 inodes, 16384 data
  blocks, MBR partition entry at 446..461. **v2.2 disks mount in
  v2.3 and vice versa** (today's changes are shell-only).
- All kernel modules other than `shell.c` (cmd_cat refactor + `wc`
  + help line).
- SmolFS atomicity fix from v2.2 carries over unchanged.
- App set, chrome, palette, syscall numbers, scheduler, VMM,
  watchdog.
- Default GUI username `ubuntu`. Text-mode auto-login still uses
  `user`.
- Build entry points — `make`, `make run`, `make run-img`,
  `make run-disk`, `make pihole`, `make smolfs-format`.
- `Makefile`, `scripts/`, `tools/` (host-side `mkfs.smolfs` /
  `fsck.smolfs`).

## On-disk compat

Strict superset of v2.2. A v2.2 image mounts under v2.3 cleanly
(byte-identical SmolFS format, MBR partition entry, superblock at
LBA 2048). A v2.3 image mounts under v2.2 the same way — today's
changes touch only the windowed shell, never the disk format.

## What does NOT yet work

- BIOS-only (no UEFI / OVMF).
- Single CPU core (8259 PIC + PIT, no LAPIC).
- Requires `virtio-net-pci` for networking.
- ATA PIO still synchronous.
- No TCP. ICMP + UDP only.
- SMAP detected but not enforced.
- Real hardware unsupported (Proxmox / QEMU only).

## Files in this folder

- `README.md`   — this file.
- `BUILD.md`    — toolchain install + exact `make` invocation.
- `proxmox.md`  — full Proxmox VM spec (BIOS / CPU / RAM / disk / NIC).
- `specs.md`    — minimum + recommended VM specs.
- `changes.md`  — itemised differences vs v2.2.
- `Makefile`    — frozen build pipeline copy.
- `include/`    — `smolos/version.h` (now stamps 2.3).
- `iso_root/`   — README/BOOT/LICENSE/CHANGELOG.
- `scripts/`    — frozen helper scripts (MBR partition stamp,
                  blocklist generator).
- `src/`        — full kernel + boot source snapshot at the v2.3
                  commit (only `shell.c` differs vs v2.2).
- `tools/`      — `mkfs.smolfs`, `fsck.smolfs`.
- `smolos-ubuntu-v2.3.iso`  — BIOS-bootable El-Torito ISO.
- `smolos-ubuntu-v2.3.img`  — raw bootable disk image (16 MiB,
                              MBR-partitioned, SmolFS pre-seeded with
                              the v2.3 doc set).

The shipped `.iso` / `.img` were produced from this snapshot by the
exact `make` invocation in `BUILD.md`.
