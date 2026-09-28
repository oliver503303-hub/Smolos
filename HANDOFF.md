# HANDOFF — what to do next in SmolOS

This file is for the next AI session (or person) picking up SmolOS. Read
it first, then `NOTES_FROM_LAST_AI.md` (how the code is organised, one
addendum per release) and `STABILITY.md` (the rules each release
follows). This file is about **what is left to do**.

## server-v5.7 (disks, exFAT, the write cache, Intel VT-x): released

The owner (2026-09-25): "make it bootable with sata, and be able to add
different drives, also make ram cache and make it exfat, make room for
new features my proxmox has a intel cpu but my pc has ryzen which i can
run it on, make it able to run intel pls, Also fix the bugs". Asked how,
the owner chose: on the Ryzen PC, SmolOS runs in a VM (AMD-V, nested);
exFAT everywhere (added disks, C: on new installs, and a button that
converts the C: of a server that is already set up).

Done, in `versions/server-v5.7` (how the code is organised:
`NOTES_FROM_LAST_AI.md`, "server-v5.7 addendum"; the rules:
`STABILITY.md`, "v5.7"; for users: `docs/STORAGE.md`):

- SATA: an AHCI driver and a block layer; the server starts from and
  installs to IDE or SATA disks (the pc and q35 machines), 48-bit LBA,
  disks up to 2 TiB.
- More disks: a volume on each at `C:\Volumes\<name>` (FAT32 or exFAT),
  Storage Manager and `volume` / `df` in the Terminal.
- exFAT: the driver, C: on new servers, Convert C: to exFAT.
- The write cache in RAM (exFAT volumes), with ordered flushes and a
  check at the next start after a power cut.
- Room: the app pack is LZ4-compressed (866 KiB of its 2 MiB region
  free); `kernel.bin` is 545 915 of stage2's 587 776 bytes.
- VM Station on Intel VT-x (`srv_vmx.c`), tested under Bochs only.
- The code review's bugs in VM Station, Container Manager, the web admin
  and `fetch`; deleting a VM's big disk no longer freezes the server.

Next, for the owner to choose:

- **The web admin on Debian** (the owner, 2026-09-28: "explain [the web
  UI] so i can tell my next ai to build it but in linux"):
  `docs/WEBADMIN_LINUX.md` is the full spec (every screen, setting,
  request and security rule, and what each does on Debian), with the
  prompt to give the next AI in its section 0.
- **Run VM Station on the owner's Intel Proxmox** (CPU type `host`,
  `kvm_intel nested=1`): `vm probe` should say `hv=VT-x` and
  `probe=passed`. No real Intel processor has run `srv_vmx.c` yet; if
  anything fails, `vm probe`, `vm show NAME` (`why=`) and the log say
  where.
- **SCSI and VirtIO Block disks**: Proxmox gives new disks SCSI (VirtIO
  SCSI) unless told otherwise; the server sees only IDE and SATA ones.
- **GPT** (disks over 2 TiB), scheduled backups, the owner's own
  packages.
- stage2's window has 41 KiB left for the kernel: a big new feature may
  need stage2 to load a bigger kernel first.

## server-v5.6 (multicore, memory): released — read `docs/SERVER_V56_PLAN.md`

The owner (2026-09-24): **work only on the Server Edition** (the DSM-like
one). The Desktop Edition stays at v5.5 and the Pi-hole edition at
pihole-v2.0: don't build, test, fix or change them. The next release is
`server-v5.6`: up to 8 cores (kernel on core 0, programs and offloaded
work on the others, then the network on its own core), idle cores
sleep, core modes for future VMs, a RAM disk cache, pages on first use,
programs giving memory back, shared code, encrypted swap. A VM manager
and Docker (Linux containers in a Linux VM) come at the very end.

