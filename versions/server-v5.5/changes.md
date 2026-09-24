# SmolOS Server v5.5 — changes

The first release of the **Server Edition** (the owner's "QEMU server
OS, set up from its IP like Synology DSM", built from their 20 answers:
`docs/SERVER_PLAN.md`), plus fixes to shared code that its tests found.
It started from the Desktop Edition v5.4; the Desktop Edition v5.5
(`versions/v5.5/`) is built from the same tree.

## The Server Edition

`make BUILD=build-server SERVER=1`: the desktop edition's code (so every
program, service and permission rule of v5.4), started differently.

### Finding it and setting it up

- **The VM screen** (`srv_console.c`) shows a status page instead of the
  desktop: the address to open (`http://<address>:5000` and
  `http://<name>.local:5000`), the server name, the network (and where
  the address came from), the web admin's state, uptime, CPU and
  memory. The desktop can be turned on (Hardware & Power); text mode
  works too.
- **Network** (`netcfg.c`, `C:\system\network.cfg`, `net` command): DHCP
  or a fixed address; without a DHCP answer, the fallback address
  `192.168.1.250/24` after 60 s (DHCP keeps asking and wins when a
  server appears); **mDNS** (`mdns.c`): `<server name>.local`, probed
  and announced as RFC 6762 says (a name another computer uses becomes
  `-2`, `-3`...), multicast, unicast-response and legacy unicast
  questions.
- **The web admin** (`user/daemons/webadmind`, on by default in this
  edition only): HTTP on 5000 for the setup, then HTTPS on 5001
  (BearSSL, TLS 1.2, a certificate it makes itself; compare the
  fingerprint in Control Panel > Security). The first visitor sets the
  server up in a DSM-like wizard (welcome, the Administrator account
  with a strength bar, update options, recommended packages, ready);
  after that the wizard can never come back, plain HTTP only redirects,
  and only Administrators can sign in.
- **Sessions**: a random token in an `HttpOnly; Secure; SameSite=Strict`
  cookie tied to the address, a CSRF token on every change, Origin and
  Host checks (DNS rebinding), a pause after failed sign-ins (per
  address), sessions ending after idle time (Login Portal). Everything
  the web admin does for you it does as your account (`plat_become`),
  so the kernel's permission rules apply as on the desktop.

### The web desktop

A top bar (main menu, a button per window, notifications, the user menu
with Sign out / Restart / Shut down, a clock), a wallpaper with icons,
windows that move, resize, minimise, maximise and close, widgets
(System Health, Resource Monitor, Storage), and the apps:

- **Control Panel**: User & Group (accounts, types, passwords, sharing
  passwords, who may edit the web site), File Services (SMB share,
  read-only, signing, connections), Terminal & SSH (SSH, its port,
  password logins, sessions; **the serial console**), Network (DHCP or
  fixed, gateway, DNS, fallback, mDNS), Security (certificate, a new
  one; answering ping), Login Portal (ports, redirect, session time,
  sign-in attempts and pause, extra host names), Regional Options (time
  zone, NTP, the clock by hand), Hardware & Power (the desktop on the VM
  screen; **the QEMU guest agent**; restart, shut down), **Update &
  Restore** (manual update; export / import of all settings), Web
  Station (the web site and its HTTPS side), Info Center.
