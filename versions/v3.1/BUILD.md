# SmolOS v3.1 — building from source

This folder is a hermetic snapshot. Using only the files in this
folder you can reproduce `smolos-xp-v3.1.iso` and `smolos-xp-v3.1.img`
from the source tree under `src/` plus the frozen `Makefile`,
`include/`, `scripts/`, `tools/`, `iso_root/` and `assets/`.

## 1. Toolchain

On a Debian / Ubuntu host:

```bash
sudo apt update
sudo apt install -y nasm xorriso qemu-system-x86 build-essential python3
```

SmolOS deliberately doesn't link libc, so the host's `gcc`, `ld`,
`objcopy`, and `nm` are fine — no `x86_64-elf-*` cross compiler
required. Pillow (`pip install pillow`) is only needed if you want to
*regenerate* the wallpaper/icon C files; the generated files are part
of the snapshot.

## 2. Build

From this folder (so the relative `src/`, `include/`, `iso_root/`,
and frozen `Makefile` resolve correctly):

```bash
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm
```

This is the default (desktop) flavour — the Makefile's `FLAVOUR` is
`xp`. `make desktop` does a clean build of the same thing.

Expected output ends with `xorriso ... ISO image produced: ...` and
populates `build/`:

| File                          | Size (approx) | What it is                                      |
| ----------------------------- | ------------- | ----------------------------------------------- |
| `build/boot.bin`              | 512 B         | MBR / stage1                                    |
| `build/stage2.bin`            | 32 KiB        | Stage 2 loader                                  |
| `build/kernel.bin`            | ~320 KiB      | Flat 64-bit kernel binary (desktop, v3.1)       |
| `build/VERSION.TXT`           | ~50 B         | Generated from `include/smolos/version.h`       |
| `build/smolos-3.1-xp.img`     | **16 MiB**    | Raw bootable disk image, SmolFS pre-seeded      |
| `build/smolos-3.1-xp.iso`     | ~17 MiB       | El Torito BIOS-bootable CD                      |
| `build/smolos.iso` / `.img`   |               | Canonical-name copies                           |

The build prints one harmless `RWX LOAD segment` warning from `ld`
(documented in `versions/AGENTS.md`). Anything else is a regression.

Verify the partition table and pre-seeded filesystem:

```bash
sfdisk -d build/smolos-3.1-xp.img       # expect start=2048, size=30720, type=da
python3 tools/fsck.smolfs build/smolos-3.1-xp.img   # expect: clean, 7/128 inodes
strings build/kernel.bin | grep -c 'v3.1'           # >= 1
strings build/kernel.bin | grep -ci sinkhole        # 0 — no Pi-hole code linked
```

## 3. Regenerating the artwork (optional)

```bash
pip install pillow
python3 tools/gen_wallpaper.py   # assets/wallpaper-src-rolling-hills.jpg -> src/kernel/asset_wallpaper.c
python3 tools/gen_icons.py       # procedural icons -> src/kernel/asset_icons.c
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm
```

## 4. Run in QEMU

```bash
make run          # boots build/smolos-3.1-xp.img as an IDE disk with virtio-net
```

or by hand:

```bash
qemu-system-x86_64 -drive format=raw,file=build/smolos-3.1-xp.img,if=ide \
    -m 1024 -vga std -nic user,model=virtio-net-pci -serial stdio -rtc base=localtime
```

Press Enter on the Welcome screen. Any password is accepted.

## 5. Pi-hole flavour from the same tree

```bash
make BUILD=build-pihole PIHOLE=1 CC=gcc LD=ld OBJCOPY=objcopy NM=nm
```

builds `build-pihole/smolos-3.0-pihole.{iso,img}` (547 KiB kernel —
the asset files are excluded from that flavour so it stays inside the
load window). It is *not* part of this release folder.
