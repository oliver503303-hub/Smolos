# SmolOS Pi-hole Edition v1.4 — build instructions

This file is **self-contained**: a first-timer who has only this
folder should be able to follow it and reproduce the shipped
`smolos-pihole-v1.4.iso` byte-for-byte (modulo ISO timestamps in
the volume descriptor).

The Pi-hole-specific source (`src/kernel/pihole.c`,
`src/kernel/pihole_blocklist.h`, `scripts/gen_blocklist.py`) is
unchanged from pihole-v1.3. v1.4's delta is the
`#ifdef PIHOLE_BUILD` block in `src/kernel/kernel.c::kmain`, which
turns three former panics (no NIC, non-virtio NIC, `net_task` spawn
failure) into warnings. The shipped binary still includes the same
30 007 domains generated from
[StevenBlack/hosts](https://github.com/StevenBlack/hosts), already
in `src/kernel/pihole_blocklist.h`.

## 1. Install the toolchain

### Option A — host `gcc` (Ubuntu / Debian)

```bash
sudo apt update
sudo apt install -y nasm xorriso build-essential python3
# qemu-system-x86 only needed if you want `make run-pihole`.
sudo apt install -y qemu-system-x86
```

Then:

```bash
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm PIHOLE=1
```

This is the path used by the build that produced
`smolos-pihole-v1.4.iso`.

### Option B — cross-compiled `x86_64-elf-` toolchain

```bash
sudo apt install -y nasm xorriso python3
make PIHOLE=1
```

## 2. Build

```bash
rm -rf build/
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm PIHOLE=1
```

Expected outputs:

| File                            | Size (approx) | What it is                                      |
| ------------------------------- | ------------- | ----------------------------------------------- |
| `build/boot.bin`                | 512 B         | MBR / stage1                                    |
| `build/stage2.bin`              | 32 KiB        | Stage 2 loader                                  |
| `build/kernel.bin`              | ~700 KiB      | Flat 64-bit kernel binary (Pi-hole flavour)     |
| `build/smolos-1.4-pihole.img`   | **16 MiB**    | Raw bootable disk image, SmolFS pre-seeded      |
| `build/smolos-1.4-pihole.iso`   | ~17 MiB       | El Torito BIOS-bootable CD                      |

Verify the partition table:

```bash
sfdisk -d build/smolos-1.4-pihole.img
# expect: ... start=2048, size=30720, type=da
```

Verify the SmolFS pre-seeding:

```bash
python3 tools/fsck.smolfs build/smolos-1.4-pihole.img
# expect: superblock: ... fsck.smolfs: clean
```

Verify the strings table doesn't leak desktop chrome:

```bash
strings build/smolos-1.4-pihole.iso | grep -iE 'notepad|paint|solitaire'
# expect: empty
```

Verify the offline-mode warning IS in the binary:

```bash
strings build/kernel.bin | grep 'pihole running offline'
# expect: [boot] warning: no NIC detected — pihole running offline (install virtio-net-pci for DNS service)
```

Verify the old panic string is NOT in the binary:

```bash
strings build/kernel.bin | grep 'no NIC detected — install virtio-net-pci'
# expect: empty (the v1.3 panic string is gone)
```

## 3. Run in QEMU / Proxmox

Normal (with NIC):

```bash
make run-pihole
```

or hand-rolled:

```bash
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-1.4-pihole.img,if=ide \
    -m 1024 -serial stdio \
    -nic user,model=virtio-net-pci,hostfwd=udp::5353-:53
```

Verify offline mode (no NIC):

```bash
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-1.4-pihole.img,if=ide \
    -m 1024 -serial stdio
```

Expected serial output for the offline run:

```
=== SmolOS Pi-hole Edition v1.4 booting (build <date>) ===
[boot] fb=<addr> WxH bpp=N flags=0xN
[pmm] e820[k] ... type=N (...)
[pmm] e820 freed N frames (...)
[cpu] prot: WP=on NXE=on SMEP=on ...
[smolfs] mounted, ...
[boot] warning: no NIC detected — pihole running offline (install virtio-net-pci for DNS service)
[pihole] init: blocklist=30007 entries, forward slots=32
[kwd] kernel alive: uptime=Ns ...
[piwd] pihole alive: queries=0 blocked=0 upstream=0
```

The framebuffer (or the noVNC console for Proxmox) shows the status
panel with `Status: no NIC`. The box does **not** reboot or panic.

## 4. Common errors

- `nasm: not found` — install `nasm`.
- `python3: not found` — install `python3`.
- `qemu-system-x86_64: Could not find ROMFS` — apt install
  `qemu-system-x86`, not just `qemu`.
- `panic: pihole: cannot spawn main task` — out-of-memory at boot,
  or a broken kernel build. Bump `-m 1024` and `make clean && make
  PIHOLE=1` to rebuild. (This is one of the panics v1.4 still keeps,
  because it indicates a real kernel-side problem rather than a VM
  misconfiguration.)
- `panic: pihole: no NIC detected — install virtio-net-pci` — you
  built v1.3 or earlier, not v1.4. Check `version.h`'s
  `SMOLOS_VERSION_STR` is `"1.4"`.

## 5. What's in this snapshot

```
versions/pihole-v1.4/
├── BUILD.md                         (this file)
├── Makefile                         (frozen, identical to v1.3)
├── README.md                        (release headline + change overview)
├── changes.md                       (per-priority change list vs pihole-v1.3)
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
├── scripts/                         (frozen helper scripts: write_mbr_part.py, gen_blocklist.py)
├── src/
│   ├── boot/                        (boot.asm + stage2.asm — identical to v1.3)
│   └── kernel/                      (full unified kernel; PIHOLE=1 picks the headless build.
│                                     kernel.c::kmain is where v1.4's offline-mode change lives.)
└── tools/
    ├── mkfs.smolfs
    └── fsck.smolfs
```

## 6. Verifying the build

```bash
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm PIHOLE=1
sha256sum build/smolos-1.4-pihole.iso versions/pihole-v1.4/smolos-pihole-v1.4.iso
# The shipped binary in versions/pihole-v1.4/ was produced from this
# exact snapshot. ISO timestamps in the volume descriptor and the
# build-date stamp will differ between rebuilds; the kernel.bin
# itself is reproducible.
```
