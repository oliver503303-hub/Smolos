# SmolOS — version index

This is the master list of every released SmolOS image. **Never delete
an old version directory.** When you make a change to the OS, build a
new image and create a new `vX.Y/` folder beside the existing ones.
Old versions stay around so the user can always boot back to a known
state.

SmolOS ships in **three parallel flavour lines** — all built from the
**single, unified kernel tree**, but each line ships a system that is
*completely different* from the others. One kernel source, three
distinct OSes; the build flag picks which one comes out.

1. **`v0.MINOR`** — the *Win98* edition. Win98-flavoured desktop,
   teal/blue chrome, default username `user`. The legacy line. Built
   from the v0.x source snapshots (no extra flag).
2. **`v1.MINOR` and onward** — the *Ubuntu* edition. Ubuntu reskin,
   aubergine + orange chrome, default username `ubuntu`. The current
   default build path (`make`).
3. **`v3.MINOR` and onward** — the *classic-XP-style* edition. Luna-
   inspired blue/green chrome, CC0 photo wallpaper, procedural icons,
   default username `user`. The current default build path (`make`).
4. **`pihole-vMAJOR.MINOR`** — the *Pi-hole* edition. Headless DNS
   sinkhole — no login, no WM, no apps, just the status panel and the
   UDP/53 responder. Built with `make PIHOLE=1`.
5. **`server-vMAJOR.MINOR`** (from v5.5) — the *Server* edition: set up
   and run from a web browser; the VM screen shows a status page.
   Built with `make BUILD=build-server SERVER=1`, numbered like the
   tree it is built from.

A v0.x folder must contain **only** the Win98 system. A v1.x / v2.x
folder must contain **only** the Ubuntu system. A v3.x folder must
contain **only** the XP-style system. A pihole-vX.Y folder must
contain **only** the Pi-hole system. Don't ship a folder that mixes
flavours, and don't ship a binary that boots into a different flavour
than its folder name implies.

Within each line the version-number rules are:

- bump `MAJOR` when something on-disk changes shape (new boot layout,
  new SmolFS revision, an ABI break for user binaries),
- bump `MINOR` for new features, drivers, or non-trivial bug-fix
  rollups that ship as their own image.

The three lines move independently. `pihole-v1.1` does not need to
wait for `v1.1`, and vice versa. They share the kernel tree, so a
kernel fix usually triggers a release on **all** active lines.

Each `vX.Y/` folder contains:

- `README.md`   — short description of what's in this version.
- `proxmox.md`  — exact steps to boot it on Proxmox (required: include
                  the full VM spec — CPU, RAM, disk, NIC — not just a
                  pointer to another file).
- `specs.md`    — minimum and recommended hardware/VM specs.
- `changes.md`  — what changed compared to the previous version
                  (features, bug fixes, known issues).
- `BUILD.md`    — step-by-step instructions for building the ISO from
                  source (toolchain install, `make` targets, common
                  errors, expected outputs). **Mandatory from v0.4
                  onward** — no more "see the top-level Makefile"
                  hand-waving. A first-timer must be able to follow
                  this file alone and reproduce the shipped binary.
- `Makefile`    — a copy of the build Makefile, frozen at this
                  release. Future kernels may refactor it; the
                  release-shipped copy stays runnable forever.
- `src/`        — full source tree as it was at this release
                  (`src/boot/` + `src/kernel/`). **Mandatory from v0.4
                  onward.** Old version dirs without a `src/` are
                  recoverable by `git checkout <commit>`, but new
                  releases ship the source inline so the version
                  folder is a complete, self-contained snapshot.
- `smolos-<flavour>-vX.Y.iso` — the BIOS-bootable El-Torito ISO.
                  Naming carries the flavour and version explicitly:
                  `smolos-win98-v0.3.iso`, `smolos-ubuntu-v1.0.iso`,
                  `smolos-pihole-v1.0.iso`. Never ship a bare
                  `smolos.iso` in a release folder — the filename
                  alone must say which OS is on the disc.
- `smolos-<flavour>-vX.Y.img` — the raw bootable disk image (where
                  present). Same naming rule.

If a version's binary isn't shipped (e.g. it predates this folder),
the README will say so explicitly.

### Why both source and BUILD.md per version

A version folder should be a hermetic snapshot. Six months from now,
someone landing on `versions/v0.3/` should be able to read four files
and have a running OS, without spelunking through git history or
guessing which Makefile target produces the right ISO. The Proxmox
spec lives in `proxmox.md` so a copy/paste of the VM config works
without leaving the folder.

