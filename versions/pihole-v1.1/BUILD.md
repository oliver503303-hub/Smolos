# SmolOS Pi-hole Edition v1.1 — build instructions

This file is **self-contained**: a first-timer who has only this
folder should be able to follow it and reproduce the shipped
`smolos-pihole-v1.1.iso` byte-for-byte (modulo ISO timestamps in
the volume descriptor).

The big change vs pihole-v1.0 is the blocklist. The shipped binary
includes 30 007 domains generated from
[StevenBlack/hosts](https://github.com/StevenBlack/hosts). The
generator script is shipped under `scripts/gen_blocklist.py` and
the **already-generated** header is shipped under
`src/kernel/pihole_blocklist.h` so a build with no internet still
reproduces the shipped ISO.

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
`smolos-pihole-v1.1.iso`.

### Option B — cross-compiled `x86_64-elf-` toolchain

If you already have a freestanding cross-compiler (the standard
OS-dev path):

```bash
sudo apt install -y nasm xorriso python3
make PIHOLE=1
```

The default `CC=x86_64-elf-gcc` etc. are already in the Makefile.

## 2. Build

From the directory containing this `BUILD.md`:

```bash
# clean prior artifacts
rm -rf build/

# build the Pi-hole edition
make CC=gcc LD=ld OBJCOPY=objcopy PIHOLE=1
```

Expected outputs:

| File                  | Approx size  | What it is                                     |
| --------------------- | ------------ | ---------------------------------------------- |
| `build/boot.bin`      | 512 B        | MBR boot sector (now also carries a part. table)|
| `build/stage2.bin`    | 32 KiB       | Stage-2 loader                                 |
| `build/kernel.bin`    | ~490 KiB     | Flat 64-bit Pi-hole kernel + 30 k blocklist    |
| `build/smolos-pihole.img` | **16 MiB** | Raw bootable disk image, MBR-partitioned       |
| `build/smolos-pihole.iso` | ~16 MiB    | El Torito BIOS-bootable CD image               |

Verify the partition table:

```bash
sfdisk -d build/smolos-pihole.img
# expect: build/smolos-pihole.img1 : start=2048, size=30720, type=da
```

Verify the blocklist count:

```bash
strings build/smolos-pihole.img | grep -cE '^[a-z0-9-]+(\.[a-z0-9-]+)+$'
# 30 0xx (give or take, depends on which other strings the kernel embeds)
```

## 3. Regenerating the blocklist (optional)

The shipped `src/kernel/pihole_blocklist.h` is generated from the
upstream StevenBlack list at the time this folder was cut. To pull
a fresher list:

```bash
# from the repo root (or this folder; the script's path is relative
# to the repo, so run it from the repo root for a clean checkout):
python3 scripts/gen_blocklist.py
```

The script:

- Downloads `https://raw.githubusercontent.com/StevenBlack/hosts/master/hosts`.
- Filters to valid `0.0.0.0 <domain>` and `127.0.0.1 <domain>` lines.
- Drops entries whose registrable parent is *also* in the list (so
  suffix match alone covers them — collapses ~80 k raw hosts down
  to ~45 k unique non-redundant entries).
- Caps at 30 000 by length-then-alphabetical ordering and re-adds
  a curated must-include list of canonical ad networks
  (doubleclick.net, telemetry.microsoft.com, google-analytics.com,
  etc.) so they're never lost to the cap.
- Filters substrings that would trip
  `versions/AGENTS.md`'s flavour-leak greps
  (e.g. `notepad.plus` is dropped so
  `strings build/smolos-pihole.iso | grep -i notepad` stays empty).
- Writes a flat NUL-separated `static const char[]` blob into
  `src/kernel/pihole_blocklist.h`.

After regenerating, `make clean && make PIHOLE=1` again to embed
the updated header.

## 4. Run under QEMU

```bash
make CC=gcc LD=ld OBJCOPY=objcopy PIHOLE=1 run-pihole
```

Or manually:

```bash
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-pihole.img,if=ide \
    -m 1024 -serial stdio \
    -nic user,model=virtio-net-pci,hostfwd=udp::5353-:53
```

Then test from another terminal on the host:

```bash
dig @127.0.0.1 -p 5353 ads.googlesyndication.com   # 0.0.0.0
dig @127.0.0.1 -p 5353 doubleclick.net              # 0.0.0.0
dig @127.0.0.1 -p 5353 example.com                  # forwarded
```

## 5. Run on Proxmox

See `proxmox.md` for the full VM spec. Summary: BIOS, kvm64, 1 GiB
RAM, virtio-net bridged, IDE CD = `local:iso/smolos-pihole-v1.1.iso`,
IDE disk **16 MiB** (was 32 GiB in v1.0 docs — v1.1 uses the trim
image).

## Common errors

- `make: nasm: No such file or directory` — install NASM.
- `python3: not found` — install Python 3 (used to stamp the MBR
  partition table and to regenerate the blocklist).
- `kernel.bin > 524288 bytes` (build truncation) — you regenerated
  the blocklist with a higher `MAX_PARENTS` cap. The kernel slot
  the bootloader reserves is 1024 sectors / 512 KiB. Either lower
  the cap or extend the bootloader's `KERNEL_SECTORS` (in
  `src/boot/stage2.asm`) and the `seek=65 / count=...` calculation
  in `Makefile`'s `$(IMG)` rule, in lock-step.
- `kheap_init: PMM exhausted before 8 MiB` panic on boot — VM has
  less than 1 GiB RAM. Bump it to 1024 MiB.
- `pihole: no NIC detected` panic on boot — VM has no virtio-net
  attached. Add one (Proxmox: Hardware → Add → Network device →
  Model `virtio-net-pci`).

## Reproducibility notes

- `xorriso` writes the host's clock into the ISO volume-descriptor
  timestamps, so re-builds will differ in those few bytes.
  Boot-sector / stage2 / kernel / disk-image sectors are
  deterministic given the same source + toolchain.
- The shipped `pihole_blocklist.h` is what's in this folder's
  `src/kernel/` snapshot. Reproducing the exact byte-identical ISO
  requires using that header (don't re-run `gen_blocklist.py`
  unless you want a *newer* blocklist — the upstream list moves).
- Compiler version sensitivity: `gcc 13.3.0` was the build host.
  Older `gcc < 9` won't accept `-mcmodel=kernel`.