What must keep working through every phase (the owner: "the most
important part"): the VM's screen showing the status page with the web
admin's address, the setup wizard on port 5000, the web desktop on HTTPS
5001. The `server` and `vm` suites check exactly that.

Phase 0 (done): the tests moved to the Server Edition.
`tools/run_regression.sh OUTDIR` runs the Server's suites by default
(`server srvweb vm lan grow srvprog srvmem8g srvnet srvboot srvsmp`; the
Desktop Edition's still run by name); `SMP=N` gives every VM N cores.
`tools/test_srv.py` drives the server without a desktop, over its serial
console and SSH. Programs run without a window when the desktop is off
(their output goes to the log, `log`), and Administrators may `run`
programs over SSH and the serial console. `kernel.bin` is compressed
(`scripts/lz4k.py`, stage2 unpacks it): the kernel may grow past stage2's
575 KiB window. `tools/bench_srv.py` takes performance numbers (the
baseline is in the plan). The new tests found old bugs, fixed: httpsd
gave up after 30 s without network traffic at boot; a program could run
before it was tied to its process (output lost, never reaped); `run` from
a process wrote the arguments to the wrong memory above 1 GiB; a command
that died holding the shell lock froze every shell; every FAT write
walked the file's whole cluster chain (writing a big file took time
growing with the square of its size); a file created in a missing folder
said "disk full".

Phase 1 (done): the cores start and sleep (`src/kernel/srv_smp.c`,
`ap_boot.asm`): the ACPI MADT, at most 8 cores (more are never started),
the local APICs (core 0 in virtual-wire mode: the devices' interrupts
still come through the 8259 PIC to core 0), the local APIC timer
calibrated, a startup page at 0x7000, a TSS per core (`cpu_id()` reads
the core's number back with STR). `cpu`, `cpu ping`, `cpu cores N|all`
in the Terminal; the `srvsmp` suite. The full run passed at 1, 2, 4 and
8 cores; at 2 it found an old bug in `fetch` (a download lost its first
KBs when the first read returned more than 4 KB), fixed.

Phase 2 (done): the scheduler on every core (`task.c`, `spinlock.h`):
ticket spinlocks, an idle task per core, wake-ups between cores, tasks
that move between cores (`task_hop`), ending a task another core runs, a
timer on each core only while it has work, the kernel log from any core,
a panic that stops the other cores; `cpu selftest`; host tests under
ThreadSanitizer. Read `STABILITY.md`, "v5.6", before touching any of it:
what may run on which core, the lock order, the lock that crosses a
switch.

Phase 3 (done): programs run on the other cores and move to core 0 for a
system call and back ("the hop", `task_hop`); the TLB shootdown; ending
a program another core runs; idle cores taking over programs that wait;
the password hash (PBKDF2) on an idle core.

Phase 4 (done): with 2 or more cores the network (the card, TCP/IP,
sockets, mDNS) runs on core 1 only; network functions other code calls
start with a gate (`net_own.h`) that moves the caller there. The I/O APIC
sends the card's interrupts to core 1 and the rest to core 0.

Phase 5 (done): core modes (kernel, shared, reserved for virtual
machines), homes by role (web admin, HTTPS hosting, SSH, file sharing,
background work, programs), `C:\system\cpu.cfg` (`cores=`, `reserve=`,
`net=`, `ioapic=`, `pin.NAME=`), Control Panel > Hardware & Power >
Processor, Info Center > Processor, a graph per core in Resource Monitor.
`cores=1` behaves as v5.5.

Phase 6 (done): the disk cache (`srv_bcache.c`), pages on first use,
pointer checks that pin, commit, shared code (`pak.c`), `free()` giving
memory back (`SYS_MDISCARD`), the encrypted swap file (`srv_swap.c`),
`mem`, `swap`, `cache`, Info Center > Memory.

Phase 7 (done): the release `versions/server-v5.6`. The full runs found
and fixed: a stale build (a struct grown in a header, objects that did
not see it: the Server build now tracks headers, `-MMD -MP`), a
scheduler weakness at 8 cores (two programs borrowed by one core shared
it for good while other cores idled: `stealable` in `task.c`), a pin
that did not move a program that was on core 0 for a page (`isr.c`: a
pinned program goes home after a fault), kernel log lines and programs'
lines mixed on the serial port (`serial.c`: a piece goes out with
interrupts off while the port takes bytes at once), and a race in `cpu
selftest`'s page-move test on a busy host.

After the release (the commits after `server-v5.6`): **VM Station** and
**Container Manager**, read `docs/VM_STATION.md`. Virtual machines
(64-bit Linux started directly, AMD SVM with nested paging) run on the
cores kept free for them (`cpu set reserve=N`); their disks are files in
`C:\system\vms\NAME\`, read and written directly while the VM runs (the
files are pinned meanwhile); a network card bridged to the server's; a
serial console in the web admin. Container Manager runs Docker in an
Alpine VM it downloads and checks by SHA-256, driven by an agent on the
VM's second serial port. Tests: `tools/test_vmstation.py` (47 checks),
`tools/test_containers.py` (28), both by name in `run_regression.sh`
(`vmstation`, `containers`: they need `-cpu EPYC` and time). Before any
change there, read `HANDOFF_CHECK.md` (what to check, and how).

Also after the release: **the app pack is compressed** (Server Edition
only). Its region between LBA 2048 and 6144 had 27 KiB left; every program
is now stored LZ4-compressed (`tools/mkpak.py --lz4`, unpacked at boot by
`pak.c` with `srv_lz4.c`): 1 202 176 of the region's 2 097 152 bytes. The
disk layout and the pack's header stay, so a server-v5.6 installs the new
pack with a normal update file; `tools/test_srv_upgrade.py` (the
`srvupgrade` suite) does exactly that. See `NOTES_FROM_LAST_AI.md`, "The
app pack compressed".

## Where things stood (2026-09-24, v5.5)

**v5.5 is the Server Edition** (below): built overnight from the owner's
20 answers, stages 1–9 of `docs/SERVER_PLAN.md`, with the differences
from the plan listed in its "Status (v5.5)" table. It is released as a
new line, `versions/server-v5.5/` (one flavour per folder); the Desktop
Edition from the same tree is `versions/v5.5/`. Not done from the
answers: **extra virtual disks as volumes** (answer 18, second half; the
FAT32 driver serves one volume) — the obvious next piece of Server work
if the owner wants it. Everything else in the table below is built and
tested (`STABILITY.md`, "v5.5").

Small things noticed and left for later:

- Update files are not signed; a signing key and a check would be the
  next step if updates are ever downloaded instead of uploaded.
- sshd serves every connection from one process: a long command in one
  SSH session (a big `copy`) delays the other sessions until it ends.

The owner asked for a security check of the new code (2026-09-24). What
it found and fixed is in `STABILITY.md` ("The owner's security check"):
mDNS (link-only, rate limits, RFC conflict handling), forged kernel log
lines, a guest-agent freeze deadlock, the time client taking any packet,
the shell lock held by long copies, and the web admin's cookie, Origin
and Terminal handling.

## Where things stood (2026-09-23, v5.4)

The owner asked for five things, in this order, **each one tested
properly** before moving on:

| # | Item | State |
| - | ---- | ----- |
| 1 | Web browser | **done** — v5.2 (`user/browser`) |
| 2 | HTTPS / TLS: browser + web server https mode | **done** — v5.2 (BearSSL, `user/daemons/httpsd`) |
| 3 | SFTP / scp over SSH | **done** — v5.3 (`user/daemons/sshd/sftp.c`, `scp.c`) |
| 4 | User accounts and permissions | **done** — v5.4 (see `NOTES_FROM_LAST_AI.md`, v5.4 addendum) |
| 5 | Drivers: sound, USB, AHCI | **later** — only when the owner asks; see below |

Then the owner asked for a security audit of the whole OS and for the
web pages SmolOS serves on the LAN to work properly in real browsers:
both are in v5.4 (`STABILITY.md`, "v5.4").

**Now: the Server edition** (the owner's words: "a QEMU server OS: boot
it as a new VM, go to its IP and set it up from there, just like
Synology DSM, but as a server, not a NAS"). The owner answered 20
questions; the plan built from them is `docs/SERVER_PLAN.md`:

| # | Question | Owner's answer |
| - | -------- | -------------- |
| 1 | How it boots | Headless by default; the desktop can be switched on later from the web UI |
| 2 | Finding it | DHCP; the IP on the VM console; a `.local` name (mDNS); a fixed fallback IP without DHCP |
| 3 | Protecting first setup | No code: the first visitor sets it up |
| 4 | HTTP / HTTPS | HTTP for setup, HTTPS afterwards |
| 5 | Ports | 5000 / 5001, like DSM |
| 6 | Setup wizard | "Just like what DSM would say" |
| 7 | Who may log in | Administrators only |
| 8 | Look | A DSM-like desktop in the browser |
| 9 | Dashboard | Status, live graphs and logs |
| 10 | What it controls | "Every single small setting, the admin UI controls the whole machine" |
| 11 | Files | A full File Station |
| 12 | Command line | A web terminal for Administrators |
| 13 | Package Center | Built-in services as apps now; your own programs later |
| 14 | Updates | Upload an update file |
| 15 | Backup | Export / import settings now; scheduled backups later |
| 16 | Phones | Desktop browsers only |
| 17 | VM support | ACPI shutdown, QEMU guest agent and serial console |
| 18 | Storage | Grow C: into a bigger virtual disk, and extra data disks |
| 19 | Order | Release v5.4 first, then build this (overnight, without stopping, checking for bugs, making it look like DSM, screenshots in the chat) |
| 20 | Delivery | A written plan first (`docs/SERVER_PLAN.md`) |

**Never work on the Pi-hole edition** (the owner, 2026-09-24: "Never do the pihole, forget about it"), **nor on the Desktop Edition** (the owner, later that day: "work only on this fake dsm edition, dont worry about pihole and desktop edition, dont work on them anymore").
It is frozen as it is: do not build, test, fix or change it, and do not
bring it up. Shared code may keep its `#ifdef PIHOLE_BUILD` lines as
they are; `tools/run_regression.sh` no longer runs the `pihole` suite
by default.

Branch: `claude/modest-turing-masnrh` (PRs #45, #46 merged into `main`).
Releases are in `versions/v5.2/` … `versions/v5.5/` (Desktop) and
`versions/server-v5.5/` (the Server line, one flavour per folder as
`versions/AGENTS.md` asks).

## Standing rules from the owner (do not break these)

- **Network services are OFF by default** ("for safety reasons"). Every
  new server or listener starts off and is switched on in Control Panel
  / Network Services.
- The OS stays **visible on LAN scans** (it answers ICMP ping).
- **Several cores only in the Server Edition** (v5.6, asked for by the
  owner); with `cores=1` it behaves as v5.5. The Desktop Edition stays
  single-CPU.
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
- **Never work on the Pi-hole edition or the Desktop Edition**: only the Server Edition (the owner, 2026-09-24). Every
  kernel must stay **≤ 587 776 bytes** (stage2 loads at most 574 KiB):
  the Server Edition's kernel is 553 KiB in v5.5, the desktop's 542 KiB.
  v5.6: the Server kernel is 653 KiB, stored LZ4-compressed as 415 KiB
  (`kernel.bin`, which is what must fit; stage2 unpacks it).

## How to build and test (everything is in the repo)

```sh
# desktop edition -> build/smolos.img (16 MiB disk), build/smolos.iso (installer CD)
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm -j8
# v5.5: Server edition -> build-server/smolos-5.5-server.img and the update file smolos-5.5-server.sup
make CC=gcc LD=ld OBJCOPY=objcopy NM=nm BUILD=build-server SERVER=1 -j8
# after changing a header: make clean for the desktop build; the Server build tracks headers (v5.6: -MMD -MP)

bash tools/run_regression.sh OUTDIR        # v5.6: the Server's 13 suites by default (the desktop's by name), writes OUTDIR/summary.txt
SMP=4 bash tools/run_regression.sh OUTDIR  # v5.6: every VM with 4 cores (1, 2, 4, 8 were run for the release)
bash tools/run_regression.sh OUTDIR ssh sftp   # just some suites
sh tools/test_browser.sh                   # browser code on Linux, ASan: 88 checks
bash tools/test_sftp.sh                    # sftp/scp against real OpenSSH clients, ASan: 107 checks
bash tools/test_smb.sh                     # file sharing against real smbclient, ASan: 50 checks
bash tools/test_webadmin.sh                # v5.5: the web admin on Linux, ASan: 149 checks + HTTP fuzzer (needs the Server build's .sup)
# rules, parsers and fuzzers (build lines at the top of each file):
#   tools/test_access.c tools/test_users.c tools/fuzz_xfer.c tools/fuzz_fat32.c tools/fuzz_netproto.c
#   v5.5: tools/test_printf.c (ksnprintf) tools/test_update.c (update files; argument: build-server/*.sup server)
#         tools/fuzz_mdns.c (the mDNS responder) tools/test_klog.c (the kernel log ring)
#   v5.6: tools/test_spinlock.c, tools/test_klog_mt.c (ThreadSanitizer: the spinlock and the
#         kernel log from 8 threads at once); tools/test_printf.c also checks kprintf's pieces
#   after v5.6: tools/test_lz4.c (the app pack's LZ4 unpacker; argument: build-server)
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
4. Clean rebuild (desktop + Server), run **all** tests, including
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

## Item 4 — user accounts and permissions (done in v5.4)

Done as suggested here: several accounts (Administrator / Standard) in
`C:\system\users.cfg`, homes `C:\Users\<name>`, a Welcome screen
with Log Off, and path rules enforced by the kernel for every file
access (desktop, Terminal, programs, SSH/SFTP/scp, file sharing). Where
the code is and how it is tested: `NOTES_FROM_LAST_AI.md`, v5.4
addendum; the rules and their reasons: `STABILITY.md`, "v5.4".

## Item 5 — drivers: sound, USB, AHCI (when the owner asks)

Only the legacy devices exist today: IDE disk + ATAPI CD
(`src/kernel/ata.c`, `atapi.c`), PS/2 keyboard/mouse, PC speaker
(`pcspk.c`), virtio-net (`net.c`), PCI enumeration (`pci.c`, and the
PCI Inspector app). QEMU can emulate all of the new ones, so each can
be tested headless:

- **AHCI (SATA disk)** (done in server-v5.7: `srv_ahci.c`, `srv_bdev.c`,
  `tools/test_sata.py`): `-device ahci,id=ahci -drive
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
