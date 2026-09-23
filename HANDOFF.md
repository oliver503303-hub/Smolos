# HANDOFF — what to do next in SmolOS

This file is for the next AI session (or person) picking up SmolOS. Read
it first, then `NOTES_FROM_LAST_AI.md` (how the code is organised, one
addendum per release) and `STABILITY.md` (the rules each release
follows). This file is about **what is left to do**.

## Where things stand (2026-09-23)

The owner asked for five things, in this order, **each one tested
properly** before moving on:

| # | Item | State |
| - | ---- | ----- |
| 1 | Web browser | **done** — v5.2 (`user/browser`) |
| 2 | HTTPS / TLS: browser + web server https mode | **done** — v5.2 (BearSSL, `user/daemons/httpsd`) |
| 3 | SFTP / scp over SSH | **done** — v5.3 (`user/daemons/sshd/sftp.c`, `scp.c`) |
| 4 | User accounts and permissions | **to do** — see below |
| 5 | Drivers: sound, USB, AHCI | **to do** — see below |

v5.2 is merged into `main` (PR #43). v5.3 is on branch
`claude/pensive-davinci-ufeepd`, draft PR #44 ("v5.3: file transfer
over SSH"). If #44 is merged when you start, begin a new branch from
`main`; otherwise continue on that branch.
Releases are in `versions/v5.2/` and `versions/v5.3/`.

## Standing rules from the owner (do not break these)

- **Network services are OFF by default** ("for safety reasons"). Every
  new server or listener starts off and is switched on in Control Panel
  / Network Services.
- The OS stays **visible on LAN scans** (it answers ICMP ping).
- **No multicore / SMP.** Stay single-CPU.
- **Crypto and protocol code comes "from somewhere proven"**, copied
  unchanged, never written by hand: OpenSSH 9.9p2 files in
  `lib/crypto/openssh`, BearSSL in `lib/bearssl`, stb_image in
  `lib/stb`. Never edit those folders; adapt in `lib/crypto/compat` or
  in our own code.
- **Never ship the build machine's CA certificates.** `/etc/ssl/certs`
  and `/usr/local/share/ca-certificates` in this sandbox hold
  TLS-intercepting proxy CAs. The only CA list is
  `lib/certs/cacert.pem` (curl's Mozilla bundle, checksum in
  `lib/certs/README.txt`). `/root/.ccr/ca-bundle.crt` may be used by
  host-side test tools only, never copied into the repo or an image.
- Be honest about limits in docs and to the user (for example: BearSSL
  is TLS 1.2 only, there is no TLS 1.3).
- Don't spend effort on the Pi-hole edition, but it must still build
  and fit: its kernel must stay **≤ 587 776 bytes** (it is 572 009 in v5.3).

## How to build and test (everything is in the repo)

```sh
# desktop edition -> build/smolos.img (16 MiB disk), build/smolos.iso (installer CD)
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm -j8
# Pi-hole edition (size check only)
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm BUILD=build-pihole PIHOLE=1
# after changing a header: rm -f build/*.o build-pihole/*.o (and rm -rf build/user for user headers)

bash tools/run_regression.sh OUTDIR        # all 16 QEMU suites, writes OUTDIR/summary.txt
bash tools/run_regression.sh OUTDIR ssh sftp   # just some suites
sh tools/test_browser.sh                   # browser code on Linux, ASan: 83 checks
bash tools/test_sftp.sh                    # sftp/scp against real OpenSSH clients, ASan: 64 checks
```

- QEMU scripts are `tools/qemu_*.txt`, run by `tools/qemu_drive.py`
  (keys, mouse, screenshots, `wait` on the serial log, `host` commands).
  Copy an existing script as a starting point; `tools/run_regression.sh`
  shows how each suite prepares its disk image (`tools/fatput.py`) and
  checks results (including reading files back with `tools/fat32.py`).
- The Start menu grows upward: adding a pinned item moves every item,
  and many scripts click the Terminal at (100,422). Do not add rows.
- Network daemons are ring-3 programs in `user/daemons/`; the same
  sources build on Linux with `tools/daemon_host.c` so they can be run
  against real clients and fuzzed with ASan before running in QEMU.
  Do that for anything that parses input from the network or a disk.
- File-system rule learned the hard way (v5.3): nothing outside
  `src/kernel/vfs.c` calls `fat_*`, and nothing in `vfs.c` calls
  `fat_*` without `vlock()`. The sector cache is shared, and the ATA
  driver yields while it waits. Item 4's permission checks belong in
  `vfs.c` / the syscall layer, under the same lock.

## How to release (every item ends with a release)

1. Bump `include/smolos/version.h` (5.3 → 5.4 → 5.5).
2. Add an entry at the top of `iso_root/CHANGELOG.TXT`, then
   `python3 tools/gen_setupdocs.py`.
3. Add a section to `STABILITY.md` and an addendum to
   `NOTES_FROM_LAST_AI.md`; update `README.md` (title line, intro
   paragraph, feature list, "how to use").
4. Clean rebuild (desktop + Pi-hole), run **all** tests, including
   `bash tools/run_regression.sh` with every suite passing.
5. Make the immutable folder `versions/vX.Y/`: `smolos-xp-vX.Y.iso` and
   `.img`, a source snapshot (`src include user lib scripts iso_root
   assets tools Makefile`, no `__pycache__`), `README.md BUILD.md
   changes.md specs.md proxmox.md` (copy the previous version's and
   update the numbers), `screenshots/` from the QEMU runs. `changes.md`
   ends with a "Verified for this release" table of the tests that ran.
6. Add a row to `versions/VERSIONS.md` (don't edit old rows).
7. Commit (end the message with the attribution lines the session
   gives you), push to the branch, keep the draft PR up to date.

## Item 4 — user accounts and permissions (next)

Today SmolOS has **one account**, made by Setup and stored in
`C:\system\setup.cfg` (`src/kernel/setup.c`: `setup_account_name()`,
`setup_check_password()`, PBKDF2-SHA256 record
`pbkdf2-sha256$iter$salt$key`). The login screen is `do_login()` in
`src/kernel/kernel.c`. Everything that logs in (desktop, sshd via
`SYS_AUTH`, smbd with its own NT-hash password in
`C:\system\smb\smb.cfg`) acts as that one owner, and nothing in the
file system checks permissions. Most apps (Explorer, Terminal,
Notepad, Control Panel) run **inside the kernel** (`src/kernel/app_*.c`),
while other programs are ring-3 processes (`src/kernel/proc.c`).

What "accounts and permissions" should mean here (a suggested design;
the point is that it is enforced by the kernel and tested):

- **Several accounts**, each *Administrator* or *Standard*, in one file
  (for example `C:\system\users.cfg`, PBKDF2 records like today's).
  Upgrade path: the existing Setup account becomes the first
  Administrator; old images must keep working (there is already an
  upgrade of old password records to learn from, and
  `tools/fatput.py --account / --legacy-account` for tests).
- **Login screen** picks the user (list or typed name); a wrong
  password still takes time; **Log off / switch user** from the Start
  menu.
- **Home folders** `C:\Users\<name>` (Documents, Desktop, Downloads);
  a Standard user can write only in their own home, `C:\www` if
  allowed, and shared places you define. `C:\system` is
  Administrator-only (some files, like password records, not even
  readable by them through normal file calls). Other users' homes are
  private.
- **Enforced by the kernel**, not the apps: the session (and every
  process it starts) carries the user; the file-system facade
  (`src/kernel/fs.c` / `vfs.c`) checks each open / create / delete /
  rename / list against the rules. FAT32 has no ACLs, so the rules are
  path-based and live in code (or a small admin-only rules file). Do
  not rely on the FAT read-only bit.
- **Admin-only actions**: Control Panel pages that change the system
  (network services, web hosting, file sharing, remote shell, user
  accounts), `services ... on|off`, installing, setting the time.
  Standard users see them read-only or get "Ask an administrator".
- **Control Panel > User Accounts**: add / remove users, change
  password, change type; you cannot remove or demote the last
  Administrator.
- **Network logins use the same accounts**: sshd (shell, sftp, scp)
  and smbd log in as that user and get that user's permissions. Their
  file access must go through the same checks (sshd and smbd call the
  kernel through `plat_smol.c`; make the kernel enforce the rules for
  the calling process, and keep `xfer_path()` / smbd's `hidden()` as an
  extra layer). SMB needs an NT hash per user: keep a separate sharing
  password per user, as today.
- **Tests**: host unit tests for the rule checker (every path and
  operation, `..`, case, trailing dots, `C:\SYSTEM~1`-style aliases);
  QEMU suites for making users, logging in as each, Standard users
  being refused (desktop, Terminal, ssh, sftp, smb), admin actions,
  the upgrade of an old single-account image, the installer. All
  existing suites must still pass (they log in as the Setup account,
  which becomes an Administrator).

## Item 5 — drivers: sound, USB, AHCI (after item 4)

Only the legacy devices exist today: IDE disk + ATAPI CD
(`src/kernel/ata.c`, `atapi.c`), PS/2 keyboard/mouse, PC speaker
(`pcspk.c`), virtio-net (`net.c`), PCI enumeration (`pci.c`, and the
PCI Inspector app). QEMU can emulate all of the new ones, so each can
be tested headless:

- **AHCI (SATA disk)**: `-device ahci,id=ahci -drive
  id=d0,file=IMG,if=none,format=raw -device ide-hd,drive=d0,bus=ahci.0`.
  Read and write sectors through the HBA (one port, command list, FIS,
  PRDT, polling or MSI/legacy IRQ), and put FAT32/VFS on top of
  whichever disk is present. The boot loader and Setup must also work
  when the disk is on AHCI (the BIOS still boots it), so installing to
  an AHCI disk is part of the test. Keep IDE working.
- **USB**: an xHCI controller (`-device qemu-xhci`) is the modern
  choice; EHCI/UHCI are older. Minimum useful set: the controller,
  device enumeration, **HID keyboard and mouse** (boot protocol:
  `-device usb-kbd -device usb-mouse` or `usb-tablet`), and ideally
  **mass storage** (bulk-only SCSI, `-device usb-storage`) mounted as a
  second drive. Must survive unplug (`device_del` over QMP) without
  crashing. PS/2 must keep working.
- **Sound**: Intel HDA (`-device intel-hda -device hda-duplex`) or
  AC'97 (`-device AC97`); AC'97 is simpler, HDA is what modern
  hypervisors and Proxmox default to. Playback of 16-bit PCM from a
  ring buffer with IRQs, a system call for programs to play sound, a
  volume setting (there is a Volume app already, `app_volume.c`), and
  the Music Box app using it. Test headless with
  `-audiodev wav,id=snd,path=out.wav` and check the recorded WAV on
  the host (frequency, length, not silent).
- For each: log what was found in the serial log, show it in the PCI
  Inspector / System Information, fall back cleanly when the device is
  missing, fuzz-ish tests for descriptor parsing (USB descriptors come
  from devices: treat them as untrusted input), a QEMU suite in
  `tools/run_regression.sh`, and all old suites passing.
- Update `versions/*/proxmox.md` with the VM settings each driver
  supports.

## Test standards the owner expects

"Make sure to test it properly": every feature gets host tests with
sanitizers where the code can run on Linux, fuzzing for anything that
parses outside input, and a QEMU suite with screenshots that runs in
`tools/run_regression.sh`. Report numbers honestly (checks passed,
iterations fuzzed, suites passed) in `changes.md`. When a QEMU test
finds a bug the host tests missed, add a host test that reproduces it
(v5.3 example: `SMOL_SLOW_SEND` in `tools/daemon_host.c`).
