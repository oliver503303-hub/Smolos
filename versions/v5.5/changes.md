# SmolOS v5.5 — changes (Desktop Edition)

Compared with v5.4. Most of v5.5 is the **Server Edition**, a new line
built from the same tree (`versions/server-v5.5/`: set up and run from
a web browser, like a Synology with DSM). Its work touched shared code;
this is what that means for the desktop. The desktop itself (windows,
apps, Control Panel) looks and works as in v5.4.

## Fixes to code that shipped before

Each found by the new tests; each has a test that fails without it.

- **`ksnprintf` froze on text longer than its buffer** (since v1.2):
  its `EMIT(*fmt++)` skipped its argument once the buffer was full, so
  the format pointer never moved and the loop ran for billions of
  rounds. A long unknown command in the Terminal or over SSH froze that
  shell and, through the shell lock, every other one.
  `tools/test_printf.c` runs the real `ksnprintf` at every buffer size.
  Also: a lone `%` at the end of a format no longer writes a NUL.
- **A restarted network service could lose its port for good.** A dead
  task's slot goes back to the scheduler at its next pass and the next
  spawn may take it; a restart (kill, then spawn) could hand the new
  program the old one's slot, and the old process then looked alive
  for ever: never reaped, its listening socket never closed, the new
  program retrying `listen()` endlessly. Processes now remember their
  task's id, and a service restart reaps the old program before it
  starts the new one. (Seen once in a full regression run under load,
  on the secure web server.)
- **The free space of C: is remembered across clean restarts.**
  Counting it reads the whole FAT under the file-system lock (about a
  minute on a 128 GiB C: without KVM, at every start). The FSInfo
  count is used when the volume was put away cleanly (FAT[1]'s clean
  bit and a SmolOS mark only a v5.5 clean shutdown writes); otherwise
  it is counted as before.