Folders that already meet the spec (source + BUILD.md + complete
proxmox.md): :)
- `versions/v0.4/` :)
- `versions/v1.0/` :)
- `versions/v1.1/` :)
- `versions/v1.2/` :)
- `versions/v1.3/` :)
- `versions/v1.4/` :)
- `versions/v2.1/` :)
- `versions/v2.2/` :)
- `versions/v2.3/` :)
- `versions/v3.0/` :)
- `versions/v3.1/` :)
- `versions/v3.2/` :)
- `versions/v3.3/` :)
- `versions/v4.0/` :)
- `versions/pihole-v1.0/` :)
- `versions/pihole-v1.1/` :)
- `versions/pihole-v1.2/` :)
- `versions/pihole-v1.3/` :)
- `versions/pihole-v1.4/` :)
- `versions/pihole-v2.0/` :)  *(source-only — no pre-built binaries)*

## Releases — Win98 line (`v0.MINOR`)

Win98-flavoured desktop only. Teal/blue chrome, default username
`user`. No Ubuntu chrome, no Pi-hole code path.

| Version | Date       | ISO | IMG | Headline                                             |
| ------- | ---------- | --- | --- | ---------------------------------------------------- |
| v0.1    | 2026-04-?? | yes | no  | Pre-network baseline: WM, ~30 apps, SmolFS.          |
| v0.2    | 2026-05-03 | yes | yes | virtio-net + reliability fixes from STABILITY.md.    |
| v0.3    | 2026-05-03 | yes | yes | Bug-fix rollup: syscall ptr validation, PMM cursor, build hygiene. |
| v0.4    | 2026-05-03 | yes | yes | 30-bug sweep: PML4 leak, snake OOB, isqrt, ext-keys, PIT div0, +25 more. :) |

## Releases — Ubuntu line (`v1.MINOR` and onward)

Ubuntu-flavoured desktop only. Aubergine + orange chrome, default
username `ubuntu`. No Win98 chrome, no Pi-hole code path.

| Version | Date       | ISO | IMG | Headline                                             |
| ------- | ---------- | --- | --- | ---------------------------------------------------- |
| v1.0    | 2026-05-03 | yes | yes | Major: 1 GiB PMM / 8 MiB SmolFS / 64 MiB image, Ubuntu reskin, entry.asm BSS bug + 5 more security fixes. :) |
| v1.1    | 2026-05-03 | yes | yes | Disk-image cleanup: 64 MiB → 16 MiB, MBR partition table at sector 0, Proxmox-only positioning made explicit. :) |
| v1.2    | 2026-05-03 | yes | yes | Kernel stability hardening: page-fault triage, stack canaries, growable kheap, kernel watchdog, WP/NXE/SMEP, ATA timeout-with-abort, DHCP renew, SmolFS dirty flag + fsck, direct-serial panic. :) |
| v1.3    | 2026-05-04 | yes | yes | 9-priority kernel rollup: BIOS E820 honored by PMM, version single-source-of-truth, smolos.iso/.img split + host mkfs/fsck.smolfs, dir/ls/cat/cp/mkdir/cd/pwd/stat/hexdump in shell + Terminal, Explorer text/binary dispatch (HexView), structured stage2 disk diag, VESA→VGA-text fallback, panic with full register dump + Ctrl+Alt+Del, branding cleanup (no more SmolDOS / 1985 / Ubuntu Edition), README/VERSION/BOOT/LICENSE/CHANGELOG in ISO root. :) |
| v1.4    | 2026-05-04 | yes | yes | (`1.4v`) Maintenance bump piggybacking on the pihole-v1.4 release: SMOLOS_VERSION_STR 1.3→1.4, tshell.c text-mode banner now reads from SMOLOS_VERSION_TAG instead of a hardcoded "v1.3" literal, iso_root/BOOT.TXT recovery section bumped. Desktop binary is otherwise identical to v1.3. :) |
| v2.1    | 2026-05-05 | yes | yes | (`2.1v`) First Ubuntu desktop release on the v2.x kernel (the Ubuntu line skipped v2.0 — only `pihole-v2.0` shipped at that kernel version, source-only). Two-priority release: P1 fixes a `ksnprintf` bug where the panic-screen register dump rendered literal `%p` placeholders instead of pointer values (one new `case 'p':` in `printf.c::ksnprintf`); P2 adds `mv` / `move` to the windowed shell built-ins (copy-then-unlink, with a same-name no-op guard). On-disk SmolFS layout, MBR partition entry, and bootloaders are byte-for-byte identical to v1.4. :) |
| v2.2    | 2026-05-05 | yes | yes | (`2.2v`) Two-priority release: P1 fixes a SmolFS atomicity ordering bug in `sfs_write` and `sfs_unlink` (old code freed bitmap blocks before allocating new ones / before clearing the on-disk inode, so a mid-flight allocation or write failure left the bitmap and the inode out of sync — could silently corrupt other files); P2 adds the paired POSIX `head [-n N] <f>` and `tail [-n N] <f>` shell built-ins. Plus `iso_root/BOOT.TXT` recovery section bumped from v2.0 → v2.2. On-disk SmolFS layout, MBR partition entry, and bootloaders are byte-for-byte identical to v2.1. :) |
| v2.3    | 2026-05-07 | yes | yes | (`2.3v`) Two-priority release: P1 fixes `shell.c::cmd_cat` chunk-boundary line tearing (multi-line files were rendering with single source lines split into multiple console rows when the streaming 256-byte chunk boundary fell mid-line; cat now defers to the v2.2 `print_lines_range` helper); P2 adds the POSIX `wc [-l\|-w\|-c] <f>` shell built-in (line / word / byte count, single linear pass). On-disk SmolFS layout, MBR partition entry, bootloaders, and every kernel module other than `shell.c` are byte-for-byte identical to v2.2. :) |

