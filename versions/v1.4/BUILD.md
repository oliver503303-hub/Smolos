# SmolOS v1.4 — building from source

This folder is a hermetic snapshot. Using only the files in this
folder you can reproduce `smolos-ubuntu-v1.4.iso` and
`smolos-ubuntu-v1.4.img` from the source tree under `src/` plus the
frozen `Makefile`, `include/`, `scripts/`, `tools/`, and `iso_root/`.

The build process is identical to v1.3's. The Desktop binary differs
from v1.3's only in the version-string constants and the text-mode
shell's welcome banner string; consult `changes.md` for the diff.

## 1. Toolchain

On a Debian / Ubuntu host:

```bash
sudo apt update
sudo apt install -y nasm xorriso qemu-system-x86 build-essential python3
```

That's it. SmolOS deliberately doesn't link libc, so the host's
`gcc`, `ld`, `objcopy`, and `nm` are fine — no `x86_64-elf-*` cross
compiler required. Python 3 is needed by the Makefile to:

- stamp the MBR partition entry into the image (`scripts/write_mbr_part.py`),
- pre-seed the SmolFS region (`tools/mkfs.smolfs`).

## 2. Build

From this folder (so the relative `src/`, `include/`, `iso_root/`,
and frozen `Makefile` resolve correctly):

```bash
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm
```

Expected output ends with `xorriso ... ISO image produced: ...` and
populates `build/`:

| File                            | Size (approx) | What it is                                      |
| ------------------------------- | ------------- | ----------------------------------------------- |
| `build/boot.bin`                | 512 B         | MBR / stage1                                    |
| `build/stage2.bin`              | 32 KiB        | Stage 2 loader                                  |
| `build/kernel.bin`              | ~180 KiB      | Flat 64-bit kernel binary (Desktop, v1.4)       |
| `build/VERSION.TXT`             | ~50 B         | Generated from `include/smolos/version.h`       |
| `build/smolos-1.4-ubuntu.img`   | **16 MiB**    | Raw bootable disk image, SmolFS pre-seeded      |
| `build/smolos-1.4-ubuntu.iso`   | ~17 MiB       | El Torito BIOS-bootable CD (ramfs at runtime)   |
| `build/smolos.iso`              | ~17 MiB       | Canonical-name copy of the ISO                  |
| `build/smolos.img`              | 16 MiB        | Canonical-name copy of the IMG                  |

Verify the partition table:

```bash
sfdisk -d build/smolos-1.4-ubuntu.img
# expect: ... start=2048, size=30720, type=da
```

Verify the SmolFS pre-seeding:

```bash
python3 tools/fsck.smolfs build/smolos-1.4-ubuntu.img
# expect: superblock: ... fsck.smolfs: clean
#         used: 7/128 inodes, 22/16384 data blocks
```

Verify the version stamp:

```bash
strings build/kernel.bin | grep -E 'v1\.4'
# expect: at least the SmolOS Desktop Edition v1.4 banner string
strings build/kernel.bin | grep -E 'v1\.3'
# expect: empty (no leftover hardcoded v1.3 in the binary)
```

## 3. Run in QEMU / Proxmox

```bash
make run        # boots smolos-1.4-ubuntu.img as IDE HDD
make run-img    # same as `make run`
make run-cd     # boots the .iso as a CD
make run-disk   # boots ISO + attaches .img as a writable IDE disk
```

`make run` boots in a QEMU window with 1024 MiB of RAM, virtio-net,
and the IDE disk path. New v1.4 boot lines (vs v1.3) on the serial
console are minimal — just the version constant in the banner:

- `=== SmolOS Desktop Edition v1.4 booting (build <date>) ===`

Everything else (E820 walk, fb info, pmm, fs mount, watchdog
heartbeat) prints exactly as in v1.3.

To force the text-mode fallback:

```bash
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-1.4-ubuntu.img,if=ide \
    -m 1024 -serial stdio -vga none -display none -nographic
```

The recovery shell now greets you with `Type 'help' for commands.
This is the v1.4 text-mode fallback.` (was `v1.3` in v1.3, hardcoded;
now generated from the macro).

## 4. Common errors

- `nasm: not found` — install `nasm`.
- `python3: not found` — install `python3`.
- `qemu-system-x86_64: Could not find ROMFS` — apt install
  `qemu-system-x86`, not just `qemu`.
- `kheap_init: PMM cannot satisfy 1 MiB primary heap` — boot with
  `-m 1024` or higher.

## 5. What's in this snapshot

```
versions/v1.4/
├── BUILD.md                         (this file)
├── Makefile                         (frozen, identical to v1.3)
├── README.md                        (release headline + change overview)
├── changes.md                       (per-priority change list vs v1.3)
├── proxmox.md                       (Proxmox VM config, copy-paste)
├── specs.md                         (minimum + recommended hardware/VM specs)
├── include/
│   └── smolos/
│       └── version.h                (now stamps 1.4)
├── iso_root/
│   ├── BOOT.TXT                     (recovery section bumped to v1.4)
│   ├── CHANGELOG.TXT
│   ├── LICENSE.TXT
│   └── README.TXT
├── scripts/                         (frozen helper scripts: write_mbr_part.py)
├── src/
│   ├── boot/                        (boot.asm + stage2.asm — identical to v1.3)
│   └── kernel/                      (kernel.c offline-mode block is pihole-only;
│                                     tshell.c banner now uses the version macro)
└── tools/
    ├── mkfs.smolfs
    └── fsck.smolfs
```

## 6. Verifying the build

```bash
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm
sha256sum build/smolos-1.4-ubuntu.iso versions/v1.4/smolos-ubuntu-v1.4.iso
# The shipped binary in versions/v1.4/ was produced from this exact
# snapshot. The build-date stamp inside VERSION.TXT will differ if
# you rebuild on a different day; the kernel.bin itself is
# reproducible.
```
