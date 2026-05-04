# SmolOS v1.4 — changes vs v1.3

A **single-priority maintenance release**. The only behaviour change in
the kernel binary the Desktop edition actually links sits in the
text-mode recovery shell (banner now picks up the version from a
macro), plus the version-string single-source-of-truth bump.

The headline kernel-level change in v1.4 — pihole booting in offline
mode when no NIC is present — does not affect the Desktop edition,
because that code path is gated on `PIHOLE_BUILD`. It still ships in
the same source tree, so this snapshot is identical to the one used
to build `pihole-v1.4`.

On-disk SmolFS layout, build flow, and chrome are unchanged. v1.3
disks mount in v1.4 and vice versa.

## D1. Version bump to 1.4  (`include/smolos/version.h`)

```c
#define SMOLOS_VERSION_MAJOR 1
-#define SMOLOS_VERSION_MINOR 3
-#define SMOLOS_VERSION_STR   "1.3"
+#define SMOLOS_VERSION_MINOR 4
+#define SMOLOS_VERSION_STR   "1.4"
```

Everything that consumes those macros — boot splash, login chrome,
About dialog, Help text, terminal `ver`, shell `ver`, the seed-file
content in `fs.c`, ISO/IMG filenames, generated `VERSION.TXT`, the
`SmolOS Desktop Edition v1.4` string in `app_sysinfo.c` — picks up
the new number on the next build with no further edits. P2's
single-source-of-truth design from v1.3 is what makes a one-line
release possible.

## D2. Text-mode fallback banner uses the version macro  (`src/kernel/tshell.c`)

v1.3 hardcoded the version in the recovery shell's welcome message:

```c
ts_print("Type 'help' for commands. This is the v1.3 text-mode fallback.");
```

v1.4 uses the macro instead:

```c
ts_print("Type 'help' for commands. This is the "
         SMOLOS_VERSION_TAG " text-mode fallback.");
```

This was the last hardcoded `v1.3` literal in the Desktop binary. A
grep for `"v1\\.3"` in `versions/v1.4/src/` returns only historical
comments documenting which release introduced a feature.

## D3. ISO-root recovery doc bumped  (`iso_root/BOOT.TXT`)

The `Recovery — VESA fails on this BIOS` section in the BOOT.TXT that
ships in the El-Torito ISO root and in the SmolFS seed area now says
`SmolOS v1.4 falls back to VGA text mode 0x03 …` instead of `SmolOS
v1.3`. No other content change.

## What does NOT change

- `src/boot/boot.asm` (stage1) — byte-for-byte identical to v1.3.
- `src/boot/stage2.asm` — identical to v1.3 (E820 walk + text-mode
  fallback unchanged).
- All Desktop-edition kernel modules other than `tshell.c`.
- App set, chrome, palette, syscall numbers, scheduler.
- Disk image size (16 MiB), partition table, SmolFS layout, SmolFS
  block / inode geometry.
- Build toolchain (host gcc + nasm + xorriso + python3).
- Default username `ubuntu` for the GUI login. Text-mode auto-login
  still uses `user`.
- `Makefile`, `scripts/`, `tools/`, `iso_root/` (other than the
  BOOT.TXT version mention).

## On-disk compat

Strict superset of v1.3 on the storage side, which itself is a strict
superset of v1.2. A v1.3 image mounts under v1.4 cleanly (same SmolFS
format, same MBR partition entry, same superblock at LBA 2048). A v1.4
image mounts under v1.3 the same way. The host-pre-seeded files just
appear as normal SmolFS files either direction.

## Known issues remaining

- BIOS-only.
- Single CPU.
- ATA PIO is still synchronous (v1.2's wall-clock timeout still
  applies; moving to a worker / virtio-blk is a follow-up).
- No TCP. ICMP + UDP only.
- For the Desktop edition only: networking still requires
  `virtio-net-pci`. (Pi-hole edition learns to live without it in
  v1.4 — see `versions/pihole-v1.4/changes.md`.)
- SMAP detected but not enforced.
- VBE 1.x BIOSes drop into the text-mode fallback (no GUI). This is
  the intended design but worth noting if you expected the desktop.
- Real hardware unsupported.
