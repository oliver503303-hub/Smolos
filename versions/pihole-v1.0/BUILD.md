# SmolOS Pi-hole Edition v1.0 — build instructions

This file is **self-contained**: a first-timer who has only this
folder should be able to follow it and reproduce the shipped
`smolos-pihole-v1.0.iso` byte-for-byte (modulo ISO timestamps in the volume
descriptor). All sources live under `src/` here; the frozen
`Makefile` is in this folder. No `git checkout` required.

## 1. Install the toolchain

The recommended path is the cross-compiled `x86_64-elf-` toolchain
that the desktop v1.0 BUILD.md describes. **The Pi-hole edition has
been verified to also build with the host `gcc`** as long as the
host is x86-64 — the `-mcmodel=kernel` and `-ffreestanding` flags
are honoured by stock `gcc 13.x`.

### Option A — host `gcc` (Ubuntu / Debian)

```bash
sudo apt update
sudo apt install -y nasm xorriso build-essential
# qemu-system-x86 only needed if you want `make run-pihole`.
sudo apt install -y qemu-system-x86
```

Then:

```bash
make CC=gcc LD=ld OBJCOPY=objcopy PIHOLE=1
```

This is the path used by the build that produced the `smolos-pihole-v1.0.iso`
shipped in this folder.

### Option B — cross-compiled `x86_64-elf-` toolchain

If you already have a freestanding cross-compiler (the standard
OS-dev path), just:

```bash
sudo apt install -y nasm xorriso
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

| File                  | Approx size | What it is                                   |
| --------------------- | ----------- | -------------------------------------------- |
| `build/boot.bin`      | 512 B       | MBR boot sector                              |
| `build/stage2.bin`    | 32 KiB      | Stage-2 loader                               |
| `build/kernel.bin`    | ~165 KiB    | Flat 64-bit Pi-hole kernel                   |
| `build/smolos-pihole.img`    | 64 MiB      | Raw bootable disk image (SmolFS auto-format) |
| `build/smolos-pihole.iso`    | ~64 MiB     | El Torito BIOS-bootable CD image             |

Diff against the shipped binaries:

```bash
cmp build/smolos-pihole.iso smolos-pihole-v1.0.iso
# (will diff in the few volume-descriptor timestamp bytes; the
#  boot sector + stage2 + kernel + SmolFS image areas should match)
cmp build/kernel.bin <(dd if=smolos-pihole-v1.0.img bs=512 skip=65 count=1024 \
                         status=none | head -c $(stat -c%s build/kernel.bin))
# (should be byte-identical)
```

## 3. Run under QEMU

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
dig @127.0.0.1 -p 5353 example.com                 # forwarded
```

## 4. Run on Proxmox

See `proxmox.md` for the full VM spec. Summary: BIOS, kvm64, 1 GiB
RAM, virtio-net bridged, IDE CD = `local:iso/smolos-pihole-v1.0.iso`, IDE disk
32 GiB.

## Common errors

- `make: nasm: No such file or directory` — install NASM.
- `error: stray '...' in program` — you compiled `pihole.c` with
  the regular `cc` instead of `gcc -ffreestanding`. Use the
  `Makefile` invocation above; don't drive the C files directly.
- `kheap_init: PMM exhausted before 8 MiB` panic on boot — VM has
  less than 1 GiB RAM. Bump it to 1024 MiB.
- `pihole: no NIC detected` panic on boot — VM has no virtio-net
  attached. Add one (Proxmox: Hardware → Add → Network device →
  Model `virtio-net-pci`).
- Status panel shows `Status: DHCP discover` and never advances —
  the bridged LAN has no DHCP server, or the upstream blocked
  the broadcast. Either fix DHCP or wait for a future pihole-v1.x
  release with static-IP support.

## Reproducibility notes

- `xorriso` writes the host's clock into the ISO volume-descriptor
  timestamps, so re-builds will differ in those few bytes.
  Boot-sector / stage2 / kernel / disk-image sectors are
  deterministic given the same source + toolchain.
- Compiler version sensitivity: the shipped binaries were built
  with `gcc 13.3.0`. Older `gcc < 9` won't accept `-mcmodel=kernel`
  in 64-bit free-standing mode and will need to be replaced with
  the cross toolchain.
