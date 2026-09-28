# SmolOS Server v5.7 — building from source

This folder is a hermetic snapshot of the tree at the release. Using only
the files in this folder you can rebuild `smolos-server-v5.7.iso`, `.img`
and `.sup` from `src/`, `user/`, `lib/` and the frozen `Makefile`,
`include/`, `scripts/`, `tools/`, `iso_root/` and `assets/`.
(`build-server/smolos-5.7-server.*` is renamed `smolos-server-v5.7.*`
here.)

## 1. Toolchain

On a Debian / Ubuntu host:

```bash
sudo apt update
sudo apt install -y nasm xorriso qemu-system-x86 build-essential python3
```

SmolOS links no libc, so the host's `gcc`, `ld`, `objcopy` and `nm` are
fine; no cross compiler is needed.

## 2. Build

From this folder:

```bash
make BUILD=build-server SERVER=1 CC=gcc LD=ld OBJCOPY=objcopy NM=nm
```

`SERVER=1` adds `-DSERVER_BUILD`: the shared kernel plus
`src/kernel/srv_*.c` (the cores, the I/O APIC, the disks: `srv_bdev.c`,
`srv_ahci.c`; volumes and exFAT: `srv_vol.c`, `srv_exfat.c`; the disk
cache, memory and the swap file, VM Station on AMD-V and Intel VT-x, the
VM screen and the serial console), with the web admin
(`user/daemons/webadmind`) in the app pack, whose programs are stored
LZ4-compressed (`tools/mkpak.py --lz4`). The Server build writes `.d`
files (`-MMD -MP`), so a changed header rebuilds what includes it. The
kernel is linked to `kernel.elf`, made flat (`kernel.raw`) and
LZ4-compressed into `kernel.bin` (`scripts/lz4k.py`); stage2 unpacks it.

| File                                   | Size          | What it is                                   |
| -------------------------------------- | ------------- | -------------------------------------------- |
| `build-server/boot.bin`                | 512 B         | MBR / stage1                                 |
| `build-server/stage2.bin`              | 32 KiB        | stage 2 loader                               |
| `build-server/kernel.raw`              | 860 580 B     | the kernel                                   |
| `build-server/kernel.bin`              | 545 915 B     | the kernel, LZ4 (at most 587 776 B)          |
| `build-server/apps.pak`                | 1 210 224 B   | 39 programs (LZ4 each) incl. `webadmind`, `sshd`, `smbd`, `httpsd`, `fetch`, `memtest`, `netbench` |
| `build-server/smolos-5.7-server.img`   | **16 MiB**    | pre-installed disk, FAT32 C: from LBA 6144, not set up yet (C: becomes exFAT when it grows at the first start) |
| `build-server/smolos-5.7-server.iso`   | ~2.1 MiB      | installer CD                                 |
| `build-server/smolos-5.7-server.sup`   | ~1.7 MiB      | update file (boot code, stage2, kernel, app pack + SHA-256s; `tools/mkupdate.py`) |

The build prints one harmless `RWX LOAD segment` warning from `ld` (and
xorriso's note about the volume id). Checks:

```bash
python3 - <<'PY'
import struct; d=open('build-server/smolos-5.7-server.img','rb').read(512)
print('partition', hex(d[450]), struct.unpack('<II', d[454:462]))   # 0xc (6144, 26624)
print('app pack', struct.unpack('<II', d[438:446]))                   # (1048576, 1210224)
PY
python3 tools/fatls.py build-server/smolos-5.7-server.img 6144 --check
strings build-server/kernel.elf | grep -c 'exFAT'         # >= 1: the Server kernel
strings build-server/kernel.elf | grep -ci sinkhole        # 0: no Pi-hole code
```

## 3. Tests

```bash
SMP=4 bash tools/run_regression.sh /tmp/out        # every Server suite, each VM with 4 cores
SMP=1 bash tools/run_regression.sh /tmp/out1       # the same with one core
bash tools/run_regression.sh /tmp/vm vmstation containers
bash tools/test_exfat.sh /tmp/exfat                # the exFAT driver on the host
python3 tools/bochs_drive.py build-server/smolos-5.7-server.img /tmp/bx --script tools/bochs_vmtiny.txt
python3 tools/bochs_alpine.py build-server/smolos-5.7-server.img /tmp/ba
```

`tools/run_regression.sh` needs `qemu-system-x86_64`, Python 3 with
Pillow, `curl`, `openssl`, `smbclient`, `ssh` + `sshpass`, Node with
Playwright (the web admin in Chromium) and exfatprogs (`mkfs.exfat`,
`fsck.exfat`); the Bochs tools need Bochs 2.7 with its BIOS images.

Always build from clean for a release (`rm -rf build-server`): the kernel
embeds the build date (`__DATE__`), so a build on another day differs in
those strings.
