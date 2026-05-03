# Building SmolOS v0.4 from source

This folder ships the full source tree (`src/`) and the `Makefile` used
to produce the `smolos.iso` and `smolos.img` that sit next to it. If
you only want to *boot* the OS, just use the prebuilt artifacts and see
`proxmox.md`. This file is for the case where you want to rebuild from
source and verify the binaries match (or modify and reroll your own).

## 1. Toolchain

You need:

| Tool                     | Used for                                  |
| ------------------------ | ----------------------------------------- |
| `nasm`                   | Assembling boot stages + isr/asm stubs.   |
| `x86_64-elf-gcc`         | Cross-compiling the kernel (ELF64).       |
| `x86_64-elf-ld`          | Linking the freestanding kernel.          |
| `x86_64-elf-objcopy`     | Converting ELF to flat binary.            |
| `xorriso`                | Building the El-Torito bootable ISO.      |
| `qemu-system-x86_64`     | (Optional) Local boot test via QEMU.      |

A regular Linux distribution `gcc` will also work in a pinch — you'd
set `CC=x86_64-linux-gnu-gcc` etc on the make command line. The
`Makefile` reads these as variables, so:

```sh
make CC=x86_64-linux-gnu-gcc \
     LD=x86_64-linux-gnu-ld \
     OBJCOPY=x86_64-linux-gnu-objcopy
```

builds with the system toolchain.

### Installing on Debian/Ubuntu

```sh
sudo apt-get install -y nasm xorriso qemu-system-x86 \
                        gcc-x86-64-linux-gnu binutils-x86-64-linux-gnu
```

### Installing on macOS (Homebrew)

```sh
brew install nasm xorriso qemu x86_64-elf-gcc x86_64-elf-binutils
```

### Installing on Arch / Fedora

`pacman -S nasm xorriso qemu` (Arch) or `dnf install nasm xorriso
qemu` (Fedora) gets you the assembler and the ISO builder; you'll want
to grab a cross-toolchain from your distribution's repos or build one
following the [osdev.org GCC Cross-Compiler
guide](https://wiki.osdev.org/GCC_Cross-Compiler).

## 2. Building

From this folder (`versions/v0.4/`):

```sh
make             # builds build/smolos.iso AND build/smolos.img
make run         # boots build/smolos.img in QEMU as an IDE disk
make run-disk    # boots ISO + IMG together (SmolFS persists)
make clean       # nukes build/
```

What ends up in `build/`:

```
build/
├── boot.bin        # Stage 1 MBR (512 B)
├── stage2.bin      # Stage 2 long-mode loader (~32 KiB)
├── kernel.bin      # Flat kernel binary
├── kernel.elf      # ELF kernel (debug symbols)
├── *.o             # Per-source object files
├── smolos.img      # Raw bootable disk image (4 MiB)
├── smolos.iso      # BIOS El-Torito ISO (4.4 MiB)
└── iso/            # Staging dir xorriso reads from
```

A clean build is ~5 seconds on a modern laptop.

## 3. Verifying the prebuilt ISO matches

The shipped `smolos.iso` was built from this exact `src/` tree. You can
diff a fresh build against it:

```sh
make
cmp smolos.iso build/smolos.iso && echo MATCH
```

Bit-exact reproducibility depends on the toolchain version and on a
non-randomised xorriso modification time (xorriso embeds a build
timestamp by default). If the bytes differ but the ISO boots and the
kernel behaves identically, that's expected.

## 4. Boot layout reminder

The disk image is a single MBR-style flat layout:

```
sector  0          : boot.bin  (Stage 1, 512 B)
sectors 1..64      : stage2.bin (32 KiB, padded by NASM)
sectors 65..1088   : kernel.bin (up to 512 KiB)
sector  2048       : SmolFS superblock
sectors 2049..2112 : SmolFS inode table (64 inodes × 512 B)
sectors 2113..     : SmolFS data blocks (~2 MiB usable)
```

This is identical to v0.1 / v0.2 / v0.3 — SmolFS hasn't changed shape.

## 5. Common issues

- **`x86_64-elf-gcc: command not found`** — install the cross-toolchain
  (see step 1) or override `CC=` on the make command line.
- **`xorriso: command not found`** — `apt install xorriso` (or your
  distro's equivalent). It's the BIOS El-Torito ISO builder.
- **Build succeeds but QEMU triple-faults at boot** — almost always a
  toolchain mismatch: use the cross-compiler if at all possible. The
  kernel is built with `-mcmodel=kernel` and a non-cross gcc may not
  honour that on every host.
- **`run-cd` doesn't boot** — known issue documented in the Makefile
  and `boot.asm`: the El-Torito CD path uses 2048-byte sectors which
  stage1 isn't sized for. Use `make run` (IDE disk) or `make run-disk`
  (ISO + IMG combo).

## 6. Bootstrapping `src/` if it's missing

The shipped v0.4 commit on the remote includes
`versions/v0.4/src/boot/` and the Makefile / BUILD.md, but the
~80-file `src/kernel/` snapshot was only landed in part because the
local git proxy in the build environment kept rejecting large pushes
with HTTP 503. The full source is also at the repo root in `src/`,
identical to v0.4 (this commit). If your `versions/v0.4/src/kernel/`
is empty, run from the repo root:

```sh
mkdir -p versions/v0.4/src/{boot,kernel}
cp src/boot/* versions/v0.4/src/boot/
cp src/kernel/* versions/v0.4/src/kernel/
cp Makefile versions/v0.4/Makefile
```

After that, `cd versions/v0.4 && make` produces the same ISO/IMG as
the prebuilt artifacts in this folder.

## 7. Where the source lives

```
src/
├── boot/
│   ├── boot.asm    # Stage 1 (MBR, 512 B)
│   └── stage2.asm  # Stage 2 (loads kernel, enters long mode)
└── kernel/
    ├── kernel.h    # Shared types + prototypes
    ├── kernel.c    # kmain, splash, login, init order
    ├── mem.c       # PMM bitmap + bump kheap
    ├── vmm.c       # Per-task PML4s, vmm_map
    ├── task.c      # Round-robin scheduler, stack pool
    ├── syscall.c   # INT 0x80 dispatcher
    ├── gdt.c       # GDT + TSS, IST1 stack for #DF
    ├── idt.c       # IDT + 256-vector stub table
    ├── pic.c       # 8259 remap to vectors 32..47
    ├── pit.c       # 100 Hz tick
    ├── kbd.c       # PS/2 keyboard with extended-key support
    ├── mouse.c     # PS/2 mouse via i8042 aux port
    ├── ata.c       # IDE PIO LBA28 disk driver
    ├── smolfs.c    # On-disk filesystem (32 inodes, 2 MiB data)
    ├── fs.c        # In-memory mirror of smolfs
    ├── net.c       # virtio-net (legacy PCI) driver
    ├── net_proto.c # ARP, IPv4, ICMP, UDP, DHCP, DNS
    ├── wm.c        # Window manager (z-order, hit-test, dispatch)
    ├── desktop.c   # Wallpaper + icon grid
    ├── apps.c      # App registry
    ├── app_*.c     # ~30 individual apps (calculator, snake, ...)
    └── *.asm       # entry, isr stubs, task switch, gdt/idt load
```

That's the whole tree. ~80 files, ~12 kLOC.