- **Setup never saw an installed system** (v5.4's CD neither): its disk
  probe took only 0 as a successful read, and the disk driver returns
  the number of sectors read. So with the CD left in, the installed
  system did not start after the 10 s countdown (Setup's first screen
  came instead), Repair said there was nothing to repair, and a new
  installation over a C: with files did not ask for F before
  formatting it. `tools/test_upgrade.py` upgrades a v5.4 disk with
  this CD's Repair and checks the guard.

Also: Setup, System Information, the Files app and the text shell
called C: "SmolFS"; it has been FAT32 since v5.0. The status bar of
Setup's "already installed" screen ran past the right edge; it fits
now.

## Found by the security check of the new code

- **mDNS answered anyone, and fast** (mDNS is off on the desktop unless
  `net mdns on`) (found by the new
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

## New, shared with the Server Edition

- **The ACPI power button** (`acpi.c`, `shutdown.c`): Proxmox's
  Shutdown, `virsh shutdown` and QMP `system_powerdown` stop the
  services and programs, put C: away and turn the VM off.
- **The QEMU guest agent** (`qga.c`, a virtio-serial port named
  `org.qemu.guest_agent.0`): Proxmox shows the VM's address, shuts it
  down through the agent and freezes C: around backups (the freeze
  ends after 60 s at the latest). It never runs programs, reads or
  writes files or sets passwords. `services qga off` switches it off.
- **Update files**: `make` writes `smolos-5.5-xp.sup` (boot code,
  stage2, kernel and app pack behind a header with SHA-256s). In a
  Terminal, an Administrator runs `update check [file]` and
  `update apply [file]` (default `C:\system\update.sup`); the kernel
  checks the whole file first (both SHA-256s, sizes, the edition, the
  kernel's CRC-32, the app pack), then writes stage2, the kernel and the
  pack, reads each back, and the MBR's boot code last. The partition
  table and C: are not touched. Files are **not signed**.
- **A bigger disk**: after the virtual disk was made bigger, `disk`
  shows the unused space and `disk grow` (Administrators) grows C: over
  it at the next restart: every folder and file is copied to the end
  of the disk and checked, C: formatted over the whole disk, and
  everything copied back and compared; a power cut in the middle is
  finished at the next start. Up to 256 MiB of files, C: up to 128 GiB.
  The desktop never grows C: by itself.
- **Terminal commands**: `net` (DHCP or a fixed address, a fallback
  address, mDNS; `C:\system\network.cfg`), `hostname <name>`,
  `timezone`, `date set`, `log` (the kernel log, 64 KiB kept in
  memory), `services restart <name>` and `services config`,
  `shutdown`, `restart`, `update`, `disk`.
- System calls `SYS_ACCOUNT` (69), `SYS_STATS` (70) and `SYS_KLOG` (71,
  Administrators); disk and network counters.

## Known limits

- After an install from the CD, the first start asks for the computer
  name and the first account on the VM's screen; the power button and
  the guest agent start once those questions are answered.
- Update files are not signed (the SHA-256 finds damage, not who made
  the file). The boot area is written in place: take a snapshot first.
- A grow carries up to 256 MiB of files and does not keep the hidden
  and read-only attributes; one disk, IDE only.
- The guest agent, the power button, `update` and `disk grow` were
  tested under QEMU with the devices Proxmox uses, not on a Proxmox
  host.
- SSH serves one command at a time from one process: a long command in
  one session delays the other sessions until it ends.

## Verified for this release

All on the binaries in this folder (built from this snapshot), under
QEMU 8.2 without KVM, 2026-09-24.

| Test | Result |
| --- | --- |
| `tools/run_regression.sh`: 25 QEMU suites (18 desktop suites from v5.4, plus `vmdesk`, `growdesk`, `upgrade`; `server`, `vm`, `lan`, `grow` on the Server Edition built from the same tree) | 25 / 25 PASS |
| `vmdesk`: guest agent (sync, info, addresses, fsfreeze and thaw, a second freeze refused, broken JSON, shutdown), agent switched off, power button, `update check/apply` over SSH, new kernel starts | 49 / 49 |
| `growdesk`: no grow by itself, not asked, asked, a second start, the free count, forged header, `disk grow` + `restart`, a power cut in the middle | 38 / 38 |
| `upgrade`: versions/v5.4's disk (accounts, files) repaired with this CD, two starts, Setup waits for F | 12 / 12 |
| `net`: the time server sends two forged answers (2031, 2032) before the real one | the clock is set to this year |
| `webpages` (headless Chromium) / `install` / `users` / `ssh` / `sftp` / `share` / `browser` / `browser2` | PASS (84 checks in `webpages`) |
| `tools/test_klog.c` (the kernel log ring: forged lines, long lines, control characters, 20 000 random writes; ASan/UBSan) | 21 / 21 |
| `tools/fuzz_mdns.c` (the real responder: 2 000 000 packets, conflicts, rate limits; ASan/UBSan) | 77 / 77, no report |
| `tools/test_printf.c` (`ksnprintf` at every buffer size, ASan/UBSan) | 169 527 checks, 0 failed |
| `tools/test_update.c` (this edition's `.sup`: truncations, flipped bytes, forged fields behind recomputed hashes) | 8 084 checks, 0 failed |
| `tools/fuzz_fat32.c` (damaged volumes, ASan/UBSan) | 20 000 + 100 000 rounds, 0 hangs |
| `tools/test_sftp.sh` / `tools/test_smb.sh` (real OpenSSH / smbclient, ASan/UBSan) | 107 / 107, 50 / 50 |
| `tools/test_access.c` / `tools/test_users.c` | 4 000 931 / 10 851 260 checks, 0 failed |
| `tools/fuzz_netproto.c` / `tools/test_crypto.c` / `tools/test_browser.sh` | 1 000 000 frames 0 crashes / 24 / 88 checks |
| Kernel size | 555 188 bytes (limit 587 776) |
