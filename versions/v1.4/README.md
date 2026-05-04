# SmolOS v1.4 — Desktop Edition

Fifth release on the **Ubuntu line** (`v1.MINOR`). v1.4 is a focused
boot-robustness release: the Pi-hole edition no longer panics when
no virtio-net device is attached, and the version macros (single
source of truth, introduced in v1.3) are propagated through the last
holdouts. The Desktop edition behaviour is functionally unchanged
from v1.3 — it already booted offline gracefully — but ships the
version bump for symmetry across the unified kernel tree.

## Headline changes vs v1.3

1. **No-NIC boot is no longer fatal.** The Pi-hole edition used to
   `panic("pihole: no NIC detected — install virtio-net-pci")` at
   boot if `net_present()` was false, which made an attachment-
   missing misconfiguration look like a kernel bug. As of v1.4 a
   missing NIC logs

   ```
   [boot] warning: no NIC detected — pihole running offline
   (install virtio-net-pci for DNS service)
   ```

   and the system continues. `pihole_main_task` and `piwd` still
   spawn; the status panel renders `Status: no NIC` via
   `net_status_str()`; `net_proto_tick()` and `net_poll()` early-
   return when offline; the watchdog runs normally on the heartbeat
   counter. Attach virtio-net and reboot to restore DNS service.

   The Desktop edition was already graceful here (`if (net_present()
   && !task_spawn_kernel("net", net_task, 0)) …`), so its boot path
   is unchanged. The change is in the shared kernel tree under
   `#ifdef PIHOLE_BUILD`, so both editions build from the same
   source.

2. **Version macro propagation.** Two stragglers in v1.3 still
   carried hardcoded `"v1.3"` strings: the text-mode recovery shell
   banner (`tshell.c`) and the BOOT.TXT recovery doc. Both now use
   `SMOLOS_VERSION_TAG` / the live release number, satisfying the
   `version.h` rule that "There must be no other "1.4" / "v1.4"
   hardcoded anywhere in the tree."

## What did NOT change vs v1.3

- Disk geometry — superblock at LBA 2048, 128 inodes, 16384 data
  blocks, MBR partition entry at 446..461. **v1.3 disks mount in v1.4
  and vice versa.** No on-disk format change.
- Boot path — stage1 / stage2 byte-for-byte identical, BIOS E820
  walk, VESA → VGA-text fallback, panic register dump,
  Ctrl+Alt+Del.
- Default username `ubuntu` for the GUI login; `user` for the text-
  mode recovery shell.
- Aubergine + orange chrome, app set, syscall surface, scheduler,
  virtio-net driver, ATA driver.
- Build entry points — `make`, `make run`, `make run-img`,
  `make run-disk`, `make pihole`, `make smolfs-format`.

## On-disk compat

Strict superset of v1.3:

- A v1.3 image mounts under v1.4 cleanly. SmolFS layout is
  identical.
- A v1.4 image mounts under v1.3 cleanly for the same reason.
- A v1.2 image still mounts under v1.4 (the format chain
  v1.2 → v1.3 → v1.4 is bit-compatible).

## What does NOT yet work

- BIOS-only (no UEFI / OVMF).
- Single CPU core (8259 PIC + PIT, no LAPIC).
- ATA PIO still synchronous; v1.2's wall-clock timeout still applies.
- No TCP. ICMP + UDP only.
- SMAP detected but not enforced.
- Real hardware unsupported (Proxmox / QEMU only).

## Files in this folder

- `README.md`   — this file.
- `BUILD.md`    — toolchain install + exact `make` invocation.
- `proxmox.md`  — full Proxmox VM spec (BIOS / CPU / RAM / disk / NIC).
- `specs.md`    — minimum + recommended VM specs.
- `changes.md`  — itemised differences vs v1.3.
- `Makefile`    — frozen build pipeline copy.
- `include/`    — `smolos/version.h` (now reads `1.4`).
- `iso_root/`   — README/BOOT/LICENSE/CHANGELOG that go into the ISO root.
- `scripts/`    — frozen helper scripts (MBR partition stamp).
- `src/`        — full kernel + boot source snapshot.
- `tools/`      — `mkfs.smolfs`, `fsck.smolfs`.
- `smolos-ubuntu-v1.4.iso`  — BIOS-bootable El-Torito ISO (demo CD,
                              ramfs at runtime).
- `smolos-ubuntu-v1.4.img`  — raw bootable disk image (16 MiB,
                              MBR-partitioned, SmolFS pre-seeded).