- **File Station** (list, upload with progress and large files
  streamed, download, new folder, copy, move, rename, delete, as the
  signed-in account), **Terminal** (the SmolOS Terminal's commands),
  **Resource Monitor** (live CPU, memory, network, disk), **Log Center**
  (the kernel and service logs, filter and search), **Package Center**
  (the built-in services; all off until run), **Storage Manager** (the
  disk, C:, **Expand C:**), **Help**.

### As a virtual machine

- **ACPI power button** (`acpi.c`): Proxmox's Shutdown, `virsh
  shutdown` and QMP `system_powerdown` start the clean shutdown
  (services and programs stop, C: is put away, power off).
- **QEMU guest agent** (`qga.c`): a polled virtio-serial driver for the
  port `org.qemu.guest_agent.0`. Answers sync, ping, info, OS info, host
  name, network interfaces (what Proxmox shows as the VM's IP), time,
  time zone, file systems, vCPUs, users, **fsfreeze** (a real freeze:
  the file operation in progress ends and no other starts until the
  thaw, for consistent backups; thawed after 60 s at the latest and
  before a shutdown), fstrim, shutdown/reboot. It never runs programs,
  reads or writes files or sets passwords. Can be switched off.
- **Serial console** (`srv_serial.c`): Enter on COM1 (Proxmox:
  Console > xterm.js with a serial port) gives a sign-in prompt;
  Administrators with a password get the Terminal's commands, with
  history and line editing. The kernel log stays off the port during a
  session (still in memory: `log`, Log Center). A wrong password costs
  2 s, five in a row 30 s; 15 idle minutes sign out; the history is
  wiped at sign-out. Can be switched off.

### Updates

- **Update files** (`tools/mkupdate.py`, made by `make` next to each
  image: `smolos-5.5-server.sup`, `smolos-5.5-xp.sup`): the boot code,
  stage2, the kernel and the app pack after a header with SHA-256s of
  itself and the payload.
- The kernel checks a file completely before writing anything
  (`update_fmt.c`, also built on the host): magic, format, both
  SHA-256s, sizes against the disk layout, the edition, the boot
  signature, the kernel's own header and CRC-32 (what stage2 checks),
  the app pack's header, bounds and CRC-32s (what the boot checks).
  `update apply` then writes stage2, the kernel and the pack, reads each
  back, and last the MBR's boot code and pack fields (the partition
  table and C: are not touched).
- In the web admin: Update & Restore > Manual update... uploads the file
  with a progress bar, shows its version, build and size with a
  snapshot reminder, and after "Update now" installs it and restarts.
  In a Terminal (both editions): `update check [file]`, `update apply
  [file]`.
- Update files are **not signed**: the SHA-256 finds a damaged or cut
  file, not who made it; only Administrators can install one.

### Storage

- **C: grows into a bigger disk** (`vfs_grow.c`): a new server does it
  by itself at its first start; a set-up one when an Administrator asks
  (Storage Manager > Expand C:, or `disk grow`; done at the next
  restart, before any service starts). FAT32 cannot be stretched, so
  every folder and file (with its time) is copied into an archive at the
  far end of the disk (SHA-256, read back), C: is formatted over the
  whole disk (4 KiB clusters above 256 MiB), the partition table
  updated, and everything written back and compared. A header in the
  disk's last sector (never part of C:) marks the archive: a power cut
  in the middle is finished at the next start. Limits: 256 MiB of files,
  C: up to 128 GiB (the IDE driver's 28-bit addresses).
- `disk` command (the disk and C: for Storage Manager).
- Not done: extra virtual disks as volumes (the FAT32 driver serves one
  volume); Storage Manager says so.

### Kernel additions behind all this

`SYS_ACCOUNT` (69), `SYS_STATS` (70), `SYS_KLOG` (71, Administrators); a
64 KiB kernel log ring; disk and network counters; the clean shutdown
(`shutdown.c`); Terminal commands `hostname <name>`, `net`, `desktop`,
`timezone`, `date set`, `log`, `services restart|config`, `shutdown`,
`restart`, `update`, `disk`; `services.cfg` keys `webadmin`, `serial`,
`qga`, `tz`.

## Fixes to code that shipped before (both editions)

Each found by the new tests; each has a test that fails without it.

- **`ksnprintf` froze on text longer than its buffer** (since v1.2):
  its `EMIT(*fmt++)` skipped its argument once the buffer was full, so
  the format pointer never moved and the loop ran for billions of
  rounds. A long unknown command in the Terminal, the web terminal or
  SSH froze that shell and, through the shell lock, every other one.
  `tools/test_printf.c` runs the real `ksnprintf` at every buffer size.
  Also: a lone `%` at the end of a format no longer writes a NUL.
- **A restarted network service could lose its port for good.** A dead
  task's slot goes back to the scheduler at its next pass and the next
  spawn may take it; a restart (kill, then spawn) could hand the new
  program the old one's slot, and the old process then looked alive
  for ever: never reaped, its listening socket never closed, the new
  program retrying `listen()` endlessly. Processes now remember their
  task's id. (Seen once in a full regression run under load, on the
  desktop's secure web server.) On the headless Server edition nothing
  reaped ended programs at all (only the desktop's window manager did);
  the screen task reaps now, and a service restart reaps the old
  program before starting the new one.
- **FAT32 free space is remembered across clean restarts**: counting it
  reads the whole FAT under the file-system lock (about a minute on a
  128 GiB C: without KVM, at every start). The FSInfo count is used
  when the volume was put away cleanly (FAT[1]'s clean bit and a
  SmolOS mark only a v5.5 clean shutdown writes); otherwise it is
  counted as before. 128 GiB C:: the web admin answers after 11 s
  instead of about 70 s.
- **Setup never saw an installed system** (v5.4's CD neither): its disk
  probe took only 0 as a successful read, and the disk driver returns
  the number of sectors read. So with the CD left in, the installed
  system did not start after the 10 s countdown (Setup's first screen
  came instead), Repair said there was nothing to repair, and a new
  installation over a C: with files did not ask for F before
  formatting it. `tools/test_upgrade.py` upgrades a v5.4 disk with
  this CD's Repair and checks the guard. (The status bar of that
  "already installed" screen ran past the right edge; it fits now.)

## Found and fixed in the new code before release

- The web admin: a session cookie sent from another address destroyed
  the session (now refused only); a signed overflow in the Host check
  (found by the fuzzer); answers lost to a reset when a request was not
  read to its end (lingering close).
- The guest agent's virtio-serial device shares its interrupt line with
  the network card: without clearing it the boot stopped in an
  interrupt storm.
- The grow header in the disk's last sector was trusted even where C:
  covers that sector (a disk made by Setup): a user able to fill the
  disk could have planted a header and an archive of their own, and
  the next start would have replaced C: with it. Now a header is read
  only when C: ends before it (test case `forged`).
- The serial console kept its line history after a sign-out: the next
  Administrator could press Up and read the previous one's commands.
  Wiped at sign-out now.
- `guest-fsfreeze-freeze` answered but froze nothing; it takes the file
  system's lock now (a real freeze, thawed after 60 s at the latest).
- Installed from its CD, the server was called SMOLOS-PC (the desktop's
  default) and answered as `smolos-pc.local` instead of
  `smolos.local`; Setup's last screen said the first start asks for a
  name and a password on the screen. Its CD now names it SmolOS and
  says to open the address in a web browser (`tools/test_vm.py` installs
  the server from its CD).

## Security check before release

The owner asked for a security check of the new code. The web admin
(request parsing, sessions, CSRF and Origin checks, sign-in pauses,
File Station, uploads, settings import, the web terminal, updates), its
pages (no HTML from data reaches the page; the Content-Security-Policy
allows only the page's own scripts) and the kernel's additions (the
status screen, the serial console, the guest agent, mDNS, updates, the
grow of C:, the new system calls) were read end to end; the HTTP fuzzer
ran 30 000 requests against the real daemon (ASan/UBSan, no report).
No memory-safety bug and no way for a Standard user to gain rights
was found. Found and fixed:

- **mDNS answered anyone, and fast** (found by the new
  `tools/fuzz_mdns.c`, which runs the real responder under ASan/UBSan:
  2 000 000 packets, no memory error). A question routed in from another
  network got an answer (RFC 6762 §11: only this link), an answer from
  another network could force a rename, and unicast answers had no rate
  limit, so spoofed questions could make the server send packets at
  someone else. Only packets from this subnet (or 169.254/16) count now,
  and unicast answers are limited to 5 a second.
- **One forged mDNS answer renamed the computer** (`smolos.local` is
  the address the Server's screen gives for its setup). Conflicts now
  follow RFC 6762 §8-9: an answer for our name while we use it only
  makes us probe the name again, and only an answer to that probe gives
  it up (`-2`); two computers probing at once compare the addresses
  they propose (the later one wins, as in other responders); after 15
  conflicts in 10 seconds probes are 5 seconds apart. UDP port 5353 is
  the kernel's now (a program holding it kept `.local` answers off).
  `fuzz_mdns` checks all of it (77 checks).
- **Forged kernel log lines.** Text someone typed could start log lines
  of its own: a line break in a sign-in name (SSH, the web admin), in a
  web server request path (`%0A`) or in a file path in an `[acc] access
  denied` line made a fake `[auth] ... accepted` for the `log` command
  and the Log Center. Control characters in such text show as `?`
  now, and so do those in a program's output; a line another writer
  began is ended first; a program an account started has
  `[app <name>]` in front of each of its lines; a line longer than
  1000 bytes goes on in a new one (a longer one than the reader's
  buffer stalled the Log Center). New host test `tools/test_klog.c`.
- **The guest agent could leave C: frozen.** A second
  `guest-fsfreeze-freeze` (a backup retrying after a lost thaw) waited
  for the lock the first freeze held: the agent hung, and with it the
  60 s thaw, until the power went off. It is refused now, as qemu-ga
  refuses it, and the thaw cannot unlock twice.
- **Anyone on the network could set the clock** while time sync was on
  (older than v5.5): the time client took any UDP packet to its port.
  It now takes only the asked server's answer to its own request (the
  random transmit time it sent comes back, RFC 4330 §5). The `net`
  suite's time server sends two forged answers first.
- **One big copy held up every shell.** `copy` kept the shell lock until
  it was done: a Standard user copying a big file over SSH held up the
  desktop's Terminal, the serial console, the web admin's buttons and
  even the `kill` that could stop it. The copy runs without the lock
  now, and counts in 64 bits (over 2 GiB it overflowed).
- The grow's copy-back reads each record only after checking it lies
  inside the archive (it was safe only because the archive's SHA-256
  had been checked first).
- **The sign-in cookie.** Browsers do not keep cookies of one host apart
  by port: a page on another port of the server's address could set a
  `smolos_sid` with a longer path, which the browser sends first, and
  the Administrator looked signed out; two servers reached through one
  address (port forwards on 127.0.0.1) signed each other out. The
  cookie's name now carries a random tag made at each start, every
  value of it is tried, and the Cookie line is read whole (it was cut
  at 511 bytes). The Origin check compares the port too.
- **The web Terminal** wiped its window whenever the output held a
  "clear screen" escape, such as a file shown with `type`; now only
  `cls` and `clear` do, and escape codes are dropped.
- User & Group's Delete read its "Also delete its folder" box after the
  dialog had closed, so the folder always stayed.
- **Without an IDE disk the server looked healthy**: a SCSI, VirtIO or
  SATA disk (Proxmox's default is SCSI) or a q35 machine leaves C: in
  memory, and there are no programs either (they come from the disk).
  The VM screen now says "No disk found" and what to change; started
  from the CD without a disk, the setup page, System Health, the
  Storage widget and Storage Manager warn that nothing is kept
  (`tools/test_vm.py`: a q35 machine, and the CD without a disk, in
  Chromium).

## What does not work yet

- **Extra virtual disks** as volumes (answer 18, second half): the
  FAT32 driver serves one volume; Storage Manager says so.
- Disks on SCSI, VirtIO Block or SATA: IDE only (28-bit addresses: C:
  up to 128 GiB). A grow carries up to 256 MiB of files and does not
  keep the hidden and read-only attributes.
- Update files are **not signed** (the SHA-256 finds damage, not who
  made the file); only Administrators can install one. The boot area
  is written in place: take a snapshot first.
- Tested under QEMU with the devices Proxmox gives the VM, not on a
  Proxmox host; the web admin was tested in Chromium only (not Firefox
  or Safari), at desktop sizes (not phones, answer 16).
- Scheduled backups (answer 15 says "later"); your own programs in
  Package Center (answer 13 says "later").
- SSH serves one command at a time from one process: a long command in
  one session (a big `copy`) delays the other sessions until it ends.
- mDNS has no authentication: a computer on the network that answers
  the server's probes can still take its `.local` name (the address on
  the VM screen always works).

## Verified for this release

All on the binaries in this folder (built from this snapshot), under
QEMU 8.2 without KVM, 2026-09-24.

| Test | Result |
| --- | --- |
| `tools/run_regression.sh`: 25 QEMU suites (the Server's `server`, `vm`, `lan`, `grow`; the Desktop Edition's 21 from the same tree) | 25 / 25 PASS |
| `server`: the web admin in headless Chromium from the first visit to sign-out (setup wizard, sign-in, every app and every Control Panel page, File Station upload/download, the update dialog, the Terminal: a file's escape codes do not clear it, `cls` does, User & Group's Delete with its folder; 32 screenshots of the web admin and 2 of the VM screen) | 64 / 64 |
| `vm`: guest agent (33 checks: sync, info, addresses, time, file systems, fsfreeze and thaw, a second freeze refused, broken JSON, shutdown), agent off, power button, serial console (sign-in rules, history, line editing, restarts, switched off), no serial port, an update installed through the web admin (a sign-in name with a line break forges no log line), an install from this CD (named smolos, starts by itself with the CD left in), no IDE disk (a q35 machine, and the CD without a disk: the warnings) | 88 / 88 |
| `lan`: no DHCP server (fallback address after 60 s, on the screen), mDNS with a name conflict (`-2`), a DHCP server appearing later | 17 / 17 |
| `grow`: a new server grows C: by itself; again; not asked; asked; the free count; forged header; Expand C: in Chromium; a power cut in the middle | 38 / 38 |
| `net` (the Desktop Edition's suite, same kernel code): the time server sends two forged answers (2031, 2032) before the real one | the clock is set to this year |
| `tools/test_webadmin.sh`: the web admin on the host (every API, sessions, cookies, CSRF, Origin with ports, host names, File Station, update upload, log lines) + fuzzer, ASan/UBSan | 149 / 149 + 30 000 requests, no report |
| `tools/test_klog.c`: the kernel log ring (forged lines, long lines, control characters, 20 000 random writes), ASan/UBSan | 21 / 21 |
| `tools/fuzz_mdns.c`: the real responder (2 000 000 packets, conflicts, rate limits), ASan/UBSan | 77 / 77, no report |
| `tools/test_update.c` (this edition's `.sup`) | 8 395 checks, 0 failed |
| `tools/test_printf.c` | 169 527 checks, 0 failed |
| `tools/fuzz_fat32.c` | 20 000 + 100 000 rounds, 0 hangs |
| `tools/test_sftp.sh` / `tools/test_smb.sh` / `tools/test_access.c` / `tools/test_users.c` | 107 / 50 / 4 000 931 / 10 851 260 checks, 0 failed |
| `tools/fuzz_netproto.c` / `tools/test_crypto.c` / `tools/test_browser.sh` | 1 000 000 frames 0 crashes / 24 / 88 checks |
| Kernel size | 566 452 bytes (limit 587 776); app pack 1 961 248 bytes (limit 2 MiB) |
| Big disks (an earlier run; the grow code has changed since only by bounds checks) | 128 GiB: first start (growing) 69 s, later starts 11 s after a clean shutdown |
