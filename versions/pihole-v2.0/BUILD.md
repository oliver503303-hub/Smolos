# SmolOS Pi-hole Edition v2.0 — build instructions

This file is **self-contained**: a first-timer who has only this
folder should be able to follow it and reproduce a working
`smolos-pihole-v2.0.iso` and `.img`.

> **Note (release-time):** the host that produced this snapshot did
> not have `x86_64-elf-gcc`, `nasm`, or `xorriso` installed, so no
> pre-built `.iso` / `.img` ship in this folder. The source tree is
> hermetic; running the steps below on a workstation with the
> toolchain produces the binaries.

## What's new in v2.0 (compared to v1.4)

The Pi-hole-specific source has grown significantly. The hot path
(`src/kernel/pihole.c`) is unchanged; v2.0 layers in a cache,
resolver shim, web UI, DHCP server, audit log, query DB, policy
engine, and runtime-mutable blocklist. The new files are:

```
src/kernel/pihole2.h           — public v2 API
src/kernel/pihole2_init.c      — master init + 3 background tasks
src/kernel/pihole2_cache.c     — DNS cache (positive + negative)
src/kernel/pihole2_resolver.c  — EDNS / CNAME / NXDOMAIN-NODATA shim
src/kernel/pihole2_dnssec.c    — validator hook (stub)
src/kernel/pihole2_doh.c       — DoH upstream (scaffold)
src/kernel/pihole2_dot.c       — DoT upstream (scaffold)
src/kernel/pihole2_arp.c       — ARP storm protection
src/kernel/pihole2_udpfrag.c   — fragmented UDP reassembly
src/kernel/pihole2_ipv6.c      — link-local fe80:: + scaffolds
src/kernel/pihole2_dhcpd.c     — DHCP server
src/kernel/pihole2_tcp.c       — minimal TCP listener
src/kernel/pihole2_webui.c     — HTTP web UI + auth
src/kernel/pihole2_querydb.c   — query database
src/kernel/pihole2_policy.c    — group/client policy
src/kernel/pihole2_audit.c     — audit log
src/kernel/pihole2_blocklist.c — runtime blocklist
```

The `Makefile` change is one line: `PIHOLE_C` now globs
`pihole2_*.c` in addition to `pihole.c`. Desktop builds still
exclude every Pi-hole source.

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
| `build/kernel.bin`              | ~900 KiB      | Flat 64-bit kernel binary (Pi-hole flavour, +v2 modules) |
| `build/smolos-2.0-pihole.img`   | **16 MiB**    | Raw bootable disk image, SmolFS pre-seeded      |
| `build/smolos-2.0-pihole.iso`   | ~17 MiB       | El Torito BIOS-bootable CD                      |

Verify the partition table:

```bash
sfdisk -d build/smolos-2.0-pihole.img
# expect: ... start=2048, size=30720, type=da
```

Verify the SmolFS pre-seeding:

```bash
python3 tools/fsck.smolfs build/smolos-2.0-pihole.img
# expect: superblock: ... fsck.smolfs: clean
```

Verify the strings table doesn't leak desktop chrome:

```bash
strings build/smolos-2.0-pihole.iso | grep -iE 'notepad|paint|solitaire'
# expect: empty
```

Verify the v2 boot lines ARE in the binary:

```bash
strings build/kernel.bin | grep 'pihole2'
# expect: at least these lines
#   [pihole2] v2.0 subsystems online: ...
#   [pihole2/webui] listening on http://...
#   [pihole2/dnssec] stub — validation disabled, ...
#   [pihole2/ipv6] link-local ...
#   [pihole2/dhcpd] ...
```

Verify the v1.4 offline-mode warning is still present:

```bash
strings build/kernel.bin | grep 'pihole running offline'
```

## 3. Run in QEMU / Proxmox

Normal (with NIC):

```bash
make run-pihole
```

or hand-rolled:

```bash
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-2.0-pihole.img,if=ide \
    -m 1024 -serial stdio \
    -nic user,model=virtio-net-pci,hostfwd=udp::5353-:53 \
    -nic user,model=virtio-net-pci,hostfwd=tcp::8080-:80
```

(The second `-nic` line forwards the host's `:8080` to the guest's
HTTP web UI on `:80`.  Browse to `http://localhost:8080/` once
DHCP has bound.)

Verify offline mode (no NIC):

```bash
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-2.0-pihole.img,if=ide \
    -m 1024 -serial stdio
```

Expected serial output for an online run:

```
=== SmolOS Pi-hole Edition v2.0 booting (build <date>) ===
[boot] fb=<addr> WxH bpp=N flags=0xN
[pmm] e820[k] ... type=N (...)
[pmm] e820 freed N frames (...)
[cpu] prot: WP=on NXE=on SMEP=on ...
[smolfs] mounted, ...
[net] virtio-net-pci ready, mac=...
[pihole] init: blocklist=30007 entries, forward slots=32
[pihole2/dnssec] stub — validation disabled, AD always 0
[pihole2/ipv6] link-local fe80::...
[pihole2] v2.0 subsystems online: cache(0/128) policy(0) blocklist_rt(0) ipv6=1 dhcpd=0 audit+qdb=on
[pihole2/webui] listening on http://<ip>:80/  (TLS not implemented)
[audit] <ts> system init pihole2 audit log online
[kwd] kernel alive: uptime=Ns ...
[piwd] pihole alive: queries=0 blocked=0 upstream=0
```

## 4. Common errors

- `nasm: not found` — install `nasm`.
- `python3: not found` — install `python3`.
- `panic: pihole: cannot spawn main task` — out-of-memory at boot,
  or a broken kernel build. Bump `-m 1024` and `make clean && make
  CC=gcc LD=ld OBJCOPY=objcopy NM=nm PIHOLE=1` to rebuild.
- `[boot] warning: pihole2 webui task spawn failed` — non-fatal.
  Other v2 features still work; the webui just isn't reachable.
  Try a smaller heap-using app, or bump RAM to 2048 MiB.

## 5. What's in this snapshot

```
versions/pihole-v2.0/
├── BUILD.md                         (this file)
├── Makefile                         (frozen — globs pihole2_*.c into PIHOLE_C)
├── README.md                        (release headline + change overview)
├── changes.md                       (itemised diff vs pihole-v1.4)
├── proxmox.md                       (Proxmox VM config, copy-paste)
├── specs.md                         (minimum + recommended hardware/VM specs)
├── include/
│   └── smolos/
│       └── version.h                (now stamps 2.0)
├── iso_root/
│   ├── BOOT.TXT                     (recovery section bumped to v2.0)
│   ├── CHANGELOG.TXT
│   ├── LICENSE.TXT
│   └── README.TXT
├── scripts/                         (frozen: write_mbr_part.py, gen_blocklist.py)
├── src/
│   ├── boot/                        (boot.asm + stage2.asm — unchanged from v1.x)
│   └── kernel/                      (full unified kernel + new pihole2_*.c family)
└── tools/
    ├── mkfs.smolfs
    └── fsck.smolfs
```

## 6. Verifying the build

```bash
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm PIHOLE=1
ls -l build/smolos-2.0-pihole.{iso,img}
```

The kernel.bin binary should be ~30 % larger than v1.4's because of
the v2 modules; that's expected.
