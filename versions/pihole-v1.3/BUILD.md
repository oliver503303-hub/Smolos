# SmolOS Pi-hole Edition v1.3 — build instructions

This file is **self-contained**: a first-timer who has only this
folder should be able to follow it and reproduce the shipped
`smolos-pihole-v1.3.iso` byte-for-byte (modulo ISO timestamps in
the volume descriptor).

The Pi-hole-specific source (`src/kernel/pihole.c`,
`src/kernel/pihole_blocklist.h`, `scripts/gen_blocklist.py`) is
unchanged from pihole-v1.2; v1.3's deltas are entirely in the
shared kernel sources. The shipped binary still includes the same
30 007 domains generated from
[StevenBlack/hosts](https://github.com/StevenBlack/hosts), already
in `src/kernel/pihole_blocklist.h` so a build with no internet
still reproduces the shipped ISO.

## 1. Install the toolchain

### Option A — host `gcc` (Ubuntu / Debian)

```bash
sudo apt update
sudo apt install -y nasm xorriso build-essential python3
# qemu-system-x86 only needed if you want `make run-pihole`.
sudo apt install -y qemu-system-x86
```

`python3` is required because the Makefile uses:

- `scripts/write_mbr_part.py` to stamp the MBR partition entry,
- `tools/mkfs.smolfs` (new in v1.3) to pre-format the SmolFS region
  in `smolos.img` and seed it with the shipped doc set.

Then:

```bash
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm PIHOLE=1
```

This is the path used by the build that produced
`smolos-pihole-v1.3.iso`.

### Option B — cross-compiled `x86_64-elf-` toolchain

If you already have a freestanding cross-compiler:

```bash
sudo apt install -y nasm xorriso python3
make PIHOLE=1
```

The default `CC=x86_64-elf-gcc` etc. are already in the Makefile.

## 2. Build

From the directory containing this `BUILD.md`:

```bash
rm -rf build/
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm PIHOLE=1
```

Expected outputs:

| File                            | Size (approx) | What it is                                      |
| ------------------------------- | ------------- | ----------------------------------------------- |
| `build/boot.bin`                | 512 B         | MBR / stage1 (also carries the partition table) |
| `build/stage2.bin`              | 32 KiB        | Stage 2 loader (E820 walk + text-mode fallback) |
| `build/kernel.bin`              | ~700 KiB      | Flat 64-bit kernel binary (Pi-hole flavour)     |
| `build/smolos-1.3-pihole.img`   | **16 MiB**    | Raw bootable disk image, SmolFS pre-seeded      |
| `build/smolos-1.3-pihole.iso`   | ~17 MiB       | El Torito BIOS-bootable CD                      |

The kernel.bin is large (~700 KiB) because the 30 007-entry
blocklist is baked into `pihole_blocklist.h` at build time. That's
intentional — runtime allocator pressure on a hot-path DNS responder
is a non-goal.

Verify the partition table:

```bash
sfdisk -d build/smolos-1.3-pihole.img
# expect: ... start=2048, size=30720, type=da
```

Verify the SmolFS pre-seeding:

```bash
python3 tools/fsck.smolfs build/smolos-1.3-pihole.img
# expect: superblock: ... fsck.smolfs: clean
```

Verify the strings table doesn't leak desktop chrome (per AGENTS.md
flavour-separation rule):

```bash
strings build/smolos-1.3-pihole.iso | grep -iE 'notepad|paint|solitaire'
# expect: empty output
```

## 3. Run in QEMU / Proxmox

```bash
make run-pihole          # convenience target: builds + boots with hostfwd 5353->53
```

or hand-rolled:

```bash
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-1.3-pihole.img,if=ide \
    -m 1024 -serial stdio \
    -nic user,model=virtio-net-pci,hostfwd=udp::5353-:53
```

In another terminal:

```bash
dig @127.0.0.1 -p 5353 ads.googlesyndication.com    # 0.0.0.0 (sinkholed)
dig @127.0.0.1 -p 5353 doubleclick.net               # 0.0.0.0
dig @127.0.0.1 -p 5353 example.com                   # forwarded upstream
```

Watch the serial console for v1.3 boot lines:

- `=== SmolOS Pi-hole Edition v1.3 booting (build <date>) ===`
- `[boot] fb=<addr> WxH bpp=N flags=0xN`
- `[pmm] e820[k] <range> type=N (usable|reserved|...)` — one line per
  region, then `[pmm] e820 freed N frames (M MiB usable...)`.
- `[pihole] init: blocklist=30007 entries, forward slots=32`
- `[smolfs] mounted, … (clean|was dirty)`
- `[kwd] kernel alive: uptime=Ns …` — every 30 s heartbeat.
- `[piwd] pihole alive: queries=N blocked=N upstream=N` — every 30 s.

## 4. Common errors

- `nasm: not found` — install `nasm`.
- `python3: not found` — install `python3`. Required for MBR stamp
  and SmolFS pre-seeding.
- `qemu-system-x86_64: Could not find ROMFS` — apt install
  `qemu-system-x86`, not just `qemu`.
- `panic: pihole: no NIC detected` — boot without `-nic` or with
  a non-virtio NIC. v1.3 (like v1.0/v1.1/v1.2) refuses to boot the
  Pi-hole flavour without `virtio-net-pci`.
- `stage2: disk read failed` followed by `drive=0xN lba=N count=N
  ah=0xN retry=N/3` — disk read truly failed at the BIOS level. Usual
  cause: corrupted .img mid-write. `make clean && make PIHOLE=1` to
  rebuild.

## 5. What's in this snapshot

```
versions/pihole-v1.3/
├── BUILD.md                         (this file)
├── Makefile                         (frozen, identical to top-level at v1.3 commit)
├── README.md                        (release headline + change overview)
├── changes.md                       (per-priority change list vs pihole-v1.2)
├── proxmox.md                       (Proxmox VM config, copy-paste)
├── specs.md                         (minimum + recommended hardware/VM specs)
├── include/
│   └── smolos/
│       └── version.h                (single source of truth for the version)
├── iso_root/
│   ├── BOOT.TXT
│   ├── CHANGELOG.TXT
│   ├── LICENSE.TXT
│   └── README.TXT
├── scripts/                         (frozen helper scripts: write_mbr_part.py, gen_blocklist.py)
├── src/
│   ├── boot/                        (boot.asm + stage2.asm + E820 walk + text-mode fallback)
│   └── kernel/                      (full unified kernel; PIHOLE=1 picks the headless build)
├── tools/
│   ├── mkfs.smolfs                  (host-side SmolFS formatter)
│   └── fsck.smolfs                  (host-side SmolFS checker)
├── smolos-pihole-v1.3.img           (the shipped raw disk image, 16 MiB)
└── smolos-pihole-v1.3.iso           (the shipped El-Torito ISO)
```

## 6. Verifying the build

```bash
# Produces a binary close to the shipped one (the build-date stamp
# inside VERSION.TXT will differ if you rebuild on a different day).
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm PIHOLE=1
sha256sum build/smolos-1.3-pihole.iso versions/pihole-v1.3/smolos-pihole-v1.3.iso
```
