# SmolOS Server v5.5 — building from source

This folder is a hermetic snapshot (the same tree as `versions/v5.5/`,
the Desktop Edition). Using only the files in this folder you can
rebuild `smolos-server-v5.5.iso`, `.img` and `.sup` from `src/`,
`user/`, `lib/` and the frozen `Makefile`, `include/`, `scripts/`,
`tools/`, `iso_root/` and `assets/`. (`build-server/smolos-5.5-server.*`
is renamed `smolos-server-v5.5.*` here.)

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

`SERVER=1` adds `-DSERVER_BUILD` (the Makefile's `FLAVOUR` is `server`):
the desktop edition's code plus `src/kernel/srv_*.c` (the VM screen's
status page and the serial console), with the web admin
(`user/daemons/webadmind`) in the app pack and on by default, and the
desktop off on the VM screen. The web admin's pages
(`user/daemons/webadmind/ui/`) are compiled into `ui_assets.c` by
`tools/gen_webui.py` (done by `make`; the generated file is part of the
snapshot). `BUILD=build-server` keeps its objects apart from the
desktop's `build/`.

| File                                   | Size          | What it is                                   |
| -------------------------------------- | ------------- | -------------------------------------------- |
| `build-server/boot.bin`                | 512 B         | MBR / stage1                                 |
| `build-server/stage2.bin`              | 32 KiB        | stage 2 loader                               |
| `build-server/kernel.bin`              | 566 452 B     | the kernel (at most 587 776 B)               |
| `build-server/apps.pak`                | 1 961 248 B   | 36 programs incl. `webadmind`, `sshd`, `smbd`, `httpsd`, `browser` |
| `build-server/smolos-5.5-server.img`   | **16 MiB**    | pre-installed disk, FAT32 C: from LBA 6144, not set up yet |
| `build-server/smolos-5.5-server.iso`   | ~2.8 MiB      | installer CD                                 |
| `build-server/smolos-5.5-server.sup`   | ~2.4 MiB      | update file (boot code, stage2, kernel, app pack + SHA-256s; `tools/mkupdate.py`) |

The build prints one harmless `RWX LOAD segment` warning from `ld`.
Checks:

```bash
python3 - <<'PY'
import struct; d=open('build-server/smolos-5.5-server.img','rb').read(512)
print('partition', hex(d[450]), struct.unpack('<II', d[454:462]))   # 0xc (6144, 26624)
print('app pack', struct.unpack('<II', d[438:446]))                   # (1048576, 1961248)
PY
python3 tools/fatls.py build-server/smolos-5.5-server.img 6144 --check
strings build-server/kernel.bin | grep -c 'SmolOS Server'    # >= 1
strings build-server/kernel.bin | grep -ci sinkhole          # 0: no Pi-hole code
```

Built from this folder on 2026-09-24, `make clean` first, the kernel,
stage2, boot sector and app pack are byte-for-byte the released ones.
The kernel embeds the build date (`__DATE__`), and the image and the
update file carry it too: a build on another day differs in those
strings (and, where two dates meet in one kernel, in the addresses of
the strings after them). Always build from clean for a release.

## 3. Tests

Host tests (ASan/UBSan):

```bash
bash tools/test_webadmin.sh 3000        # the web admin: 149 checks + 3000 fuzzed requests
gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Isrc/kernel -Iinclude \
    tools/test_printf.c -o build/test_printf && build/test_printf 5000 11     # ksnprintf
gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -DSMOL_HOST_TEST \
    -Ilib/crypto/compat -Ilib/crypto/openssh -Isrc/kernel tools/test_update.c src/kernel/update_fmt.c \
    lib/crypto/openssh/openbsd-compat/sha2.c lib/crypto/smol/util.c -o build/test_update
build/test_update build-server/smolos-5.5-server.sup server                # the update file checker
bash tools/test_sftp.sh; bash tools/test_smb.sh                            # sshd and smbd with accounts
gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude -Isrc/kernel \
    tools/fuzz_mdns.c -o build/fuzz_mdns && build/fuzz_mdns 2000000 7   # the mDNS responder, 77 checks
gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude -Isrc/kernel \
    tools/test_klog.c -o build/test_klog && build/test_klog              # the kernel log ring, 21 checks
```

QEMU suites (`tools/run_regression.sh OUT server vm lan grow`; they
need node with the `playwright` package, `npm root -g`, and Chromium):

- `server`: the web admin in headless Chromium from setup to sign-out
  (`tools/qemu_server.txt`, `tools/server_ui_check.js`);
- `vm`: the guest agent, the power button, the serial console, no
  serial port, an update installed through the web admin
  (`tools/test_vm.py`);
- `lan`: no DHCP server, mDNS with a name conflict, a DHCP server
  appearing later (`tools/test_lan.py`);
- `grow`: C: over a bigger disk, a power cut in the middle, a forged
  header, the free count, Expand C: in the browser
  (`tools/test_grow.py`, `tools/storage_ui_check.js`).

`tools/run_regression.sh OUT` runs all 25 suites (the desktop's too).

## 4. Run in QEMU

```bash
qemu-system-x86_64 -drive format=raw,file=build-server/smolos-5.5-server.img,if=ide -m 1024 -vga std \
    -nic user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:5000-:5000,hostfwd=tcp:127.0.0.1:5001-:5001 \
    -serial stdio
```

and open `http://127.0.0.1:5000`. More devices (guest agent, serial
socket): `proxmox.md`.
