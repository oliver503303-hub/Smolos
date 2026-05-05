# SmolOS v2.1 — Desktop Edition

Sixth release on the **Ubuntu line** (Ubuntu desktop, `v1.MINOR`+).
v2.1 follows v1.4 — the version number jumps because the unified
kernel was already at `2.0` after the source-only `pihole-v2.0` cut,
and v2.1 is the Ubuntu line catching up to (and one minor past) that
shared-kernel baseline. The desktop folder series goes
`v1.0 → v1.1 → v1.2 → v1.3 → v1.4 → v2.1`.

The release ships **one bug fix** and **one small new shell command**:

1. **Bug fix — `ksnprintf` learns `%p`.**
   `printf.c::ksnprintf` was missing a `%p` case. Every caller that
   used `%p` (notably the panic-screen renderer in `panic.c`, which
   pre-formats every register-dump line via `ksnprintf` before
   forwarding it to serial / kprintf / on-screen) was getting a
   literal `%p` in the output instead of the pointer value. Fix is a
   new `case 'p':` in the switch, mirroring the existing kvprintf
   path. Panic dumps now show actual register values on serial,
   kprintf, the VESA framebuffer, and the VGA-text fallback.

2. **Feature — `mv` / `move` shell command.**
   New built-in in `src/kernel/shell.c` that renames a file in
   SmolFS. SmolFS has no in-place rename op; `mv src dst` is
   implemented as the obvious copy-then-unlink (`fs_write`
   followed by `fs_unlink`). Same-name renames are a no-op.
   Help text and the command parser learn the new word; the
   companion edge-project demo (`edge-projects/v2.1-mv-demo/`)
   exercises it in 8 lines of shell.

Apart from those two changes the binary is byte-for-byte the same
v1.4 path: same chrome, same apps, same SmolFS layout, same
bootloaders, same Pi-hole-only code path gated off.

## Headline changes

1. **Version bump.** `SMOLOS_VERSION_MAJOR/MINOR/STR` go from
   `2/0/"2.0"` to `2/1/"2.1"`. Boot splash, login chrome, About
   dialog, Help text, terminal `ver`, shell `ver`, the seed-file
   content in `fs.c`, and the generated `VERSION.TXT` all read
   `v2.1` on the next build.

2. **`ksnprintf` handles `%p`.** New `case 'p':` in
   `src/kernel/printf.c::ksnprintf`. Pointer values are rendered
   as `0x` followed by 16 zero-padded lowercase hex digits, the
   same format `kvprintf` uses. The previous behaviour (literal
   `%p` plus a leaked va_arg) is gone.

3. **Shell `mv`.** New built-in: `mv <src> <dst>` (alias `move`).
   Help text, parser, and the new `cmd_mv()` body in
   `src/kernel/shell.c`. The text-mode recovery shell (`tshell.c`)
   intentionally does not gain `mv` — it stays a minimal recovery
   console.

## What did NOT change vs v1.4

- Disk geometry — superblock at LBA 2048, 128 inodes, 16384 data
  blocks, MBR partition entry at 446..461. **v1.4 disks mount in
  v2.1 and vice versa.**
- All kernel modules other than `printf.c` (the `%p` fix) and
  `shell.c` (the `mv` command + help line).
- App set, chrome, palette, syscall numbers, scheduler, VMM,
  watchdog.
- Default GUI username `ubuntu`. Text-mode auto-login still uses
  `user`.
- Build entry points — `make`, `make run`, `make run-img`,
  `make run-disk`, `make pihole`, `make smolfs-format`.
- `Makefile`, `scripts/`, `tools/` (host-side `mkfs.smolfs` /
  `fsck.smolfs`).
- `iso_root/BOOT.TXT` recovery section text — still mentions
  v1.4. It would be nicer to bump that to v2.1 too, but the
  recovery shell already prints the macro-derived tag; the on-CD
  doc is just text and stays slightly behind for one release.

## On-disk compat

Strict superset of v1.4. A v1.4 image mounts under v2.1 cleanly
(same SmolFS format, same MBR partition entry, same superblock at
LBA 2048). A v2.1 image mounts under v1.4 the same way — `mv` is
a shell-side feature, not a SmolFS schema change.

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
- `changes.md`  — itemised differences vs v1.4.
- `Makefile`    — frozen build pipeline copy.
- `include/`    — `smolos/version.h` (now stamps 2.1).
- `iso_root/`   — README/BOOT/LICENSE/CHANGELOG (unchanged from v1.4).
- `scripts/`    — frozen helper scripts (MBR partition stamp,
                  blocklist generator).
- `src/`        — full kernel + boot source snapshot at the v2.1
                  commit (touches `printf.c` and `shell.c`).
- `tools/`      — `mkfs.smolfs`, `fsck.smolfs`.
- `smolos-ubuntu-v2.1.iso`  — BIOS-bootable El-Torito ISO.
- `smolos-ubuntu-v2.1.img`  — raw bootable disk image (16 MiB,
                              MBR-partitioned, SmolFS pre-seeded with
                              the v2.1 doc set).

The shipped `.iso` / `.img` were produced from this snapshot by the
exact `make` invocation in `BUILD.md`.
