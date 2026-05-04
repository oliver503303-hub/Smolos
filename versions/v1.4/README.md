# SmolOS v1.4 — Desktop Edition

Fifth release on the **Ubuntu line** (`v1.MINOR`). v1.4 is a
maintenance release — the only Desktop-binary behaviour change is
that the text-mode recovery shell's welcome banner now reads its
version from the macro instead of a hardcoded literal. Everything
else flows from the version-string bump (`1.3` → `1.4`) via the
single source of truth introduced in v1.3.

The line continues to ship under the neutral branding established in
v1.3: **"SmolOS Desktop Edition"** with an "Ubuntu-inspired theme"
mention only in the About body. Default GUI username `ubuntu`.

The kernel-level change that motivated this release — pihole booting
in offline mode when no NIC is present — does not affect the Desktop
edition, because that code path is gated on `PIHOLE_BUILD`. It still
ships in this folder's `src/`, since the Desktop and Pi-hole editions
are built from the same unified source tree.

## Headline changes

1. **Version bump.** `SMOLOS_VERSION_MINOR` goes from 3 to 4. Boot
   splash, login chrome, About dialog, Help text, terminal `ver`,
   shell `ver`, the seed-file content in `fs.c`, and the generated
   `VERSION.TXT` all read `v1.4` on the next build.

2. **Recovery shell banner uses the macro.** v1.3's `text_shell_run`
   greeting hardcoded the version literal; v1.4 uses
   `SMOLOS_VERSION_TAG` so future bumps don't need a separate edit.
   This was the last hardcoded `v1.3` in the Desktop binary's text
   segment.

3. **BOOT.TXT recovery doc bumped.** The `iso_root/BOOT.TXT` that
   ships in the El-Torito ISO root and as a SmolFS seed file now
   says `SmolOS v1.4 falls back to VGA text mode 0x03 …` in its
   recovery section.

## What did NOT change vs v1.3

- Disk geometry — superblock at LBA 2048, 128 inodes, 16384 data
  blocks, MBR partition entry at 446..461. **v1.3 disks mount in v1.4
  and vice versa.** v1.4 is purely a string-content release on the
  Desktop side.
- All Desktop-edition kernel modules other than `tshell.c`.
- App set, chrome, palette, syscall numbers, scheduler.
- Default GUI username `ubuntu`. Text-mode auto-login still uses
  `user`.
- Build entry points — `make`, `make run`, `make run-img`,
  `make run-disk`, `make pihole`, `make smolfs-format`.
- `Makefile`, `scripts/`, `tools/` (host-side `mkfs.smolfs` /
  `fsck.smolfs`).
- All v1.3 features: BIOS E820 honoring, persistence story,
  SmolFS shell + GUI commands, stage2 disk diag, text-mode VGA
  fallback, panic with register dump, branding cleanup, docs in
  ISO root.

## On-disk compat

Strict superset of v1.3. A v1.3 image mounts under v1.4 cleanly
(same SmolFS format, same MBR partition entry, same superblock at
LBA 2048). A v1.4 image mounts under v1.3 the same way.

## What does NOT yet work

- BIOS-only (no UEFI / OVMF).
- Single CPU core (8259 PIC + PIT, no LAPIC).
- Requires `virtio-net-pci` for networking. (Pi-hole edition learns
  to live without it in v1.4 — see `versions/pihole-v1.4/`.)
- ATA PIO still synchronous.
- No TCP. ICMP + UDP only.
- SMAP detected but not enforced.
- Real hardware unsupported (Proxmox / QEMU only).

## Files in this folder

- `README.md`   — this file.
- `BUILD.md`    — toolchain install + exact `make` invocation.
- `proxmox.md`  — full Proxmox VM spec (BIOS / CPU / RAM / disk / NIC).
- `specs.md`    — minimum + recommended VM specs.
- `changes.md`  — itemised differences vs v1.3.
- `Makefile`    — frozen build pipeline copy (identical to v1.3).
- `include/`    — `smolos/version.h` (now stamps 1.4).
- `iso_root/`   — README/BOOT/LICENSE/CHANGELOG (BOOT.TXT bumped).
- `scripts/`    — frozen helper scripts (MBR partition stamp).
- `src/`        — full kernel + boot source snapshot at the v1.4
                  commit (touches `kernel.c` for the pihole-only
                  offline-mode path and `tshell.c` for the macro
                  banner).
- `tools/`      — `mkfs.smolfs`, `fsck.smolfs`.
- `smolos-ubuntu-v1.4.iso`  — BIOS-bootable El-Torito ISO (demo CD,
                              ramfs at runtime).
- `smolos-ubuntu-v1.4.img`  — raw bootable disk image (16 MiB,
                              MBR-partitioned, SmolFS pre-seeded with
                              the v1.4 doc set).

The shipped `.iso` / `.img` were produced from this snapshot by the
exact `make` invocation in `BUILD.md`. The Desktop binary is identical
to v1.3's modulo the version-string constants and the `tshell.c`
banner text.
