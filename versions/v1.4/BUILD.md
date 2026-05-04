# SmolOS v1.4 — building from source

This folder is a hermetic snapshot. Using only the files in this
folder you can reproduce `smolos-ubuntu-v1.4.iso` and
`smolos-ubuntu-v1.4.img` from the source tree under `src/` plus the
frozen `Makefile`, `include/`, `scripts/`, `tools/`, and `iso_root/`.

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
- pre-seed the SmolFS region (`tools/mkfs.smolfs`),
- on Pi-hole builds (not relevant here), generate the blocklist.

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
| `build/boot.bin`                | 512 B         | MBR / stage1 (also carries the partition table) |
| `build/stage2.bin`              | 32 KiB        | Stage 2 loader (E820 walk + text-mode fallback) |
| `build/kernel.bin`              | ~180 KiB      | Flat 64-bit kernel binary (Desktop, v1.4)       |
| `build/VERSION.TXT`             | ~50 B         | Generated from `include/smolos/version.h`       |
| `build/smolos-1.3-ubuntu.img`   | **16 MiB**    | Raw bootable disk image, SmolFS pre-seeded      |
| `build/smolos-1.3-ubuntu.iso`   | ~17 MiB       | El Torito BIOS-bootable CD (ramfs at runtime)   |
| `build/smolos.iso`              | ~17 MiB       | Canonical-name copy of the ISO                  |
| `build/smolos.img`              | 16 MiB        | Canonical-name copy of the IMG                  |

The shipped `smolos-ubuntu-v1.4.iso` and `smolos-ubuntu-v1.4.img` in
this folder were produced by exactly the above command from this
source snapshot.

Verify the partition table:

```bash
sfdisk -d build/smolos-1.3-ubuntu.img
# expect: ... start=2048, size=30720, type=da
```

Verify the SmolFS pre-seeding:

```bash
python3 tools/fsck.smolfs build/smolos-1.3-ubuntu.img
# expect: superblock: ... fsck.smolfs: clean
#         used: 7/128 inodes, 22/16384 data blocks
```

Verify the kernel header:

```bash
python3 -c "
import struct
with open('build/kernel.bin','rb') as f: h=f.read(36)
m,v,l,e,s,bs,be,c = struct.unpack('<8sIIIIIII', h)
print(m, v, hex(l), hex(e), s, hex(c))
"
# expect: b'SMOLKERN' 1 0x100000 0x100030 ~180000 0xXXXXXXXX
```

## 3. Run in QEMU / Proxmox

```bash
make run        # boots smolos-1.3-ubuntu.img as IDE HDD (the supported path)
make run-img    # same as `make run`
make run-cd     # boots the .iso as a CD (currently broken — see top README)
make run-disk   # boots ISO + attaches .img as a writable IDE disk so
                # SmolFS files persist across reboots within the VM
```

`make run` boots in a QEMU window with 1024 MiB of RAM, virtio-net,
and the IDE disk path. New v1.4 boot lines on the serial console:

- `=== SmolOS Desktop Edition v1.4 booting (build <date>) ===`
- `[boot] fb=<addr> WxH bpp=N flags=0xN`  — note new `flags` field.
- `[pmm] init: ... (all reserved until E820 walk)`  — new pmm semantics.
- `[pmm] e820[k] ... type=N (usable|reserved|...)`  — one per entry.
- `[pmm] e820 freed N frames (...)`  — usable RAM total.
- `[fs] SmolFS on IDE disk, 7 files, mount #N`  — note the seed file count.

To force the text-mode fallback (verify P6):

```bash
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-1.3-ubuntu.img,if=ide \
    -m 1024 -serial stdio -vga none -display none -nographic
# kernel boot banner appears on serial; recovery shell prompt is
# `smolos$ ` after the auto-login.
```

To verify the panic register dump (P7), boot normally, open Terminal,
type `panic`. Expect a full register dump to serial AND the screen,
ending in `system halted - press Ctrl+Alt+Del to reboot`. Pressing
the key combo actually reboots.

## 4. Common errors

- `nasm: not found` — install `nasm`. SmolOS won't build without it.
- `python3: not found` — install `python3`. Required for MBR stamp,
  mkfs.smolfs, and (Pi-hole only) blocklist generation.
- `qemu-system-x86_64: Could not find ROMFS` — apt install
  `qemu-system-x86`, not just `qemu`. Some distros split it.
- `kheap_init: PMM cannot satisfy 1 MiB primary heap` — you booted
  with much less than 1 GiB of RAM, OR the BIOS reported very little
  usable RAM (unusual). Bump `-m` to 1024 (or higher).
- `mkfs.smolfs: too many seed files` — the `make` recipe only seeds 7
  inodes, well under the 128 limit; this only happens if you pass
  extras manually.
- `stage2: disk read failed` followed by `drive=0xN lba=N count=N
  ah=0xN retry=N/3` — disk read truly failed at the BIOS level. Usual
  cause: corrupted .img mid-write. `make clean && make` to rebuild.

## 5. What's in this snapshot

```
versions/v1.4/
├── BUILD.md                         (this file)
├── Makefile                         (frozen, identical to top-level at v1.4 commit)
├── README.md                        (release headline + change overview)
├── changes.md                       (per-priority change list vs v1.2)
├── proxmox.md                       (Proxmox VM config, copy-paste)
├── specs.md                         (minimum + recommended hardware/VM specs)
├── include/
│   └── smolos/
│       └── version.h                (single source of truth for the version)
├── iso_root/
│   ├── BOOT.TXT
│   ├── CHANGELOG.TXT
│   ├── LICENSE.TXT
│   └── README.TXT                   (VERSION.TXT is build-generated)
├── scripts/                         (frozen helper scripts: write_mbr_part.py)
├── src/
│   ├── boot/                        (boot.asm + stage2.asm + E820 walk)
│   └── kernel/                      (kernel + drivers + apps + tcon + tshell + hexview)
├── tools/
│   ├── mkfs.smolfs                  (host-side SmolFS formatter)
│   └── fsck.smolfs                  (host-side SmolFS checker)
├── smolos-ubuntu-v1.4.img           (the shipped raw disk image, 16 MiB)
└── smolos-ubuntu-v1.4.iso           (the shipped El-Torito ISO)
```

## 6. Verifying the build

```bash
# Produces a file ~bit-identical to the shipped one (the build-date
# stamp inside VERSION.TXT will differ if you rebuild on a different
# day; the kernel itself is reproducible).
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm
sha256sum build/smolos-1.3-ubuntu.iso versions/v1.4/smolos-ubuntu-v1.4.iso
```