## Releases — XP-style line (`v3.MINOR` and onward)

Classic-XP-style desktop only. Blue/green Luna-inspired chrome, CC0
hills wallpaper, procedurally drawn icons, default username `user`.
No Ubuntu/Win98 chrome, no Pi-hole code path. Built with plain `make`.

| Version | Date       | ISO | IMG | Headline                                             |
| ------- | ---------- | --- | --- | ---------------------------------------------------- |
| v3.0    | 2026-09-21 | yes | yes | (`3.0v`) **Major: the desktop is reskinned in the style of an early-2000s "Luna" desktop** — CC0 photo wallpaper (Bruno Soares, via Wikimedia Commons; not the copyrighted "Bliss"), blue rounded title bars + red close button, blue taskbar with green `start` button and tray clock, two-column Start menu with user picture and cascading submenus, "Welcome" login screen, beige dialogs, blue-screen panic; every icon drawn by `tools/gen_icons.py`. Plus the largest reliability sweep so far, driven by three code audits and a headless QMP QEMU harness: atomic `sched_yield`, deferred stack release, 32 KiB task stacks, syscall trap gate (SYS_READ used to halt the box), tear-free/bounded RTC with correct 12-h mode, ATA locking + capacity check + abort + PIT-independent timeout, SmolFS bitmap/superblock safety, `fs_write` disk-full reporting, spurious IRQ 7/15, safe i8042 init, volatile mouse/virtio state, unbounded `ksnprintf`, WM-heartbeat watchdog, context menu actually drawn, stale drag/resize, cursor on partial repaints, `WM_EVT_MOUSE_MOVE`, and ~40 app fixes (Maze stack overflow, Explorer wrong-file delete, Volume #DE panic, Notepad menu data loss, WordPad overdraw, …). Disk layout, partition table and bootloaders identical to v2.3. :) |
| v3.1    | 2026-09-21 | yes | yes | (`3.1v`) Network-path hardening ahead of TCP/SMB/browser work: ARP-cache poisoning resistance (fill-only passive learning, rebind only on replies to our own requests, gateway never evicted, conflict detection), IPv4 header checksum + fragment drop, no ICMP echo to non-unicast sources, DNS replies validated by resolver/port/ID/QR/RCODE with negative caching and name validation, DHCP lease-time parsing + NAK + backoff + expiry, ping retried until ARP resolves, virtio-net used-ring validation + TX double-free guard, DHCP option UB fixed. New `tools/fuzz_netproto.c` host fuzzer (ASan/UBSan, 2.5 M frames clean). Desktop, apps and disk layout identical to v3.0. :) |
| v3.2    | 2026-09-21 | yes | yes | (`3.2v`) **Real kernel heap.** `kheap.c` replaces the bump allocator whose `kfree` was a no-op: 16 size-class free lists in 64 KiB arenas, large blocks (> 4 KiB, e.g. Paint's canvas) taken from and returned to the PMM, address-keyed front/trailer guards, 0xDD poison on free, zero-fill on allocation, per-class and per-caller leak counters, `krealloc`/`ksize`; double free, foreign pointer, overflow, write-after-free and free-list corruption are detected, counted, logged with the caller address and survived. `heap [classes|leaks|check]` shell command; watchdog heartbeat runs a light integrity walk. Dialog callbacks bound to owner handler + state. Host test `tools/test_kheap.c` (ASan/UBSan). Desktop, apps and disk layout identical to v3.1. :) |
| v3.3    | 2026-09-21 | yes | yes | (`3.3v`) **A real installer.** The ISO boots into SmolOS Setup (blue text-mode look): detects the first IDE disk, writes MBR + partition table, stage2 and the kernel (CRC-verified copy from memory, every sector read back), formats SmolFS, copies the docs, reboots; Repair mode keeps files; ESC runs from the CD. First boot asks for computer name, user name and password, and the Welcome screen checks it (`setup.cfg`). El Torito CD boot fixed (boot info table, sector-size-aware stages, 2048-aligned layout: stage2 at byte 2048, kernel at byte 34816); bootloader state moved to scratch memory so installed bytes match the build; ISO shrinks to ~0.8 MiB. `make run-cd`, three harness scripts. Desktop, apps, heap and SmolFS identical to v3.2. :) |
| v4.0    | 2026-09-21 | yes | yes | (`4.0v`) **Applications are user-space processes.** New process manager (`proc.c`: spawn/exit/wait/kill/reaper), ELF64 loader, per-process page tables (image at 1 GiB, brk heap, guarded 256 KiB stack, window back-buffers at 2 GiB), FPU/SSE state per task, 33 syscalls with page-table-checked pointers, per-process event queues, kernel window proxy blitting each program's back-buffer, "not responding" kill, Task Manager End Task ends processes. User runtime `user/lib` (crt0, syscalls, strings/printf/heap, gfx + wm APIs on a back-buffer). 20 apps moved to `user/apps/` unchanged plus Hello and Crash Test; a crashing program is reaped and the desktop survives. App pack (`apps.pak`, CRC-checked) after SmolFS on disk / after the kernel on the CD (new ATAPI reader); Setup installs it. Kernel 352 → 316 KiB. Installer, desktop and SmolFS as v3.3. :) |
| v4.1    | 2026-09-22 | yes | yes | (`4.1v`) **A C library for programs (roadmap item 3).** `user/libc` + `user/include`: `<stdio.h>` (printf family, FILE streams over SmolFS, scanf subset), `<stdlib.h>` (malloc/free over brk, exit/atexit, strtol, qsort, rand, system), `<string.h>`, `<ctype.h>`, `<errno.h>`, `<time.h>`, `<unistd.h>`, `<assert.h>`; `main(argc, argv)` programs get an 80x25 console window with scrollback and line input (`stdin`), kept open after exit. Six C programs in the app pack (`hello_c`, `cat`, `wc`, `guess`, `primes`, `libctest` = 447 checks ALL PASS); Terminal `run <prog> [args]` / `run list` and the Run dialog start pack programs. GUI apps share the libc; `--gc-sections` shrinks every program ~10 KiB. Kernel fixes: window flush lost when it landed mid-repaint (dirty flags now cleared before drawing); first FOCUS event of a new window filled through a NULL window pointer. Kernel 319 KiB, pack 724 KiB, ISO 1.45 MiB. :) |
| v4.2    | 2026-09-22 | yes | yes | (`4.2v`) **Any amount of memory.** Two PMM zones: below 1 GiB identity-mapped (kernel heap, page tables), above it up to 64 GiB through a linear physmap shared by every address space; process images, heaps, stacks and window back-buffers come from the high zone first. Window back-buffers are window-sized and grow on resize. Fixed: the syscall dispatcher cached the calling process in a static (a fresh process's first brk returned -1 under a concurrent syscall). Tested 32 MiB to 8 GiB. `--mem` option in the QEMU driver. :) |
| v5.0    | 2026-09-22 | yes | yes | (`5.0v`) **A real file system and a real network (roadmap items 4 + 5).** FAT32 on partition 1 (type 0x0C, 3 MiB to the end of the disk): folders, long names, any file size, host-readable; `vfs.c` with path normalisation, 64 handles, per-process fd table + cwd, 14 file syscalls, `ramfs.c` fallback; libc streams on descriptors, `dirent.h`, `sys/stat.h`, `fcntl.h`; Explorer with folders, Terminal `cd mkdir rmdir mv cp df`; Setup formats FAT32; host tools `fat32.py/mkfs_fat32.py/fatls.py`. TCP (`tcp.c`: full state machine, retransmit, RST, TIME_WAIT), sockets + 11 syscalls + BSD headers, `tcpget`/`fetch` programs, HTTP server for `C:\www`, NTP client setting the CMOS clock, Control Panel > Services with per-service switches (all off but ping) saved in `C:\system\services.cfg`; `netstat`/`services` in the Terminal. libctest 827 checks; TCP fuzzed (0 crashes). App pack at LBA 2048. Pi-hole flavour `-Os`. Kernel 378 KiB, ISO 1.54 MiB. :) |
| v5.1    | 2026-09-22 | yes | yes | (`5.1v`) **Web hosting, file sharing (SMB) and remote shell (SSH), all off by default.** Control Panel > Web Hosting (`C:\www` with README.txt/site.cfg/404.html, port, listings, request log), > File Sharing (`smbd`: SMB 2.0.2/2.1, SPNEGO+NTLMv2 with MIC and mechListMIC, HMAC-SHA256 signing required, srvsvc share list, separate sharing password stored as NT hash, `C:\system` never shared, read-only option) and > Remote Shell (`sshd`: curve25519-sha256, ssh-ed25519, chacha20-poly1305 with strict KEX, password or authorized_keys, the Terminal's commands via `SYS_SHELL`, no forwarding). Crypto copied unchanged from the signed openssh-9.9p2 release (`lib/crypto`). Both servers are ring-3 programs (`user/daemons/`, host-testable via `tools/daemon_host.c`, fuzzed under ASan). Kernel: ChaCha20 CSPRNG (arc4random design) fed by boot jitter and IRQ timing, PBKDF2-SHA256 account passwords (old records upgraded at logon), deferred kills inside non-interruptible syscalls (the file system can no longer be left locked), 6 new syscalls (65), `cmdshell.c`, `ps`/`kill`. Fixes: web server task leak on restart, Terminal colours/width, Control Panel overflow, `%-15s`. Kernel 428 KiB, app pack 1.04 MiB, ISO 1.9 MiB. :) |
| v5.2    | 2026-09-23 | yes | yes | (`5.2v`) **Web Browser and HTTPS web hosting.** `user/browser`: HTTP/1.1 (keep-alive, chunked, gzip, redirects, cookies in memory, Referer), HTTPS by BearSSL (TLS 1.2 only — no TLS 1.3; ECDHE+AEAD first, CBC for old servers), certificates checked against the curl/Mozilla CA list (121 roots) + `C:\system\certs` with the RTC date and host name; self-signed sites get a warning with the SHA-256 fingerprint and a one-time-token "Continue this time" (pinned to that certificate) or "Always trust"; wrong name/expired cannot be bypassed. Forgiving HTML parser, layout with tables (auto column widths), lists, pictures (stb_image 2.30: PNG/JPEG/GIF/BMP), forms (GET/POST, urlencoded/multipart), downloads into `C:\Downloads`, view-source, about: pages. No JavaScript or CSS. Web Hosting > "Also serve it securely": `httpsd` publishes `C:\www` on port 443 (off by default), TLS 1.2 ECDHE+AEAD only, self-made P-256 certificate or the user's own. Kernel: loopback (`localhost`), non-blocking connect, `https` service. Host unit tests + fuzzers under ASan, `tools/run_regression.sh` (15 QEMU suites). Kernel 435 KiB, app pack 1.6 MiB, ISO 2.4 MiB. :) |
| v5.3    | 2026-09-23 | yes | yes | (`5.3v`) **Copy files over SSH: sftp and scp.** `user/daemons/sshd/sftp.c`: the SFTP v3 subsystem (read/write at any offset, append, create/truncate/exclusive, listings, stat, mkdir/rmdir/remove/rename, size setstat for resume; posix-rename, statvfs, limits, expand-path extensions); `scp.c`: classic `scp -t` / `scp -f` with -r/-p/-d and wildcards (scp -O). Same login as the remote shell; one path check (`xfer_path()`) keeps everything inside C:\ and never reaches C:\system. Flow control by the SSH window and output buffers. Fixes: downloads outrunning a slow network ended the connection; an unlocked free-space query could scramble the FAT sector cache and lose a just-made folder (vfs.c). Tests: tools/test_sftp.sh (64 checks vs real OpenSSH, ASan), tools/fuzz_xfer.c (2M iterations), QEMU suite sftp; 16/16 regression suites. `HANDOFF.md` lists items 4 (accounts/permissions) and 5 (sound/USB/AHCI). Kernel 437 KiB, app pack 1.6 MiB, ISO 2.5 MiB. :) |
| v5.4    | 2026-09-23 | yes | yes | (`5.4v`) **User accounts and permissions (item 4), a security check of the whole system, web pages for real browsers.** Several accounts (Administrator / Standard) in `C:\system\users.cfg` (PBKDF2-SHA256, CRC line, `.new`/`.bak` copies, upgrade of the v5.1–v5.3 account), homes `C:\Users\<name>` + `C:\Users\Public`, Welcome screen in the window manager with Log Off (`logon.c`, `session.c`), Control Panel > User Accounts (`app_users.c`). Every task carries a user; `vfs.c` checks every path call against `acc.c` (pure path rules, 4 000 931 checks vs a reference); SSH/sftp/scp and SMB act as each logged-on account (`SYS_SETUSER`), per-account sharing passwords (`SYS_SHAREHASH`), `SYS_AUTH` SYSTEM-only. Audit fixes: bind-port cast, RAM-disk seek hang, window-buffer leak, exponential wildcard matchers (scp, smbd), handle/socket/login-slot exhaustion, SYN flood + RFC 5961 resets, browser "Always trust" → per-user host pins, FAT32 looping-folder hang + linear listings, 16 KiB stack array. Kernel web server non-blocking with keep-alive, shared MIME table (`.mjs` fixed), checked in headless Chromium. New host tests `test_smb.sh`, `test_users.c`, `fuzz_fat32.c`; QEMU suites `users`, `webpages`, `pihole` (19 suites). Kernel 485 KiB, ISO 2.5 MiB. :) |
| v5.5    | 2026-09-24 | yes | yes | (`5.5v`) **The Desktop Edition from the tree that also builds the new Server line (`server-v5.5`): fixes to shared code, the VM features, and a security check.** Fixes: `ksnprintf` froze on text longer than its buffer (since v1.2; a long unknown command stopped every shell); a restarted network service could lose its port for good (a dead task's slot reused before it was reaped: processes remember their task id, restarts reap); Setup never saw an installed system (no start from the disk with the CD left in, no Repair, no F before formatting a C: with files). Security check (the owner asked): forged kernel log lines (control characters shown as `?`, programs named in front of their lines, long lines split: `klog.c`), a second guest-agent freeze deadlocked and left C: frozen, mDNS answered other networks and gave up its name to one forged answer (now RFC 6762 conflict handling), the time client took any packet as the time, one big `copy` held the shell lock for every shell. The FAT32 free count is kept across clean restarts. New: the ACPI power button, the QEMU guest agent (virtio-serial: addresses, fsfreeze for backups, shutdown; never runs programs or touches files), update files (`.sup`, `update check|apply`, checked completely before anything is written), `disk grow` (C: over a bigger disk at the next restart, safe against a power cut), Terminal `net`/`hostname`/`timezone`/`date set`/`log`/`services restart`/`shutdown`/`restart`, `SYS_ACCOUNT`/`SYS_STATS`/`SYS_KLOG`. Tests: 25 QEMU suites (new: `vmdesk` 49, `growdesk` 38, `upgrade` 12 = versions/v5.4's disk repaired with the new CD), `test_printf.c`, `test_update.c`, `test_klog.c`, `fuzz_fat32` 120 000 rounds, `fuzz_mdns` 2 000 000 packets. Kernel 542 KiB, ISO 2.6 MiB. :) |

