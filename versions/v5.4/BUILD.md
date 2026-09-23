# SmolOS v5.4 — building from source

This folder is a hermetic snapshot. Using only the files in this
folder you can reproduce `smolos-xp-v5.4.iso` and `smolos-xp-v5.4.img`
from the source tree under `src/` plus the frozen `Makefile`,
`include/`, `scripts/`, `tools/`, `iso_root/` and `assets/`.

## 1. Toolchain

On a Debian / Ubuntu host:

```bash
sudo apt update
sudo apt install -y nasm xorriso qemu-system-x86 build-essential python3
```

SmolOS deliberately doesn't link libc, so the host's `gcc`, `ld`,
`objcopy`, and `nm` are fine — no `x86_64-elf-*` cross compiler
required. Pillow (`pip install pillow`) is only needed if you want to
*regenerate* the wallpaper/icon C files; the generated files are part
of the snapshot.

## 2. Build

From this folder (so the relative `src/`, `include/`, `iso_root/`,
and frozen `Makefile` resolve correctly):

```bash
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm
```

This is the default (desktop) flavour — the Makefile's `FLAVOUR` is
`xp`. `make desktop` does a clean build of the same thing.

Expected output ends with `xorriso ... ISO image produced: ...` and
populates `build/`:

| File                          | Size (approx) | What it is                                      |
| ----------------------------- | ------------- | ----------------------------------------------- |
| `build/boot.bin`              | 512 B         | MBR / stage1                                    |
| `build/stage2.bin`            | 32 KiB        | Stage 2 loader                                  |
| `build/kernel.bin`            | ~485 KiB      | Flat 64-bit kernel binary (desktop, v5.4)       |
| `build/apps.pak`              | ~1.6 MiB     | 35 user programs incl. `browser`, `sshd`, `smbd`, `httpsd` (tools/mkpak.py) |
| `build/setup.img`             | ~1.5 MiB      | stage1 + stage2 + kernel + app pack: the ISO's El Torito boot image |
| `build/VERSION.TXT`           | ~50 B         | Generated from `include/smolos/version.h`       |
| `build/smolos-5.4-xp.img`     | **16 MiB**    | Raw bootable disk image, FAT32 volume pre-seeded (tools/mkfs_fat32.py)      |
| `build/smolos-5.4-xp.iso`     | ~2.5 MiB      | Installer CD (El Torito, `-boot-info-table`)    |
| `build/smolos.iso` / `.img`   |               | Canonical-name copies                           |

The build prints one harmless `RWX LOAD segment` warning from `ld`
(documented in `versions/AGENTS.md`). Anything else is a regression.

Verify the partition table and pre-seeded filesystem:

```bash
sfdisk -d build/smolos-5.4-xp.img       # expect start=2048, size=30720, type=da
cmp -n 32768 <(dd if=build/smolos-5.4-xp.img bs=512 skip=4 count=64 2>/dev/null) build/stage2.bin   # stage2 at byte 2048
cmp -n 36 <(dd if=build/smolos-5.4-xp.img bs=512 skip=68 count=1 2>/dev/null) build/kernel.bin     # kernel at byte 34816
python3 tools/fatls.py build/smolos-5.4-xp.img 6144 --check   # expect: ok: ... files, ... dirs
strings build/kernel.bin | grep -c 'v5.4'           # >= 1
strings build/kernel.bin | grep -ci sinkhole        # 0 — no Pi-hole code linked
```

## 2b. User programs and the app pack

`make` also builds `user/apps/*.c` against `user/lib` (linker script
`user/user.ld`, load address 1 GiB), strips them, and packs them into
`build/apps.pak` with `tools/mkpak.py`. Unstripped copies are kept as
`build/user/<name>.elf.dbg` for `nm`/`objdump`. To add a program: drop
`user/apps/foo.c` with a `void foo_launch(void)` that calls `wm_create`,
add `foo` to `USER_APPS` in the Makefile, and register `{"Foo", colour,
0, "foo"}` in `src/kernel/apps.c`.

```bash
make apps                                # just the programs + pack
readelf -l build/user/notepad.elf        # PT_LOAD at 0x40000000
python3 - <<'PY'
import struct; d=open('build/smolos-5.4-xp.img','rb').read(512)
print('pack at byte', struct.unpack('<II', d[438:446]))   # (1048576, size)
PY
```

## 2c. Network daemons and the crypto (v5.3)

`USER_DAEMONS` (`sshd`, `smbd`) are built from `user/daemons/<name>/`
plus `user/daemons/common/plat_smol.c`, and linked with the crypto in
`lib/crypto` compiled for user space (`build/user/crypto_*.o`). The
kernel links `sha2.c`, `util.c`, `pbkdf2.c` and `md4.c` from the same
folder (`build/kcrypto_*.o`). `lib/crypto/openssh/` must stay byte-for-
byte the files of the signed openssh-9.9p2 tarball; its README lists
their checksums.

```bash
# crypto vectors (host)
gcc -O2 -DSMOL_HOST_TEST -Ilib/crypto/compat -Ilib/crypto/openssh -Ilib/crypto/smol \
    tools/test_crypto.c lib/crypto/openssh/*.c lib/crypto/openssh/openbsd-compat/{sha2,md5}.c \
    lib/crypto/smol/*.c -o build/test_crypto && build/test_crypto     # 24 checks, 0 failed
```

The daemons also build on Linux against `tools/daemon_host.c` for
testing with the real `ssh` and `smbclient` (see
`NOTES_FROM_LAST_AI.md`, "v5.1 addendum").

