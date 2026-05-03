# SmolOS v1.1 — changes vs v1.0

A small, focused release. **No kernel, app, or driver behaviour
changed.** The visible system is byte-identical to v1.0 once
running. v1.1 is purely about how the image looks on disk.

## 1. Disk image: 64 MiB → 16 MiB

v1.0 padded its `.img` out to 64 MiB even though the live region
(bootloader + kernel + SmolFS metadata + SmolFS data area) only
extended to sector 18560 = 9.06 MiB. The remaining ~55 MiB was
literally zero bytes.

v1.1 sets `IMG_SECTORS := 32768` (16 MiB) in the Makefile. The
SmolFS layout is unchanged — superblock at LBA 2048, inodes
2049..2176, data 2177..18560 — so v1.0 disks mount cleanly on v1.1
and vice versa. Existing files are preserved.

The image still has comfortable headroom: SmolFS uses sectors up to
18560, so the 32768-sector image leaves ~14 200 sectors of free
space tail (~7 MiB). That headroom is reserved for v1.x SmolFS
growth without another image-size change.

## 2. MBR partition table

v1.0's `boot.bin` left bytes 446..509 of the MBR as zero pad.
`fdisk -l smolos-ubuntu-v1.0.img` reported "no partition table" and
`parted` printed warnings. The kernel is loaded by absolute LBA via
the bootstrap, never by partition.

v1.1 stamps a single DOS partition entry into bytes 446..461 of
the MBR after the boot/kernel sectors are written. The entry is:

```
status      = 0x00          # not bootable; BIOS uses MBR boot code
chs_start   = 0x00 02 00    # cyl 0 / head 0 / sec 1 (LBA-pinned)
type        = 0xDA          # "Non-FS data" — SmolFS isn't FAT/ext/etc.
chs_end     = 0xFE FF FF    # universal LBA-only sentinel
lba_start   = 2048          # SmolFS superblock
sector_count= 30720         # to end of 16 MiB image
```

`sfdisk -d smolos-ubuntu-v1.1.img` now reports:

```
build/smolos-ubuntu-v1.1.img1 : start=2048, size=30720, type=da
```

The boot path is unchanged. BIOS reaches stage1 via the boot code
at MBR offset 0; the partition table is advisory only.

## 3. Build-time additions

- `scripts/write_mbr_part.py` — 30-line helper that opens the image
  at offset 0x1BE and writes 16 bytes of partition entry + 48 bytes
  of zero pad. Called once per `$(IMG)` rule, after stage1 / stage2 /
  kernel.bin are dd'd into place.
- Makefile gained `IMG_SECTORS`, `PART1_LBA`, `PART1_LEN` variables
  to keep the partition entry in lock-step with the actual image
  size.

## 4. Documentation

- `proxmox.md` and `specs.md` are now explicit that this is a
  Proxmox/QEMU-only target. v1.0's docs hinted at "real hardware
  caveats"; v1.1 simply removes the pretence.
- `BUILD.md` lists `python3` as a build-time prerequisite.

## What does NOT change

- `src/kernel/*.c` and `src/boot/*.asm` are byte-for-byte identical
  to v1.0 (the source snapshot in this folder is included so the
  release is self-contained, not because the source moved).
- Kernel binary is the same size (~160 KiB) and the same SHA — only
  the disk image around it is different.
- Pi-hole flavour is on its own line; see `versions/pihole-v1.1/`
  for the matching DNS-sinkhole release.

## On-disk compatibility

| Direction          | Works?                                      |
| ------------------ | ------------------------------------------- |
| v1.0 → v1.1 disk   | yes (truncated to 16 MiB, MBR added)        |
| v1.1 → v1.0 disk   | yes (zero-padded back to 64 MiB)            |
| Boot v1.0 binary on v1.1 disk | yes — MBR partition table is ignored by the bootloader |
| Boot v1.1 binary on v1.0 disk | yes — extra zero pad past sector 18560 is irrelevant |

The "v1.0 image is a strict superset of v1.1" property only matters
if you hold both files; the running OS sees no difference.

## Known issues remaining

Same as v1.0:

- BIOS-only.
- Single CPU.
- No TCP.
- ATA PIO blocks the WM task during disk I/O.
- Requires `virtio-net-pci`.
