# SmolOS v2.1 — building from source

This folder is a hermetic snapshot. Using only the files in this
folder you can reproduce `smolos-ubuntu-v2.1.iso` and
`smolos-ubuntu-v2.1.img` from the source tree under `src/` plus the
frozen `Makefile`, `include/`, `scripts/`, `tools/`, and `iso_root/`.

The build process is identical to v1.4's. The Desktop binary differs
from v1.4's only in:

- `src/kernel/printf.c` — new `case 'p':` in `ksnprintf`.
- `src/kernel/shell.c` — new `cmd_mv()` plus the parser + help-line
  wiring.
- `include/smolos/version.h` — `2.0` → `2.1`.

## 1. Toolchain

On a Debian / Ubuntu host:

```bash
sudo apt update
sudo apt install -y nasm xorriso qemu-system-x86 build-essential python3
```

That's it. SmolOS deliberately doesn't link libc, so the host's
`gcc`, `ld`, `objcopy`, and `nm` are fine — no `x86_64-elf-*` cross
compiler required.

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
| `build/kernel.bin`              | ~180 KiB      | Flat 64-bit kernel binary (Desktop, v2.1)       |
| `build/VERSION.TXT`             | ~50 B         | Generated from `include/smolos/version.h`       |
| `build/smolos-2.1-ubuntu.img`   | **16 MiB**    | Raw bootable disk image, SmolFS pre-seeded      |
| `build/smolos-2.1-ubuntu.iso`   | ~17 MiB       | El Torito BIOS-bootable CD                      |
| `build/smolos.iso`              | ~17 MiB       | Canonical-name copy of the ISO                  |
| `build/smolos.img`              | 16 MiB        | Canonical-name copy of the IMG                  |

The build prints one harmless `RWX LOAD segment` warning from `ld`
(documented in `versions/AGENTS.md`) and one `'logo' defined but not
used` warning from `kernel.c`. Both predate v2.1.

Verify the partition table:

```bash
sfdisk -d build/smolos-2.1-ubuntu.img
# expect: ... start=2048, size=30720, type=da
```

Verify the SmolFS pre-seeding:

```bash
python3 tools/fsck.smolfs build/smolos-2.1-ubuntu.img
# expect: superblock: ... fsck.smolfs: clean
#         used: 7/128 inodes, 22/16384 data blocks
```

Verify the version stamp:

```bash
strings build/kernel.bin | grep -E 'v?2\.1'
# expect: at least the SmolOS Desktop Edition v2.1 banner string
strings build/kernel.bin | grep -F '%p'
# expect: empty — confirms the panic dump no longer ships literal %p
```

## 3. Run in QEMU / Proxmox

```bash
make run        # boots smolos-2.1-ubuntu.img as IDE HDD
make run-img    # same as `make run`
make run-cd     # boots the .iso as a CD
make run-disk   # boots ISO + attaches .img as a writable IDE disk
```

`make run` boots in a QEMU window with 1024 MiB of RAM, virtio-net,
and the IDE disk path. New v2.1 boot lines (vs v1.4) on the serial
console are minimal — just the version constant in the banner:

- `=== SmolOS Desktop Edition v2.1 booting (build <date>) ===`

Smoke test the new `mv` command from the in-window terminal:

```
smolos$ touch a.txt
smolos$ mv a.txt b.txt
smolos$ ls
total 8     (or whatever was already there + b.txt)
      0  b.txt
      ...
smolos$ mv b.txt b.txt   # no-op
smolos$ mv missing here  # "mv: source not found"
```

Smoke test the panic-dump fix from the same shell:

```
smolos$ panic
*** KERNEL PANIC ***  requested by user
at src/kernel/shell.c:467
RAX=0x0000...  RBX=0x0000...  RCX=0x0000...
...
```

The `RAX=0x...` lines now show real values. In v1.4 they showed
literal `RAX=%p  RBX=%p  RCX=%p`.

## 4. Common errors

- `nasm: not found` — install `nasm`.
- `python3: not found` — install `python3`.
- `qemu-system-x86_64: Could not find ROMFS` — apt install
  `qemu-system-x86`, not just `qemu`.
- `kheap_init: PMM cannot satisfy 1 MiB primary heap` — boot with
  `-m 1024` or higher.

## 5. What's in this snapshot

```
versions/v2.1/
├── BUILD.md                         (this file)
├── Makefile                         (frozen)
├── README.md                        (release headline + change overview)
├── changes.md                       (per-priority change list vs v1.4)
├── proxmox.md                       (Proxmox VM config, copy-paste)
├── specs.md                         (minimum + recommended hardware/VM specs)
├── include/
│   └── smolos/
│       └── version.h                (now stamps 2.1)
├── iso_root/
│   ├── BOOT.TXT                     (unchanged from v1.4)
│   ├── CHANGELOG.TXT
│   ├── LICENSE.TXT
│   └── README.TXT
├── scripts/                         (frozen helper scripts)
├── src/
│   ├── boot/                        (boot.asm + stage2.asm — identical to v1.4)
│   └── kernel/                      (printf.c + shell.c are the only files
│                                     that differ from the v1.4 snapshot)
└── tools/
    ├── mkfs.smolfs
    └── fsck.smolfs
```

## 6. Verifying the build

```bash
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm
sha256sum build/smolos-2.1-ubuntu.img versions/v2.1/smolos-ubuntu-v2.1.img
```

The build-date stamp inside `VERSION.TXT` will differ if you rebuild
on a different day; the kernel.bin itself is reproducible up to that
embedded timestamp.
