# SmolOS v1.1 — building from source

This folder is a hermetic snapshot. Using only the files in this
folder you can reproduce `smolos-ubuntu-v1.1.iso` and
`smolos-ubuntu-v1.1.img` from the source tree under `src/` plus the
frozen `Makefile`.

## 1. Toolchain

On a Debian / Ubuntu host:

```bash
sudo apt update
sudo apt install -y nasm xorriso qemu-system-x86 build-essential python3
```

That's it. SmolOS deliberately doesn't link libc, so the host's
`gcc`, `ld`, and `objcopy` are fine — no `x86_64-elf-*` cross
compiler required. Python 3 is now needed because the Makefile uses
a tiny helper (`scripts/write_mbr_part.py`) to stamp the MBR
partition entry into the image after the bootloader and kernel are
laid down.

## 2. Build

From this folder (so the relative `src/` and frozen `Makefile`
resolve correctly):

```bash
make CC=gcc LD=ld OBJCOPY=objcopy
```

Expected output ends with `xorriso ... ISO image produced: ...` and
populates `build/`:

| File                         | Size (approx) | What it is                                      |
| ---------------------------- | ------------- | ----------------------------------------------- |
| `build/boot.bin`             | 512 B         | MBR / stage1 (now also carries a partition table) |
| `build/stage2.bin`           | 32 KiB        | Stage 2 loader (padded by NASM)                 |
| `build/kernel.bin`           | ~160 KiB      | Flat 64-bit kernel binary (Ubuntu flavour)      |
| `build/smolos-ubuntu.img`    | **16 MiB**    | Raw bootable disk image with DOS partition table |
| `build/smolos-ubuntu.iso`    | ~16 MiB       | El Torito BIOS-bootable CD image                |

Verify the partition table is in place:

```bash
sfdisk -d build/smolos-ubuntu.img
# expect: build/smolos-ubuntu.img1 : start=2048, size=30720, type=da
```

The shipped `smolos-ubuntu-v1.1.iso` and `smolos-ubuntu-v1.1.img` in
this folder are bit-for-bit reproducible from a clean tree at this
commit.

## 3. Run in QEMU / Proxmox

```bash
make run        # boots smolos-ubuntu.img as IDE HDD (the supported path)
make run-img    # same as `make run`
make run-cd     # boots the smolos-ubuntu.iso as a CD (currently broken — see below)
make run-disk   # boots ISO + attaches .img as a writeable IDE disk so
                # SmolFS files persist across reboots within the VM
```

`make run` boots in a QEMU window with 1024 MiB of RAM, virtio-net,
and the IDE disk path. SmolFS state persists across reboots of the
same `smolos-ubuntu-v1.1.img` file.

**This is a Proxmox/QEMU-only image.** The kernel pulls in
`virtio-net-pci` and the stage1 bootloader expects the IDE-style
512-byte sector geometry that QEMU's `if=ide` drive emulates. There
is no real-hardware path; if you want to try it on bare metal, use
v0.x (no networking) at your own risk.

**Why `make run` uses the .img and not the .iso**: under
QEMU/SeaBIOS's no-emulation El Torito CD path the BIOS exposes the
boot drive with 2048-byte sectors and our boot file lives at CD-LBA
34, not LBA 0. Stage1 can't reliably re-read stage2/kernel from that
layout, so CD boot lands in BIOS-area garbage. The IDE path uses
512-byte sectors and matches the on-disk layout exactly.

## 4. Common errors

- `nasm: not found` — install `nasm`. SmolOS won't build without it.
- `python3: not found` — install `python3`. Required for the MBR
  partition-table stamp step in the Makefile.
- `qemu-system-x86_64: Could not find ROMFS` — apt install
  `qemu-system-x86`, not just `qemu`. Some distros split it.
- `kheap_init: PMM exhausted before kheap fill` panic — you booted
  with less than 1 GiB of RAM. Bump `-m` to 1024 (or higher).
- Boot hangs at "loading kernel..." — the disk image got corrupted
  mid-write. `make clean && make` to rebuild.

## 5. What's in this snapshot

```
versions/v1.1/
├── BUILD.md       (this file)
├── Makefile       (frozen, identical to top-level at v1.1 commit)
├── README.md      (release headline + change overview)
├── changes.md     (per-file change list vs v1.0)
├── proxmox.md     (Proxmox VM config, copy-paste)
├── specs.md       (minimum + recommended hardware/VM specs)
├── smolos-ubuntu-v1.1.img     (the shipped raw disk image, 16 MiB)
├── smolos-ubuntu-v1.1.iso     (the shipped El-Torito ISO)
└── src/
    ├── boot/      (boot.asm + stage2.asm)
    └── kernel/    (kernel + drivers + apps)
```

## 6. Verifying the build

```bash
# Produces a file identical to the shipped one.
make CC=gcc LD=ld OBJCOPY=objcopy
sha256sum build/smolos-ubuntu.iso versions/v1.1/smolos-ubuntu-v1.1.iso
# (Will diverge if you change anything under src/ or Makefile.)
```