## 2c'. SFTP and scp (v5.3)

`user/daemons/sshd/sftp.c` (SFTP subsystem) and `scp.c` (classic scp)
are part of sshd. Host checks with the real OpenSSH clients and the
fuzzer:

```bash
bash tools/test_sftp.sh                  # 107 checks in v5.4 (64 in v5.3), 0 failed (ASan/UBSan)
gcc -O1 -g -fsanitize=address,undefined -DSMOL_HOST_TEST -Iuser/daemons/common \
    -Iuser/daemons/sshd tools/fuzz_xfer.c user/daemons/sshd/sftp.c \
    user/daemons/sshd/scp.c tools/daemon_host.c -o build/fuzz_xfer
build/fuzz_xfer /tmp/fx 500000 1         # "no crash, C:\system untouched"
```

## 2c''. Accounts, file sharing and the other host tests (v5.4)

```bash
bash tools/test_sftp.sh                  # 107 checks, two accounts (ASan/UBSan)
bash tools/test_smb.sh                   # 50 checks: three accounts, smbclient, fuzz_smbd.py as a Standard user
gcc -O1 -g -fsanitize=address,undefined -Isrc/kernel tools/test_access.c src/kernel/acc.c -o build/test_access
build/test_access 2000000 7              # 4000931 checks, 0 failed
gcc -O1 -g -fsanitize=address,undefined -Isrc/kernel tools/test_users.c -lz -o build/test_users
build/test_users 3000000 99              # users.cfg parser vs a reference parser
gcc -O1 -g -fsanitize=address,undefined -Iinclude -Isrc/kernel tools/fuzz_fat32.c -o build/fuzz_fat32
build/fuzz_fat32 20000 77                # damaged FAT32 volumes: 0 hangs
gcc -O1 -g -fsanitize=address,undefined -Iinclude -Isrc/kernel tools/fuzz_netproto.c -o build/fuzz_netproto
build/fuzz_netproto 2000000 3            # + SYN flood and reset checks
```

`tools/run_regression.sh OUT` runs the 19 QEMU suites; `webpages` needs
node with the `playwright` package (`npm root -g`) and Chromium,
`pihole` needs the Pi-hole build (section 5).

## 2d. TLS, pictures and the browser (v5.3)

BearSSL (`lib/bearssl`) is compiled for user space into
`build/user/libbearssl.a` (flags `BEARSSL_DEFS` in the Makefile: no OS
random source, no OS clock, no SSE/AES-NI code). The browser
(`user/browser/*.c`) and every daemon link it; `--gc-sections` keeps only
what a program calls. `user/browser/roots.c` is generated from
`lib/certs/cacert.pem` and is part of the snapshot; regenerate it with
`sh tools/gen_trust_anchors.sh` (builds BearSSL's `brssl` on the host).

```bash
sh tools/test_browser.sh                 # host build (ASan/UBSan) + 83 unit checks
build/host_browser fetch http://example.com/     # load and print a page
```

## 3. Regenerating the artwork (optional)

```bash
pip install pillow
python3 tools/gen_wallpaper.py   # assets/wallpaper-src-rolling-hills.jpg -> src/kernel/asset_wallpaper.c
python3 tools/gen_icons.py       # procedural icons -> src/kernel/asset_icons.c
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm
```

## 4. Run in QEMU

Install from the CD onto a blank disk, then boot the result:

```bash
make run-cd          # ISO + blank build/install-target.img; Setup: ENTER, A, ENTER
make run-installed   # boots build/install-target.img (first start: account screen)
```

Headless, scripted (what the release was verified with; needs Pillow):

```bash
dd if=/dev/zero of=/tmp/disk.img bs=1M count=32
python3 tools/qemu_drive.py /tmp/disk.img /tmp/p1 tools/qemu_install.txt --cdrom build/smolos.iso --boot d
python3 tools/qemu_drive.py /tmp/disk.img /tmp/p2 tools/qemu_firstboot.txt
python3 tools/qemu_drive.py /tmp/disk.img /tmp/p3 tools/qemu_login.txt
python3 tools/qemu_drive.py build/smolos.img /tmp/p4 tools/qemu_proc.txt   # processes + Crash Test
cmp <(dd if=/tmp/disk.img bs=512 skip=4 count=64 2>/dev/null) build/stage2.bin      # identical
cmp <(dd if=/tmp/disk.img bs=512 count=1 2>/dev/null | head -c 446) <(head -c 446 build/boot.bin)
```

Or run the pre-installed image directly:

```bash
make run          # boots build/smolos-5.4-xp.img as an IDE disk with virtio-net
```

or by hand:

```bash
qemu-system-x86_64 -drive format=raw,file=build/smolos-5.4-xp.img,if=ide \
    -m 1024 -vga std -nic user,model=virtio-net-pci -serial stdio -rtc base=localtime
```

The pre-installed image has no account: press Enter on the Welcome
screen. Control Panel > User Accounts makes accounts (network logins
need a password); the installer's first start asks for the first one.

## 5. Pi-hole flavour from the same tree

```bash
make BUILD=build-pihole PIHOLE=1 CC=gcc LD=ld OBJCOPY=objcopy NM=nm
```

builds `build-pihole/smolos-5.4-pihole.{iso,img}` (572713-byte kernel
built with `-Os`, inside the 574 KiB CD load window; no desktop, no
daemons). It is *not* part of this release folder.