## Releases — Pi-hole line (`pihole-vMAJOR.MINOR`)

Headless DNS sinkhole only. No login, no WM, no apps. Built with
`make PIHOLE=1`.

| Version       | Date       | ISO | IMG | Headline                                                              |
| ------------- | ---------- | --- | --- | --------------------------------------------------------------------- |
| pihole-v1.0   | 2026-05-03 | yes | yes | First headless DNS-sinkhole release. 43-entry blocklist, suffix-match, upstream forwarder, watchdog auto-reset, passive ARP. Built off the v1.0 kernel. :) |
| pihole-v1.1   | 2026-05-03 | yes | yes | Real Pi-hole-class blocklist (30 007 entries from StevenBlack/hosts, baked in at build time) + 64 MiB → 16 MiB image + MBR partition table. :) |
| pihole-v1.2   | 2026-05-03 | yes | yes | Same kernel-stability rollup as Ubuntu v1.2: kernel watchdog (kwd) on top of piwd, ATA timeout-with-abort, DHCP renew, fsck-on-mount, page-fault triage, direct-serial panic. Same 30 007-entry blocklist. :) |
| pihole-v1.3   | 2026-05-04 | yes | yes | Same v1.3 9-priority kernel rollup, PIHOLE=1 build: BIOS E820 honored, VESA→VGA-text fallback (DNS still serves without a framebuffer), panic dump with RAX..R15 + CRn + RIP+16 + RBP backtrace + working Ctrl+Alt+Del, structured stage2 disk diag, version macros instead of literals, host-pre-formatted SmolFS via mkfs.smolfs. Same 30 007-entry blocklist + responder unchanged. :) |
| pihole-v1.4   | 2026-05-04 | yes | yes | (`1.4v pihole`) **No-NIC boot is no longer fatal.** A pihole VM started without `virtio-net-pci` (or with a non-virtio NIC, or where `net_task` spawn fails) used to panic with `pihole: no NIC detected — install virtio-net-pci`; v1.4 replaces those three panics with a `[boot] warning: no NIC detected — pihole running offline ...` line and lets pihole come up in offline mode (status panel says `Status: no NIC`, watchdogs heartbeat normally, attaching a NIC + reboot brings DNS up). Plus version bump 1.3→1.4. Responder + blocklist + watchdogs unchanged. :) |
| pihole-v2.0   | 2026-05-04 | no  | no  | (`2.0v pihole`) **Major release: real Pi-hole-class subsystems + setup UI.** Adds 15 `pihole2_*.c` files (~2 600 lines): DNS cache (128 entries, RFC 2308 negative TTL), resolver shim with EDNS OPT + NXDOMAIN/NODATA + CNAME framework, DNSSEC validator hook (stub: always INDETERMINATE), DoH/DoT scaffolds (TLS not implemented), per-target ARP storm rate-limiter, fragmented IPv4 reassembly, link-local IPv6, DHCP server (32-lease pool), passive TCP listener with full RX+TX wiring through new `net_send_ip_proto()` + `net_set_tcp_hook()` in net.c/net_proto.c, **HTTP/80 setup screen on `http://<vm-ip>/`** with form-based config (add/remove runtime blocklist, add/remove client policy CIDRs, configure + enable/disable DHCP server, change admin password) + HTTP Basic auth + JSON `/api/stats`, 256-entry query DB persisted to SmolFS `qdb.log`, 16-group client policy, 128-entry audit log persisted to `audit.log`, 256-entry runtime-mutable blocklist persisted to `blocklist.cfg`, admin password persisted to `pihole2-admin.pw`. Hot path (`pihole.c`) is unchanged; the v2 shim sits in front. Watchdogs, blocklist, forwarder, no-NIC offline boot all carried forward unchanged. **Source-only release** — release host had no x86_64-elf toolchain; no `.iso` / `.img` shipped. Build per BUILD.md. :) |

