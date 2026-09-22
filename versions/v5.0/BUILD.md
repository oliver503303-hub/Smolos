# SmolOS v5.0 — building from source

This folder is a hermetic snapshot. Using only the files in this
folder you can reproduce `smolos-xp-v5.0.iso` and `smolos-xp-v5.0.img`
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
| `build/kernel.bin`            | ~352 KiB      | Flat 64-bit kernel binary (desktop, v5.0)       |
| `build/kernel.bin`            | ~316 KiB      | (the apps left the kernel in v5.0)              |
| `build/apps.pak`              | ~575 KiB      | 22 user programs (tools/mkpak.py)               |
| `build/setup.img`             | ~930 KiB      | stage1 + stage2 + kernel + app pack: the ISO's El Torito boot image |
| `build/VERSION.TXT`           | ~50 B         | Generated from `include/smolos/version.h`       |
| `build/smolos-5.0-xp.img`     | **16 MiB**    | Raw bootable disk image, FAT32 volume pre-seeded (tools/mkfs_fat32.py)      |
| `build/smolos-5.0-xp.iso`     | ~0.8 MiB      | Installer CD (El Torito, `-boot-info-table`)    |
| `build/smolos.iso` / `.img`   |               | Canonical-name copies                           |

The build prints one harmless `RWX LOAD segment` warning from `ld`
(documented in `versions/AGENTS.md`). Anything else is a regression.

Verify the partition table and pre-seeded filesystem:

```bash
sfdisk -d build/smolos-5.0-xp.img       # expect start=2048, size=30720, type=da
cmp -n 32768 <(dd if=build/smolos-5.0-xp.img bs=512 skip=4 count=64 2>/dev/null) build/stage2.bin   # stage2 at byte 2048
cmp -n 36 <(dd if=build/smolos-5.0-xp.img bs=512 skip=68 count=1 2>/dev/null) build/kernel.bin     # kernel at byte 34816
python3 tools/fsck.smolfs build/smolos-5.0-xp.img   # expect: clean, 7/128 inodes
strings build/kernel.bin | grep -c 'v5.0'           # >= 1
strings build/kernel.bin | grep -ci sinkhole        # 0 — no Pi-hole code linked
```

## 2b. User programs and the app pack

`make` also builds `user/apps/*.c` against `user/lib` (linker script
`user/user.ld`, load address 1 GiB), strips them, and packs them into
`build/apps.pak` with `tools/mkpak.py`. Unstripped copies are kept as
`build/user/<name>.elf.dbg` for `nm`/`objdump`. To add a program: drop
`user/apps/foo.c` with a `void foo_launch(void)` that calls `wm_create`,
add `foo` to `USER_APPS` in the Makefile, and register `{"Foo", colour,
0, "foo"}` in `src/kernel/apps.c`.

```bash
make apps                                # just the programs + pack
readelf -l build/user/notepad.elf        # PT_LOAD at 0x40000000
python3 - <<'PY'
import struct; d=open('build/smolos-5.0-xp.img','rb').read(512)
print('pack at byte', struct.unpack('<II', d[438:446]))   # (9503232, size)
PY
```

## 3. Regenerating the artwork (optional)

```bash
pip install pillow
python3 tools/gen_wallpaper.py   # assets/wallpaper-src-rolling-hills.jpg -> src/kernel/asset_wallpaper.c
python3 tools/gen_icons.py       # procedural icons -> src/kernel/asset_icons.c
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm
```

## 4. Run in QEMU

Install from the CD onto a blank disk, then boot the result:

```bash
make run-cd          # ISO + blank build/install-target.img; Setup: ENTER, A, ENTER
make run-installed   # boots build/install-target.img (first start: account screen)
```

Headless, scripted (what the release was verified with; needs Pillow):

```bash
dd if=/dev/zero of=/tmp/disk.img bs=1M count=32
python3 tools/qemu_drive.py /tmp/disk.img /tmp/p1 tools/qemu_install.txt --cdrom build/smolos.iso --boot d
python3 tools/qemu_drive.py /tmp/disk.img /tmp/p2 tools/qemu_firstboot.txt
python3 tools/qemu_drive.py /tmp/disk.img /tmp/p3 tools/qemu_login.txt
python3 tools/qemu_drive.py build/smolos.img /tmp/p4 tools/qemu_proc.txt   # processes + Crash Test
cmp <(dd if=/tmp/disk.img bs=512 skip=4 count=64 2>/dev/null) build/stage2.bin      # identical
cmp <(dd if=/tmp/disk.img bs=512 count=1 2>/dev/null | head -c 446) <(head -c 446 build/boot.bin)
```

Or run the pre-installed image directly:

```bash
make run          # boots build/smolos-5.0-xp.img as an IDE disk with virtio-net
```

or by hand:

```bash
qemu-system-x86_64 -drive format=raw,file=build/smolos-5.0-xp.img,if=ide \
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
