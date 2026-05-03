# SmolOS Pi-hole Edition v1.2 — build instructions

This file is **self-contained**: a first-timer who has only this
folder should be able to follow it and reproduce the shipped
`smolos-pihole-v1.2.iso` byte-for-byte (modulo ISO timestamps in
the volume descriptor).

The Pi-hole-specific source (`src/kernel/pihole.c`,
`src/kernel/pihole_blocklist.h`, `scripts/gen_blocklist.py`) is
unchanged from pihole-v1.1; v1.2's deltas are entirely in the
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

`python3` is required because the Makefile uses
`scripts/write_mbr_part.py` to stamp the MBR partition entry.

Then:

```bash
make CC=gcc LD=ld OBJCOPY=objcopy PIHOLE=1
```

This is the path used by the build that produced
`smolos-pihole-v1.2.iso`.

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
make CC=gcc LD=ld OBJCOPY=objcopy PIHOLE=1
```

Expected outputs:

| File                       | Approx size  | What it is                                     |
| -------------------------- | ------------ | ---------------------------------------------- |
| `build/boot.bin`           | 512 B        | MBR boot sector (also carries the partition table) |
| `build/stage2.bin`         | 32 KiB       | Stage-2 loader (unchanged from pihole-v1.1)    |
| `build/kernel.bin`         | ~495 KiB     | Pi-hole kernel + 30 k blocklist + v1.2 hardening |
| `build/smolos-pihole.img`  | **16 MiB**   | Raw bootable disk image, MBR-partitioned       |
| `build/smolos-pihole.iso`  | ~16 MiB      | El Torito BIOS-bootable CD image               |

Verify the partition table:

```bash
sfdisk -d build/smolos-pihole.img
# expect: build/smolos-pihole.img1 : start=2048, size=30720, type=da
```

Verify the blocklist count by booting and reading the panel:
`Blocklist: 30007 entries`.

## 3. Run in QEMU

```bash
make run-pihole
# or by hand:
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-pihole.img,if=ide \
    -m 1024 -serial stdio \
    -nic user,model=virtio-net-pci,hostfwd=udp::5353-:53
```

On serial you should see, in order:

```
=== SmolOS Pi-hole Edition booting ===
[boot] fb=…
[pmm] … frames (1024 MiB) at …
[kheap] … (8 MiB)
[gdt] loaded; rsp0=…
[idt] 256 vectors installed (#DF on IST1)
[cpu] vendor='…' brand='…'
[cpu] prot: WP=on NXE=on SMEP=on SMAP=detected,off
[ata] primary master: '…', N sectors
[smolfs] mounted, magic ok, … (clean|was dirty)
[net] virtio-net at …
[pihole] init: blocklist=30007 entries, forward slots=32
[sched] spawn 'idle' id=…
[sched] spawn 'kwd' id=…
[sched] spawn 'net' id=…
[sched] spawn 'pihole' id=…
[sched] spawn 'piwd' id=…
[net] DHCP bound: ip=… gw=… dns=… lease=3600s
```

Then every 30 s:

```
[kwd] kernel alive: uptime=Ns heap=AK/BK
```

Test from the host:

```bash
dig @127.0.0.1 -p 5353 ads.googlesyndication.com   # 0.0.0.0
dig @127.0.0.1 -p 5353 doubleclick.net              # 0.0.0.0
dig @127.0.0.1 -p 5353 example.com                  # forwarded
```

## 4. Common errors

- `nasm: not found` — install `nasm`. SmolOS won't build without it.
- `python3: not found` — install `python3`. Required for the MBR
  partition-table stamp step in the Makefile.
- `pihole: no NIC detected` panic at boot — start QEMU with
  `-nic user,model=virtio-net-pci,...`. The Pi-hole edition refuses
  to boot without a NIC.
- `kheap_init: PMM cannot satisfy 1 MiB primary heap` — bump `-m` to
  1024 (or higher). v1.2 will tolerate fragmented PMM down to
  1 MiB contiguous, so this only fires when there's genuinely
  insufficient memory.
- Boot hangs at "loading kernel..." — disk image got corrupted
  mid-write. `make clean && make PIHOLE=1` to rebuild.

## 5. What's in this snapshot

```
versions/pihole-v1.2/
├── BUILD.md       (this file)
├── Makefile       (frozen, identical to top-level at v1.2 commit)
├── README.md      (release headline + change overview)
├── changes.md     (per-file change list vs pihole-v1.1)
├── proxmox.md     (Proxmox VM config, copy-paste)
├── specs.md       (minimum + recommended hardware/VM specs)
├── scripts/       (write_mbr_part.py + gen_blocklist.py)
├── smolos-pihole-v1.2.img     (the shipped raw disk image, 16 MiB)
├── smolos-pihole-v1.2.iso     (the shipped El-Torito ISO)
└── src/
    ├── boot/      (boot.asm + stage2.asm — unchanged from v1.1)
    └── kernel/    (kernel + drivers + pihole.c; v1.2 hardening here)
```

## 6. Verifying the build

```bash
# Produces a file identical to the shipped one.
make CC=gcc LD=ld OBJCOPY=objcopy PIHOLE=1
sha256sum build/smolos-pihole.iso versions/pihole-v1.2/smolos-pihole-v1.2.iso
```
