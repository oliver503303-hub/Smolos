# SmolOS v1.0 — building from source

This folder is a hermetic snapshot. With nothing else from the parent
repo, you can reproduce `smolos-ubuntu-v1.0.iso` and `smolos-ubuntu-v1.0.img` from the source
tree under `src/` plus the frozen `Makefile` here.

## 1. Toolchain

On a Debian / Ubuntu host:

```bash
sudo apt update
sudo apt install -y nasm xorriso qemu-system-x86 build-essential
```

That's it. SmolOS deliberately doesn't link libc, so the host's
`gcc`, `ld`, and `objcopy` are fine — no `x86_64-elf-*` cross
compiler required. (The default Makefile *does* prefer one if it's
installed; the override below picks up the host tools.)

## 2. Build

From this folder (so the relative `src/` and frozen `Makefile`
resolve correctly):

```bash
make CC=gcc LD=ld OBJCOPY=objcopy
```

Expected output ends with `xorriso ... ISO image produced: ...` and
populates `build/`:

| File                  | Size (approx) | What it is                       |
| --------------------- | ------------- | -------------------------------- |
| `build/boot.bin`      | 512 B         | MBR / stage1                     |
| `build/stage2.bin`    | 32 KiB        | Stage 2 loader (padded by NASM)  |
| `build/kernel.bin`    | ~160 KiB      | Flat 64-bit kernel binary        |
| `build/smolos-ubuntu.img`    | 64 MiB        | Raw bootable disk image          |
| `build/smolos-ubuntu.iso`    | ~64 MiB       | El Torito BIOS-bootable CD image |

The shipped `smolos-ubuntu-v1.0.iso` and `smolos-ubuntu-v1.0.img` in this folder are bit-for-
bit reproducible from a clean tree at this commit.

## 3. Run in QEMU

```bash
make run        # boots smolos-ubuntu.img as IDE HDD (the supported path)
make run-img    # same as `make run`
make run-cd     # boots the smolos-ubuntu.iso as a CD (currently broken — see below)
make run-disk   # boots ISO + attaches .img as a writeable IDE disk so
                # SmolFS files persist across reboots within the VM
```

`make run` boots in a QEMU window with 1024 MiB of RAM, virtio-net,
and the IDE disk path. SmolFS state persists across reboots of the
same `smolos-ubuntu-v1.0.img` file.

**Why `make run` uses the .img and not the .iso**: under QEMU/SeaBIOS's
no-emulation El Torito CD path the BIOS exposes the boot drive with
2048-byte sectors and our boot file lives at CD-LBA 34, not LBA 0.
Stage1 can't reliably re-read stage2/kernel from that layout, so CD
boot lands in BIOS-area garbage. The IDE path uses 512-byte sectors
and matches the on-disk layout exactly.

## 4. Common errors

- `nasm: not found` — install `nasm`. SmolOS won't build without it.
- `qemu-system-x86_64: Could not find ROMFS` — apt install
  `qemu-system-x86`, not just `qemu`. Some distros split it.
- `kheap_init: PMM exhausted before kheap fill` panic — you booted
  with less than 1 GiB of RAM. Bump `-m` to 1024 (or higher) or run
  v0.4 instead.
- `vmm_map: PMM exhausted (PDPT)` panic — you've spawned enough user
  tasks that the page-table allocator has run out of frames. v1.0
  has 1 GiB of PMM so this realistically only happens if you've leaked
  page tables, which is the bug we're trying to surface.
- Boot hangs at "loading kernel..." — the disk image got corrupted
  mid-write. `make clean && make` to rebuild.
- Boot reaches `[boot] fb=0xf000ff53...` with garbage values — you
  built from a v0.x source tree. v1.0's `entry.asm` fix is required;
  the bug surfaces consistently with v1.0's larger BSS.

## 5. What's in this snapshot

```
versions/v1.0/
├── BUILD.md       (this file)
├── Makefile       (frozen, identical to top-level at v1.0 commit)
├── README.md      (release headline + change overview)
├── changes.md     (per-file change list vs v0.4)
├── proxmox.md     (Proxmox VM config, copy-paste)
├── specs.md       (minimum + recommended hardware/VM specs)
├── smolos-ubuntu-v1.0.img     (the shipped raw disk image)
├── smolos-ubuntu-v1.0.iso     (the shipped El-Torito ISO)
└── src/
    ├── boot/      (boot.asm + stage2.asm)
    └── kernel/    (74 source files: kernel + drivers + apps)
```

## 6. Verifying the build

```bash
# Produces a file identical to the shipped one.
make CC=gcc LD=ld OBJCOPY=objcopy
sha256sum build/smolos-ubuntu.iso versions/v1.0/smolos-ubuntu-v1.0.iso
# (Will diverge if you change anything under src/ or Makefile.)
```
