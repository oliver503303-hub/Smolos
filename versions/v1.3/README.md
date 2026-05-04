# SmolOS v1.3 — Desktop Edition

Fourth release on the **Ubuntu line** (`v1.MINOR`). v1.3 is a kernel-only
feature + correctness release: BIOS memory map honored, text-mode boot
fallback, rich panic dumps, persistent host-side filesystem tooling,
and a complete branding pass that removes every misleading vendor
reference.

The line is still informally "Ubuntu" by source-tree convention
(aubergine + orange chrome, default username `ubuntu`), but the
on-screen branding is now neutral: **"SmolOS Desktop Edition"** with
an "Ubuntu-inspired theme" mention only in the About body.

## Headline changes

1. **BIOS E820 memory map** (P1). Stage2 walks INT 15h EAX=E820h
   before VESA setup and passes a real memory map to the kernel. PMM
   starts with everything in `[PMM_BASE..PMM_LIMIT)` reserved, then
   frees only frames the BIOS marked type=1 usable. PCI MMIO holes /
   ACPI reclaim / reserved regions stay reserved instead of being
   handed out to apps. Falls back to the v1.2 flat-1-GiB assumption
   if the BIOS supplies no map.

2. **Single source of truth for version** (P2). New
   `include/smolos/version.h` defines `SMOLOS_VERSION_MAJOR/MINOR/STR`
   and `SMOLOS_BUILD_DATE`. Boot banner, About dialog, Help text,
   shell `ver`, terminal `ver`, the dosprompt header, and the ISO/IMG
   filenames all read from the same macros — no more drift.

3. **Persistence story: smolos.iso + smolos.img + host tools** (P3).
   The release ships two clearly differentiated artefacts. The ISO is
   a demo CD that boots into the in-RAM ramfs (clearly labelled in
   the boot banner and Explorer status bar). The IMG is a writable
   raw disk with the SmolFS partition pre-formatted on the host via
   the new `tools/mkfs.smolfs` and seeded with the doc set.
   `tools/fsck.smolfs` validates the on-disk format. New
   `make smolfs-format` target re-seeds an existing image.

4. **SmolFS shell + GUI commands** (P4). Both the kernel terminal
   pane and the windowed Terminal app now support `dir`/`ls`,
   `type`/`cat`, `copy`/`cp`, `mkdir`, `rm`/`del`, `touch`, `cd`,
   `pwd`, `stat`, `hexdump`. SmolFS stays flat on disk; directories
   are a path-prefix illusion the shell tracks per-session, so the
   v1.2 disk format is untouched. Explorer double-click dispatches
   text files to Notepad and binary to a new HexView (90%-printable-
   ASCII heuristic over the first 256 bytes).

5. **Stage2 disk-failure diagnostic** (P5). When a kernel-load chunk
   exhausts retries, stage2 now prints a structured five-line dump
   with `drive`, `lba`, `count`, `ah`, `retry` instead of just
   `AH=NN`. New `print_dec32` helper does 32-bit unsigned decimal
   output via NASM's auto-prefixed `div ecx`.

6. **Text-mode VGA fallback** (P6). If every VBE LFB mode fails,
   stage2 sets INT 10h text mode 0x03 and signals the kernel via a
   new `BOOT_FLAG_TEXT_ONLY` bit in the boot info. The kernel
   detects it, skips splash / login / WM, and runs a polled-keyboard
   recovery shell on the boot stack. New `tcon.c` writes directly
   to 0xB8000; new `tshell.c` is the recovery command set.

7. **Kernel panic with full register dump** (P7). `panic` is now a
   macro that stamps `__FILE__`/`__LINE__`. The dump renders RAX..R15,
   RBP, RSP, RIP, RFLAGS, CR0/CR2/CR3/CR4, CS/SS, exception vector
   + error code, an RBP-walk backtrace (with a top-16-RSP fallback
   that flags code-looking entries), and 16 bytes at RIP if the
   address looks mapped. Renders in both VESA and text-fallback
   modes. **Ctrl+Alt+Del actually reboots** — panic spin-polls the
   PS/2 data port directly so the IRQ infrastructure (which may
   itself be the casualty) isn't required.

8. **Branding cleanup** (P8). Removed `Microsoft(R) SmolDOS`,
   `(C)Copyright Oliver 1985-2026.`, `MS-DOS Prompt` (renamed to
   `Command Prompt`), `32 GiB host disk minimum spec`, `Ubuntu
   Edition` (renamed to `Desktop Edition`). Login screen now reads
   `(demo build - any password accepted)` so nobody mistakes the
   greeter for an authentication boundary.

9. **Docs in the ISO root** (P9). README.TXT, VERSION.TXT, BOOT.TXT,
   LICENSE.TXT, CHANGELOG.TXT now ship in the El Torito root and as
   seed files inside the IMG's SmolFS area.

## What did NOT change vs v1.2

- Disk geometry — superblock at LBA 2048, 128 inodes, 16384 data
  blocks, MBR partition entry at 446..461. **v1.2 disks mount in v1.3
  and vice versa.** v1.3 only adds new code paths; the on-disk format
  is bit-compatible.
- Default username `ubuntu` (the GUI login still pre-fills this; the
  text-mode recovery shell auto-logs in as `user`).
- Aubergine + orange chrome.
- Ubuntu-line app set, syscall surface, scheduler, virtio-net, ATA.
- Build entry points — `make`, `make run`, `make run-img`,
  `make run-disk`, `make pihole`. New: `make smolfs-format`.

## On-disk compat

Strict superset of v1.2:

- A v1.2 image mounts under v1.3 cleanly. The kernel's behaviour
  changes (it now consumes the host-side mkfs's seed files), but
  the FS layout is identical.
- A v1.3 image mounts under v1.2 because the SmolFS format is the
  same. The host-pre-seeded files just appear as normal SmolFS files.

## What does NOT yet work

- BIOS-only (no UEFI / OVMF).
- Single CPU core (8259 PIC + PIT, no LAPIC).
- Requires `virtio-net-pci` for networking.
- ATA PIO still synchronous; v1.2's wall-clock timeout still applies.
- No TCP. ICMP + UDP only.
- SMAP detected but not enforced.
- Real hardware unsupported (Proxmox / QEMU only).

## Files in this folder

- `README.md`   — this file.
- `BUILD.md`    — toolchain install + exact `make` invocation.
- `proxmox.md`  — full Proxmox VM spec (BIOS / CPU / RAM / disk / NIC).
- `specs.md`    — minimum + recommended VM specs.
- `changes.md`  — itemised differences vs v1.2.
- `Makefile`    — frozen build pipeline copy.
- `include/`    — `smolos/version.h` (new in v1.3).
- `iso_root/`   — README/BOOT/LICENSE/CHANGELOG that go into the ISO root.
- `scripts/`    — frozen helper scripts (MBR partition stamp).
- `src/`        — full kernel + boot source snapshot.
- `tools/`      — `mkfs.smolfs`, `fsck.smolfs` (new in v1.3).
- `smolos-ubuntu-v1.3.iso`  — BIOS-bootable El-Torito ISO (demo CD,
                              ramfs at runtime).
- `smolos-ubuntu-v1.3.img`  — raw bootable disk image (16 MiB,
                              MBR-partitioned, SmolFS pre-seeded).
