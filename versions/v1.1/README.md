# SmolOS v1.1 — Ubuntu Edition

v1.1 is a **disk-layout cleanup release** on the Ubuntu line. v1.0
booted fine but the shipped image was honest about almost nothing —
64 MiB total, ~60 KiB of actual content, no partition table, the rest
just zero bytes. v1.1 fixes that. Same kernel features, same Ubuntu
chrome, same ~30 apps, but the image is now *plausible* on a Proxmox
host instead of looking like a malformed flat blob.

## Headline changes

1. **Disk image shrunk 4× — from 64 MiB to 16 MiB.** Real on-disk
   footprint is bootloader + kernel + SmolFS = ~9 MiB; v1.0 padded the
   rest to 64 MiB for "headroom". v1.1 keeps the same SmolFS layout
   (sectors 2048..18560) but trims the trailing zero pad. Releases now
   download in seconds and stop looking suspicious to your hypervisor.
   The minimum-spec storage figure in `specs.md` is also down: the
   image is what gets imported, not a host-disk reservation.

2. **MBR partition table written at sector 0.** v1.0 was unpartitioned
   — `fdisk -l` reported no partitions, `parted` warned about the
   missing label. v1.1 declares one `0xDA` "Non-FS data" partition
   covering sectors 2048..end (the SmolFS region). Tools recognise it.
   Boot path is unchanged: BIOS still reaches stage1 from the MBR boot
   code at offset 0; partition entries are advisory only.

3. **Proxmox-only positioning is now the documented stance.** v1.0
   required `virtio-net-pci` and the `if=ide` IDE disk path which
   limited it to QEMU/KVM in practice. v1.1 doesn't *add* hardware
   support — but `proxmox.md`, `specs.md`, and `BUILD.md` are now
   explicit that this is a Proxmox/QEMU image and not a "real
   hardware" target. No more chasing real-iron edge cases.

## What did NOT change vs v1.0

- Kernel features, syscall surface, app set, network stack, SmolFS
  format, palette, default `ubuntu` username — all identical.
- The on-disk SmolFS layout (sector positions, superblock, inode
  shape) is byte-compatible with v1.0. **A v1.0 disk mounts cleanly
  in v1.1 and vice versa.** The 16 MiB file is a strict prefix of the
  v1.0 64 MiB file.
- `make`, `make run`, `make run-img`, `make run-disk`, `make pihole`
  targets all work the same way.

## What changed compared to v1.0

| Area              | v1.0                           | v1.1                              |
| ----------------- | ------------------------------ | --------------------------------- |
| Image size        | 64 MiB (mostly zero pad)       | 16 MiB                            |
| Partition table   | none (raw bytes)               | DOS MBR, 1 partition (type 0xDA) |
| `fdisk -l` shows  | nothing useful                 | `smolos-ubuntu-v1.1.img1` at LBA 2048, 30720 sectors |
| `proxmox.md`      | "should work in QEMU/KVM"      | "Proxmox-only" stated explicitly  |
| Kernel binary     | identical                      | identical (no kernel code changes)|

## On-disk compat

Strict superset. v1.1's 16 MiB image is the first 16 MiB of v1.0's 64
MiB image plus an MBR partition entry written into MBR bytes 446..461.
The partition entry sits in what was zero-padding; v1.0's stage1 boot
code never read it. So:

- A v1.0 image can be safely truncated to 16 MiB and an MBR partition
  added — that's all v1.1 does.
- A v1.1 boot of a v1.0 disk works because SmolFS sectors didn't move.
- A v1.0 boot of a v1.1 disk works for the same reason; v1.0's boot
  loader never inspected the partition table.

## What does NOT yet work

Same caveats as v1.0:

- BIOS-only (no UEFI / OVMF).
- Single CPU core.
- Requires `virtio-net-pci` for networking — Proxmox/QEMU only path.
- ATA PIO blocks the WM task during disk I/O.
- No TCP — ICMP and UDP only.

## Files in this folder

- `README.md`   — this file.
- `BUILD.md`    — build instructions, toolchain install, exact `make`
                  invocation. Self-contained.
- `proxmox.md`  — full Proxmox VM spec.
- `specs.md`    — minimum + recommended VM specs.
- `changes.md`  — itemised change list vs v1.0.
- `Makefile`    — frozen build pipeline copy.
- `src/`        — full kernel + boot source snapshot.
- `smolos-ubuntu-v1.1.iso`  — BIOS-bootable El-Torito ISO.
- `smolos-ubuntu-v1.1.img`  — raw bootable disk image (16 MiB, MBR-partitioned).