## Releases — Server line (`server-vX.Y`, from v5.5)

A virtual machine set up and run from a web browser, like a Synology
with DSM: a status page on the VM screen, the web admin on ports
5000/5001, the XP desktop code inside but off by default. Built with
`make BUILD=build-server SERVER=1` from the same tree as the desktop;
numbered like the tree (`server-v5.5` = the tree of `v5.5`).

| Version       | Date       | ISO | IMG | Headline                                                              |
| ------------- | ---------- | --- | --- | --------------------------------------------------------------------- |
| server-v5.5   | 2026-09-24 | yes | yes | (`5.5v server`) **First Server release, from the owner's 20 answers (`docs/SERVER_PLAN.md`).** The VM screen shows the address (DHCP; 192.168.1.250 after 60 s without one; mDNS `<name>.local`); `webadmind` serves the setup wizard on 5000 and then only HTTPS on 5001 (BearSSL, its own certificate), for Administrators, with HttpOnly/Secure/SameSite session cookies, CSRF tokens and Origin/Host checks. A web desktop (top bar, main menu, windows, widgets) with Control Panel (users, file services, terminal and SSH, network, security, login portal, regional options, hardware and power, update and restore, web station, info center), File Station, Terminal, Resource Monitor, Log Center, Package Center, Storage Manager and Help. As a VM: the ACPI power button, the QEMU guest agent (fsfreeze for backups), a serial console for Administrators, update files uploaded in the browser, C: grown into a bigger disk (safe against a power cut). Security check before release (the owner asked): mDNS only from this link, rate limited, RFC 6762 conflict handling; forged kernel log lines; a guest-agent double freeze that left C: frozen; the time client taking any packet; one big copy holding up every shell; the sign-in cookie (random name per start, every value tried) and the Origin port; the web Terminal's escape codes; without an IDE disk the VM screen and the web admin say so. Not done: extra virtual disks as volumes. Tests: 25 QEMU suites (`server` 64 checks in Chromium, every Control Panel page photographed; `vm` 88 with the no-disk and CD installs; `lan` 17; `grow` 38), `test_webadmin` 149 + 30 000 fuzzed requests, `fuzz_mdns` 2 000 000 packets (77 checks), `test_klog` 21. Kernel 553 KiB, ISO 2.8 MiB. :) |
| server-v5.6   | 2026-09-25 | yes | yes | (`5.6v server`) **The Server Edition on up to 8 cores, with managed memory (`docs/SERVER_V56_PLAN.md`).** Core 0 runs the kernel, core 1 the network (the I/O APIC sends it the card's interrupts), programs and services get homes on the other cores by role, and idle cores take over waiting programs; core modes (kernel, shared, kept free for virtual machines), pins and `C:\system\cpu.cfg` (Control Panel > Hardware & Power > Processor, `cpu`); `cores=1` behaves as v5.5. Memory: a disk cache in memory nobody uses, shared program code, pages on first use (the four network services start in 0.8 MiB instead of 3 MiB), `free()` giving memory back, commit, and an encrypted swap file (ChaCha20-Poly1305 from OpenSSH, a new key each start); faster disk transfers; Info Center > Processor and Memory. The release runs found and fixed: a stale build (the Server build tracks headers now), two programs sharing one core for good at 8 cores, a pin that did not move a program, kernel and program lines mixed on the serial port, a race in `cpu selftest`. Tests: every Server suite at 1 and 4 cores and the core suites at 2 and 8 (all pass), `srvsmp` at 1/2/4/8/12 cores, two 30-minute soaks at 8 cores and 128 MiB (0 failed; the second through the swap file: 347 384 pages out and 334 851 back in, none damaged); new suites `srvsmp`, `srvmem`, `srvswap`; ThreadSanitizer host tests of the locks. Kernel 653 KiB (415 KiB as stored, LZ4), ISO 2.8 MiB. :) |
| server-v5.7   | 2026-09-28 | yes | yes | (`5.7v server`) **SATA, more disks, exFAT, a write cache in memory, and VM Station on Intel VT-x (the owner: "make it bootable with sata, and be able to add different drives, also make ram cache and make it exfat, make room for new features ... make it able to run intel").** A block layer and an AHCI driver: the server starts from and installs to IDE or SATA disks (pc and q35), 48-bit LBA, disks up to 2 TiB. Every other disk's FAT32 or exFAT volume at `C:\Volumes\<name>` (up to 7), Storage Manager (create, eject, mount, rename, check, erase), `volume`, `df`, `SYS_VOL_SPACE`. An exFAT driver (`srv_exfat.c`, safe against power cuts: dirty mark, ordered writes, freed clusters reused only once synced, a check that repairs); C: is exFAT on new servers, and Convert C: to exFAT changes a set-up one at the next restart. A write-back cache for exFAT volumes (data, then the file system's records, each flushed; at most 5 s). VM Station and Container Manager in a release for the first time, with a VT-x backend (`srv_vmx.c`, EPT, VPID) next to AMD-V; tested under Bochs 2.7 (its test guests and Alpine Linux), not yet on a real Intel processor. The app pack LZ4-compressed (866 KiB of its 2 MiB free). Fixed: a VM's big disk deleted froze the server; `fetch` kept failed downloads; a VM could be given the password records; a guest could write past its interrupt lines; the code review's VM Station, Container Manager and web admin fixes; SET MULTIPLE lost at the CD probe; the shell dropped words past the 11th; File Station showed C:'s free space in volumes; uploads held by an 8 KiB TCP window (now 32 KiB: 0.2 MB/s to 0.86 at one core). Tests: every Server suite at 1 and 4 cores, 16 of 16 each (726 checks; new suites `sata`, `volumes`, `wcache`), `vmstation` 53, `containers` 38, `tools/test_exfat.sh` (141 491 driver checks, 279 images clean for fsck.exfat, 29 cross checks), Bochs VT-x (12 test-guest checks, Alpine answering) and AMD-V (9, Alpine). Kernel 840 KiB (533 KiB as stored, LZ4), ISO 2.1 MiB. :) |

Newer releases append rows below. **Do not rewrite the older rows** —
treat all the tables as append-only history.

## Workflow when shipping a new version

1. Decide which **flavour line** you are releasing on:
   - Win98 line (`v0.MINOR`) — ship a Win98-only desktop ISO. Build
     from a v0.x source snapshot, or rebuild the unified kernel with
     the Win98 build path.
   - Ubuntu line (`v1.MINOR`, `v2.MINOR`) — legacy; rebuild from a
     v1.x/v2.x snapshot.
   - XP-style line (`v3.MINOR` and onward) — ship an XP-style-only
     desktop ISO. Default `make`.
   - Pi-hole line (`pihole-vX.Y`) — ship a Pi-hole-only headless ISO.
     `make PIHOLE=1`.
2. Build the new image with the matching command. The output ISO must
   contain **only** the chosen flavour — no leftover code paths from
   the other two lines should be reachable at runtime.
3. Pick the next version number on the chosen line (see scheme above).
4. `mkdir versions/vX.Y` (Win98 / Ubuntu) or
   `mkdir versions/pihole-vX.Y` (Pi-hole).
5. Copy the build outputs into it, **renaming** them to
   `smolos-<flavour>-vX.Y.{iso,img}` so the file name alone tells
   you which OS is on the disc. For example:
   `cp build/smolos-ubuntu.iso versions/v1.1/smolos-ubuntu-v1.1.iso`
   or
   `cp build/smolos-pihole.iso versions/pihole-v1.1/smolos-pihole-v1.1.iso`.
6. Snapshot the source: `cp -r src versions/<dir>/src && cp Makefile
   versions/<dir>/Makefile`. The source snapshot is the unified
   kernel tree as built — the build flag in `BUILD.md` is what makes
   the resulting ISO flavour-specific.
7. Write `README.md`, `proxmox.md`, `specs.md`, `changes.md`, and
   `BUILD.md` for the new folder. Easiest path is to copy the five
   files from the previous release on the same line and edit. Keep
   them short and concrete; `proxmox.md` must spell out the full VM
   spec (BIOS, CPU, RAM, disk, NIC) and `BUILD.md` must include
   toolchain install commands plus the exact `make` invocation that
   produced the shipped ISO (mention `PIHOLE=1` for Pi-hole builds,
   the Win98 build path for Win98 builds).
8. Append a row to the **right** table above with a smiley after the
   headline if the folder ships source + BUILD.md (so future readers
   know which versions are fully self-contained). Don't edit the old
   rows.
9. Commit with a message like `Release v0.X — <short summary>`,
   `Release v1.X — <short summary>`, or
   `Release pihole-v1.X — <short summary>`.
