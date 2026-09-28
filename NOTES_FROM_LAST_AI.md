# Handoff Note — written 2026-09-21 by the v3.0 (XP-style desktop) run

## What I did today

Two things, in this order: **reskinned the desktop flavour to look
like a classic early-2000s "Luna" desktop** (with freely licensed
artwork), and then **ran a reliability sweep** driven by three code
audits and by actually booting every build under QEMU. Only the
desktop flavour was released (`versions/v3.0/`); the Pi-hole flavour
still builds (`make BUILD=build-pihole PIHOLE=1`) and inherits the
kernel fixes, but no `pihole-v3.0` folder was cut — the ask was
"desktop first".

### The reskin

- **Artwork provenance matters.** The wallpaper is *Rolling hills
  (Unsplash)* by Bruno Soares, **CC0**, fetched from Wikimedia
  Commons (`assets/wallpaper-src-rolling-hills.jpg`, credited in
  `assets/README.md` and the top-level README). It is deliberately
  not "Bliss". Icons are drawn with Pillow primitives in
  `tools/gen_icons.py`. The Start button has a plain "S" orb, not a
  four-colour flag. The About box says "not affiliated with
  Microsoft".
- **Asset pipeline:** `tools/img2c.py` turns any PNG into a
  palettised RLE `smol_img_t` (`kernel.h`). `tools/gen_wallpaper.py`
  and `tools/gen_icons.py` regenerate `src/kernel/asset_wallpaper.c`
  (512x384, ~90 KiB) and `src/kernel/asset_icons.c` (20 icons × 32/16
  px, ~75 KiB). The generated files are committed; `make` never needs
  Pillow. `Makefile` excludes `asset_*.c` from the Pi-hole link (that
  kernel is at 548 KiB of a 575 KiB window — the wallpaper alone would
  overflow it).
- **Where the chrome lives:** palette `COL_XP_*` at the top of
  `kernel.h` (the old `COL_AUBERGINE`/`COL_UBUNTU_*` names alias onto
  it so stray app references stay on-theme; `COL_LIGHT_GRAY` is now
  the beige dialog face, `COL_SILVER` is the old 0xC0C0C0).
  `gfx.c` gained `gfx_fill_round`, `gfx_gradient_v[_round]`,
  `gfx_blit32`, `gfx_image_draw/decode`, `gfx_text_shadow/bold`.
  `desktop.c` decodes + bilinearly upscales the wallpaper once into a
  3 MiB kmalloc'd cache and blits it on every full repaint (a full
  repaint is ~30 ms under TCG). `wm.c` draws the Luna frame/buttons/
  taskbar/tray; `startmenu.c` is the two-column menu with hover
  tracking (`start_menu_hover` is called every WM tick while open);
  `contextmenu.c` is the white popup; `kernel.c` has the splash and
  the Welcome screen; `panic.c` is a plain blue screen.
- Window metrics changed: `WM_BORDER` 3→4, `WM_TITLE_H` 22→26,
  `WM_TASKBAR_H` 36→30, buttons 21 px. Apps use
  `wm_get_content_rect`, so nothing needed re-layout.

### The reliability sweep

Kernel-side changes are written up in `STABILITY.md` ("v3.0
hardening"); the app-side list is in `versions/v3.0/changes.md`. The
ones most worth knowing about when you touch this code:

- **`sched_yield` runs under `irq_save_cli()`** (helpers now live in
  `io.h`, not `mem.c`). Don't re-introduce a window between
  `g_current = next` and `task_switch`.
- **Exited tasks are `TASK_ZOMBIE`**; `pick_next` frees the stack
  only from another task. `task_kill_current` uses the same path.
- **INT 0x80 is a trap gate.** Syscall handlers run with IF=1. Don't
  assume otherwise in new syscalls.
- **`ata_read/write_sectors` take a busy flag** and are safe to call
  from any task; they also bound-check against the IDENTIFY capacity.
- **`fs_write` commits to disk before the mirror** and returns -1 on
  a full disk; the Files/Notepad apps should surface that.
- **The mouse handshake in `mouse_init` runs with IRQs off.** The
  keyboard IRQ handler drains port 0x60 and was eating the i8042's
  config-byte reply; the old code "worked" only because it treated a
  timed-out read as data. If you add more i8042 traffic, keep it
  inside that `cli` region.
- **The WM bumps `g_wm_heartbeat` every loop**; `kwatchdog.c` logs
  when it stops. The PIT-stall reboot path is still unreachable by
  construction (the watchdog sleeps on the PIT) — a real fix needs an
  RTC-periodic-IRQ or LAPIC source.
- **`kfree` is still a no-op.** Paint leaks 576 KiB per open/close.
  A real free list is the next big reliability item.

## How it was tested

`tools/qemu_drive.py` with the script `tools/qemu_smoke.txt` (needs
Pillow for the PPM→PNG conversion): boots `build/smolos.img` under `qemu-system-x86_64 -display none -vga
std -serial file:… -qmp unix:…` and drives it over QMP with
`send-key`, `input-send-event` (PS/2 *relative* mouse — the OS has no
tablet driver, so the script tracks the cursor itself and "homes" it
into the top-left corner with a burst of large negative deltas before
every absolute move) and `screendump`. A script language (`wait`,
`key`, `type`, `move`, `click`, `dblclick`, `drag`, `shot`) covers:
Welcome screen → Enter → tour Skip → Start menu → Notepad (typing) →
Minesweeper → Calculator → Control Panel → Turn Off dialog → Games
submenu → 45 s idle. Screenshots of the shipped build are in
`versions/v3.0/screenshots/`. Serial showed no `[sched]`/`WARN`
lines and `[kwd] kernel alive` heartbeats throughout.

## v3.1 addendum — network hardening

Second pass, same day, at the user's request ("I want it to connect to
the internet so in the future it can do SMB and even a web browser").
Only `net.c`, `net_proto.c`, `net.h` and `app_network.c` changed; see
`STABILITY.md` ("v3.1 hardening") and `versions/v3.1/changes.md`.

- **Fuzz first, then patch.** `tools/fuzz_netproto.c` builds
  `net_proto.c` on the host (`#define HOST_FUZZ` skips `io.h`) with
  stubs for `pit_ticks`, `rand32`, `net_mac`, `net_send_frame`,
  `kprintf`, `ksnprintf`, `irq_save_cli`, and hammers `net_proto_rx()`
  under ASan/UBSan. Run it after any parser change:
  `gcc -O1 -g -fsanitize=address,undefined -Iinclude -Isrc/kernel
  tools/fuzz_netproto.c -o build/fuzz_netproto && build/fuzz_netproto
  2000000`.
- **ARP semantics now matter:** `arp_insert(ip, mac, trusted)` —
  `trusted` is only 1 for a reply to our own recent request. If you add
  a protocol that needs to learn neighbours, go through a request, don't
  poke the cache.
- **DNS answers are bound to the query's source port and the resolver
  IP.** A future TCP/HTTP stack should keep that pattern (random source
  ports, reply matched on the 4-tuple).
- **`net_resolve()` returns -1 for a negative answer**; callers should
  stop polling on that.
- **Next milestone is TCP.** Nothing in the desktop build speaks TCP;
  `pihole2_tcp.c` is a passive listener for the Pi-hole web UI and
  isn't linked here. A client-side TCP (SYN/ACK state machine,
  retransmit timer, receive window, `net_tcp_connect/send/recv`) is the
  prerequisite for both SMB and HTTP.

## Things I noticed but did not do

- Control Panel applet labels overlap at 80 px spacing with the 8x8
  font ("Add/Remove Programs" / "Date/Time" / "Recycle Bin").
- No hover feedback on window buttons / taskbar (XP has it).
- The 8x8 bitmap font is the biggest remaining visual gap vs. the
  real thing; a proportional 5x9 or 6x11 font would make every dialog
  look far closer.
- Wallpaper choice in Display Properties is cosmetic only.
- `wm_create` returning 0 (17th window) is now checked in the
  launchers the agents touched; a few app launchers may still ignore
  it (harmless leak of one state struct).

## v3.2 addendum — the heap is real now

The user's roadmap after v3.1 was: (1) real allocator, (2) apps as
user-space processes, (3) libc, then filesystem / lwIP TCP + HTTP
server / observability, skipping drivers and CI, with a stop after each
numbered item. v3.2 is item 1. Everything you need is in `STABILITY.md`
("v3.2 hardening — the kernel heap") and `versions/v3.2/changes.md`;
the points that bite when you touch code next:

- **`kfree` frees.** The "kfree is still a no-op" bullet above is
  history. If you keep a pointer to an app state after its
  `WM_EVT_CLOSE`, that is now a use-after-free — the watchdog's light
  `kheap_check` will log a `CHECK write after free` line if you write
  through it.
- **`kmalloc` zero-fills** (deliberately, see STABILITY.md). Don't
  "optimise" that away without auditing every caller.
- **Large blocks (> 4 KiB payload) are page runs from the PMM** and go
  back on free. That is what user-space process memory (item 2) should
  build on: `pmm_alloc_contig` / `pmm_free_contig` for page tables and
  address-space chunks, not `kmalloc`.
- **Guards are address-keyed**; if you ever move a block (you shouldn't)
  the trailer must be rewritten (`krealloc` does this).
- **Run `tools/test_kheap.c` under ASan** after any allocator change;
  it is the regression test for every detector.
- The watchdog heartbeat now reads
  `heap=usedK/totalK live=N faults=F`. `faults` must stay 0 across the
  smoke script and the Paint churn script; a non-zero value is a bug in
  whatever ran, not in the heap.

## v3.3 addendum — the ISO is an installer

Done at the user's request between roadmap items 1 and 2. Read
`STABILITY.md` ("v3.3 — the installer and the CD boot path") and
`versions/v3.3/changes.md`. Things to keep straight:

- **Image layout changed**: stage2 at byte 2048 (LBA 4), kernel at
  byte 34816 (LBA 68). The Makefile, `boot.asm` (`STAGE2_BYTE`),
  `stage2.asm` (`KERNEL_BYTE`) and `setup.c` (`LAY_*`) all carry these
  numbers; change them together.
- **Never put a mutable variable back into boot.asm/stage2.asm.** Use
  the `absolute` scratch blocks (0x0700 / 0x0800). The installer relies
  on the in-memory copies being pristine and `tools/qemu_install.txt`
  plus a `cmp` against `build/*.bin` will catch you.
- **The CD load window is 574 KiB**, not 575: 31 tail sectors of 2 KiB.
  The Pi-hole kernel is at 555 KiB. If it grows past 574 KiB the CD
  boot fails with "kernel image exceeds the load window" while the
  disk boot still works.
- **`setup.cfg`** is a plain `key=value` file on SmolFS. `setup.c`
  owns it (`setup_first_boot`, `setup_account_name`,
  `setup_check_password`, `setup_computer_name`).
- Test the whole thing with the three scripts in `tools/` (see
  `versions/v3.3/BUILD.md`). Part 1 boots the ISO with `--cdrom` and
  `--boot d`; parts 2 and 3 boot the disk it produced.

## v4.0 addendum — programs are processes (roadmap item 2)

Read `versions/v4.0/changes.md` and `STABILITY.md` ("v4.0 —
processes"). For the next items:

- **Item 3 (libc)** builds on `user/lib/`: `syscall.h` is the ABI,
  `libsmol.c` already has strings, printf, a heap and file calls. A
  proper libc means `<stdio.h>`/`<string.h>`/`<stdlib.h>` headers over
  those, `open/read/write/close` on top of `SYS_FSREAD`-style calls (or
  better, real file descriptors once item 4 gives us a VFS), `malloc`
  aliases, and `main(argc, argv)` in `crt0`. Keep `kernel.h`/`wm.h`
  compatibility so the ported apps keep building.
- **Adding a program**: `user/apps/foo.c` + `USER_APPS += foo` +
  registry entry `{"Foo", col, 0, "foo"}`; a launcher that takes the
  argument uses `APP_FLAGS_foo := -DAPP_LAUNCH_FILE=foo_open`.
- **Apps still in the kernel** need kernel internals (task list, PCI,
  net, WM window list, PC speaker task). Moving them needs new syscalls,
  not new mechanisms.
- **Limits**: 16 processes, 8 windows per process, 64 queued events,
  back-buffer = screen size (3 MiB per window, from the PMM), pack ≤ 8
  MiB, program image below `0x70000000`.
- **Debugging a user crash**: the exception line on serial has the RIP;
  `nm -n build/user/<name>.elf.dbg` maps it. `err=0x5` with `CR2=0` is a
  NULL read (address 0 is a present supervisor page).
- **Never map a `kmalloc` block into a process.** Use
  `pmm_alloc_contig` (page-aligned) with `VMM_PTE_SHARED`.

## v4.1 addendum — the libc (roadmap item 3)

Read `versions/v4.1/changes.md` and `STABILITY.md` ("v4.1 — the libc").

- **Layout**: headers in `user/include/`, sources in `user/libc/`
  (`string.c`, `stdlib.c`, `stdio.c`, `console.c`, `start.c`). Every
  program links all of it; `start.c` is the `main()` entry (C programs
  in `user/progs/`, listed in `USER_PROGS`), `user/lib/appmain.c` the
  launcher entry for GUI apps (`USER_APPS`). `user/lib/libsmol.c` is
  now a thin compatibility layer over the libc.
- **Adding a C program**: `user/progs/foo.c` with `main`, add `foo` to
  `USER_PROGS`, `make`. It appears in `run list` and can be started
  with `run foo args`. No registry entry needed (add one in `apps.c`
  with `exe = "foo"` if it should be in the Start menu).
- **stdio is over SmolFS**: a `FILE` is a whole-file buffer (≤ 48 KiB);
  `fopen("r")` reads it with `SYS_FSREAD`, writes go back on
  `fflush`/`fclose`. When item 4 brings a VFS with directories and big
  files, replace `file_open/file_grow/fflush` in `stdio.c` with real
  descriptors and keep the API.
- **The console** is `console.c` (an ordinary `wm_create` window). It
  pumps the runtime loop (`app_pump(int block)` in `uwm.c`) while
  blocking on input, so the WM's "not responding" kill never fires on
  a program waiting for `stdin`.
- **Formatter**: `format()` in `stdio.c` is shared by `snprintf` and
  the stream printfs (a `sink_t` with a 128-byte staging buffer).
  `%f` is fixed-point up to 9 decimals, round-half-up; `%g/%e` fall
  back to `%f`.
- **Testing**: `tools/qemu_libc.txt` (waits for `[libctest] … ALL
  PASS` on serial). Add checks to `user/progs/libctest.c` when you add
  library functions; it must exit 0.
- **Do not pump per byte.** The first version repainted the console on
  every character (`fputc` per char through `fwrite`); it was 100×
  slower than the sieve it printed. Buffer, then flush on newline.

## v4.2 / v5.0 addendum — memory, FAT32, TCP (roadmap items 4 and 5)

Read `versions/v5.0/changes.md` and `STABILITY.md` ("v5.0").

- **Memory**: `pmm_alloc_frame()` is low zone / identity (page tables,
  heap); `pmm_alloc_frame_user()` and `pmm_alloc_contig_user()` are for
  process memory and may return frames above 1 GiB: touch those only
  through `pmm_p2v()`. Never cast a high frame to a pointer.
- **Files**: kernel code uses `vfs_*` with canonical `/a/b` paths
  (`vfs_normalize` first); `fs_*` is legacy. FAT internals: `fat_ent_t`
  is the handle (first cluster, size, entry slot, chain cursor); after
  a write `ent_sync` rewrites the directory entry. `tools/fat32.py`
  is the reference; if the kernel and the host disagree, the host is
  right. Layout constants live in the Makefile (`PACK_LBA`, `PART1_LBA`)
  and `setup.c` (`LAY_*`): keep them equal.
- **Adding a syscall**: number in `include/smolos/abi.h`, stub in
  `user/lib/syscall.h`, case in `syscall.c` (validate every pointer
  with `uok`/`ustr_ok`), libc wrapper. fds: values `>= SOCK_FD_BASE` in
  the process table are sockets.
- **Network**: `tcp_rx` runs on the net task; API calls run on the
  caller's task; both take `irq_save_cli()` for their whole body. Do
  not call anything that sleeps inside. `park()` is the only place a
  TCP call blocks. Kernel UDP listeners use `udp_register`; user
  datagram sockets share the registry.
- **A new service**: implement `x_set_enabled(int)` + `x_status()`, add
  a key to `services.c` (`parse`, `services_save`, `apply`,
  `services_available`) and a row in `app_services.c`. Off by default.
- **Tests**: `tools/qemu_fs.txt`, `tools/qemu_net.txt` (needs a host
  `python3 -m http.server 8000` in a folder with `hello.txt` and
  `big.bin`, an SNTP server on UDP 1123, and `--nic
  "user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:18080-:80"`), the
  driver's `host <cmd>` script command runs curl during the run. Check
  images afterwards with `tools/fatls.py IMG 6144 --check`.
- **Pi-hole flavour** builds with `-Os` (size limit); it does not link
  `tcp.c`/`socket.c`/`httpd.c`/`ntp.c`/`services.c` (it has its own
  TCP). `net_proto.c` reaches the desktop pieces through weak symbols.
- **Focus in test scripts**: after `run <gui program>` the new window
  has the keyboard; click the Terminal before typing again.

## v5.1 addendum — web hosting, SMB, SSH

Read `versions/v5.1/changes.md` and `STABILITY.md` ("v5.1").

- **Network daemons are user programs** in `user/daemons/<name>/`,
  linked with `user/daemons/common/plat_smol.c` (the only file that
  makes SmolOS system calls) and the crypto in `lib/crypto`. The same
  sources build on Linux with `tools/daemon_host.c` in place of
  `plat_smol.c`: develop and fuzz there first, then run in QEMU.
  Host builds (ASan):
  `gcc -O1 -g -fsanitize=address,undefined -DSMOL_HOST_TEST
  -Ilib/crypto/compat -Ilib/crypto/openssh -Ilib/crypto/smol
  -Iuser/daemons/common user/daemons/sshd/sshd.c tools/daemon_host.c
  lib/crypto/openssh/{chacha,poly1305,smult_curve25519_ref,ed25519,hash,cipher-chachapoly}.c
  lib/crypto/openssh/openbsd-compat/{sha2,md5}.c lib/crypto/smol/*.c
  -o build/host_sshd` (smbd: `-Iuser/daemons/smbd user/daemons/smbd/*.c`,
  crypto `sha2 md5 util hmac md4`). `SMOL_ROOT=dir` is the fake C:\,
  the account is tester/secret; put `port=2222` in
  `dir/system/ssh/sshd.cfg` or `port=4445` in `dir/system/smb/smb.cfg`.
  Then `python3 tools/fuzz_sshd.py`, `python3 tools/fuzz_smbd.py
  127.0.0.1 4445 tester <pw>` (it deletes and renames files on the
  share: only point it at test data).
- **Services start daemons** (`services.c`: `daemon_apply`,
  `services_restart`); a daemon reports one status line with
  `SYS_SVC_STATUS`. Adding one: program in `USER_DAEMONS`, an entry in
  `g_daemons[]`, a row in `app_services.c`, a page like
  `app_netshare.c`.
- **Crypto rules**: never edit `lib/crypto/openssh/*` (they are the
  signed release's files; `lib/crypto/README.txt` has their hashes);
  adapt in `lib/crypto/compat/`. Run `tools/test_crypto.c` after any
  change there.
- **Randomness**: `rand_bytes()` (and `rand32/rand64`, now the same
  CSPRNG) in the kernel, `smol_random()` / `arc4random_buf()` in
  programs (`SYS_GETRANDOM`). The libc `rand()` is a plain PRNG for
  games: never use it for keys or challenges.
- **Killing processes**: `proc_kill` defers the kill while the target
  is inside a non-interruptible system call. A new syscall that holds
  no lock while it waits can be listed in `call_interruptible()`
  (`syscall.c`); one that takes `vlock`/`wm_lock` must not be.
- **Passwords**: `setup.c` keeps `pwhash=pbkdf2-sha256$iter$salt$key`;
  `setup_check_network_login` is the only entry for network logins
  (case-insensitive user, refuses accounts without a password).
  `tools/fatput.py IMG --account U P` (or `--legacy-account`) makes
  test images with an account.
- **Tests added**: `tools/qemu_ssh.txt`, `qemu_share.txt`,
  `qemu_account.txt`, `qemu_kill.txt`, `qemu_web.txt` (see the headers
  for the `--nic` port forwards and image preparation);
  `tools/ntpserver.py` for `qemu_net.txt`. The QEMU driver now retries
  its QMP connection, so several VMs can run at once.
- **Message boxes** word-wrap and size themselves; keep texts in pages
  under ~60 characters per line anyway.

## v5.2 addendum — web browser, HTTPS hosting (roadmap items 1 and 2 of the v5.1 list)

Read `versions/v5.2/changes.md` and `STABILITY.md` ("v5.2").

- **Third-party code, unchanged**: `lib/bearssl` (TLS; `SMOLOS.txt`),
  `lib/stb/stb_image.h` (pictures), `lib/certs/cacert.pem` (Mozilla
  roots via curl). Never edit them; never regenerate the CA list from
  the build machine's store (this sandbox's store contains proxy CAs).
  `sh tools/gen_trust_anchors.sh` turns `cacert.pem` into
  `user/browser/roots.c` with BearSSL's own `brssl ta`.
- **Makefile**: `$(BEARSSL_LIB)` (`build/user/libbearssl.a`, every
  BearSSL source, `BEARSSL_DEFS` turn off OS entropy/time/SSE) is linked
  into the browser and every daemon (`--gc-sections` keeps it out of
  those that do not use it). `BROWSER_CFLAGS_<file>` gives one browser
  file extra flags (`image`: `-fwrapv`). The app pack region of the
  disk image is 2 MiB (`PACK_LBA`..`PART1_LBA`); it is 1.66 MiB now —
  moving `PART1_LBA` changes the installer's layout, so do it with care.
- **Browser layout** (`user/browser/`): `browser.h` is the map.
  Portable: `url.c cookies.c http.c tls.c html.c layout.c image.c
  util.c roots.c`; SmolOS only: `plat_smol.c` (sockets, poll, clock,
  random) and `main.c paint.c ui.h` (window). `tools/browser_host.c` is
  the Linux platform; `sh tools/test_browser.sh` builds everything with
  ASan/UBSan and runs 83 unit checks; `build/host_browser fetch URL`
  loads and prints a page; `build/host_browser fuzz N seeds...` fuzzes
  (`FUZZ_SEED=n` varies the run). Loading never runs inside an event
  handler: handlers call `nav_request()`, the main loop runs
  `do_navigate()` / `load_next_image()`, and every network wait calls
  `bp_pump()` (events + repaint; returns non-zero for Stop / close).
- **Kernel**: `SYS_CONNECT` takes `SMOL_MSG_DONTWAIT` in its 4th
  argument (non-blocking connect; poll OUT = connected, HUP = failed).
  Loopback: `eth_send_ip` queues frames for our own address,
  `net_proto_tick` delivers them; `tcp_rx` accepts our own source only
  while `net_rx_loopback()`; `sock_connect` maps 127/8 to our address.
- **httpsd** (`user/daemons/httpsd/httpsd.c`): service `https`
  (`services.c`, Network Services row, Web Hosting page section,
  `site.cfg` `https_port=`). Files in `C:\system\https`: `cert.pem`,
  `key.pem`, `auto.txt` (present = made here; remade on name/IP
  change), `info.txt` (description + fingerprint for the Web Hosting
  page). Host build like sshd: `gcc -fsanitize=address,undefined
  -DSMOL_HOST_TEST -Ilib/bearssl/inc -Iuser/daemons/common
  user/daemons/httpsd/httpsd.c tools/daemon_host.c
  build/hostbr/libbearssl_host.a` (the archive comes from
  `tools/test_browser.sh`), `https_port=19443` in
  `SMOL_ROOT/www/site.cfg`, then `python3 tools/fuzz_httpsd.py
  127.0.0.1 19443`.
- **Tests**: `bash tools/run_regression.sh OUT` runs every QEMU script
  (15 suites, port-sharing ones in sequence, 4 VMs at a time) and
  writes `OUT/summary.txt`; `tools/browser_testsite.py` is the web site
  the browser tests use (http + four https variants + a test CA).
  New driver ops: `mark` / `waitmark`. The Start menu grows upward:
  adding a pinned item moves every item (scripts click Terminal at
  100,422), so v5.2 replaced Solitaire (still under Games) with the
  browser instead of adding a row.

## v5.3 addendum — SFTP and scp (roadmap item 3 of the v5.2 list)

Read `versions/v5.3/changes.md` and `STABILITY.md` ("v5.3").

- **Where**: `user/daemons/sshd/sftp.c` (SFTP v3 subsystem + the shared
  path check `xfer_path()`), `scp.c` (classic scp `-t`/`-f`),
  `sftp.h` (their interface). `sshd.c` only glues them to the channel:
  `xfer_start()` grows the window to `XFER_IN_MAX`, `xfer_pump()` runs
  them while there is room and reopens the window as input is used.
  Their output goes through `xfer_out()` (raw, no CR/LF translation).
- **Tests**: `bash tools/test_sftp.sh` (host, ASan, real OpenSSH
  clients, 64 checks, uses a key login because `sftp -b` refuses
  passwords); `tools/fuzz_xfer.c` (in-process fuzzer, build line at
  its top); QEMU suite `sftp` in `tools/run_regression.sh`
  (`tools/qemu_sftp.txt`, checks the copied files on the disk image).
  `tools/daemon_host.c` has `SMOL_SLOW_SEND=bytes` for a slow network.
- **Version strings**: sshd now takes its version from
  `include/smolos/version.h` (the host build needs `-Iinclude`).
- **Still to do**: items 4 (user accounts + permissions) and 5
  (drivers: sound, USB, AHCI) — see `HANDOFF.md` at the top of the
  repository.


## v5.4 addendum — user accounts (item 4), the security audit, web pages

Read `versions/v5.4/changes.md` and `STABILITY.md` ("v5.4").

- **Accounts**: `src/kernel/users.c` (the kernel side: load/save
  `C:\system\users.cfg`, logins, changes, homes, migration from the
  v5.1–v5.3 `setup.cfg` account and `smb.cfg` sharing password),
  `users_db.c` (parse/format, pure code), `acc.c` (the path rules, pure
  code), `session.c` (who is at the desktop; Log Off), `logon.c` (the
  Welcome screen, run by the window manager task), `app_users.c`
  (Control Panel > User Accounts). Every task has `uid`
  (`task_set_uid`, `cred_current`); kernel code that must reach system
  files for a user wraps the call in `cred_enter_system()` /
  `cred_leave()`. `vfs.c` checks every path call through `acc()`.
  Demo mode: no `users.cfg` and no old `setup.cfg` account = one
  Administrator "user" (uid 1000) without a password.
- **Syscalls added** (`include/smolos/abi.h`): `SYS_SETUSER` 65 (SYSTEM
  only), `SYS_USERINFO` 66, `SYS_SHAREHASH` 67 (SYSTEM only),
  `SYS_ACCESS` 68; `SYS_AUTH` is SYSTEM only now and returns the uid.
  The daemons' platform layer has `plat_become()`, `plat_user()`,
  `plat_share_hash()`, `plat_access()`; `tools/daemon_host.c` applies
  `acc.c` to every file call for the user the host daemon acts as
  (`SMOL_USERS="name:pw:admin|standard[:sharepw],..."`).
- **Tests**: `tools/test_access.c` (rules, 4 000 000 random checks
  against a reference), `tools/test_users.c` (users.cfg parser),
  `tools/test_sftp.sh` (108 checks, two accounts), `tools/test_smb.sh`
  (new: three accounts, 50 checks incl. `fuzz_smbd.py` as a Standard
  user), `tools/fuzz_xfer.c` (users + a digest of protected files),
  `tools/fuzz_fat32.c` (new: damaged volumes, watchdog),
  `tools/fuzz_netproto.c` (+ SYN flood / reset checks),
  `tools/test_browser.sh` (88 checks, pins). QEMU: new suites `users`
  (two accounts, Log Off, Standard-user refusals), `webpages` (headless
  Chromium through Playwright against both web servers:
  `tools/web_pages_check.js`, site in `tools/websuite/`) and `pihole`
  (the Pi-hole edition's admin page; needs `make BUILD=build-pihole
  PIHOLE=1` first). `tools/fatput.py --users SPEC` writes a v5.4
  `users.cfg` for tests. The older scripts `cd \` first where they rely
  on `C:\` (the Terminal starts in the user's home now).
- **Web servers**: `src/kernel/httpd.c` is a non-blocking state machine
  per connection now (16 slots, keep-alive); it sleeps in
  `task_nap_ms()` and `tcp_watch()` / `tcp_listen_watch()` wake it.
  Content types for both web servers: `include/smolos/mime.h`.
- **Limits raised**: per-process fds 128, VFS handles 256, sockets 64,
  TCP connections 64; the daemons budget their own files (sftp 12 per
  connection; smbd 16 per connection, 48 in all).
- **The user decides the order of work.** (v5.5: **Never work on the Pi-hole edition** (the owner, 2026-09-24: "Never do the pihole, forget about it").) Next is the "Server edition" (web setup and admin UI like
  Synology DSM): the user's 20 answers and the plan are in `HANDOFF.md`
  and `docs/SERVER_PLAN.md`.

## v5.5 addendum — the Server Edition

Read `versions/server-v5.5/changes.md` (the Server line's first
release; `versions/v5.5/` is the Desktop Edition from the same tree),
`STABILITY.md` ("v5.5") and `docs/SERVER_PLAN.md` (the owner's 20
answers, the plan, and a status table saying what differs from it).

- **The flavour**: `make BUILD=build-server SERVER=1` (`-DSERVER_BUILD`).
  It is the desktop edition's code (DESKTOP_C) plus `src/kernel/srv_*.c`
  (SERVER_C: `srv_console.c` the VM-screen status page, `srv_serial.c`
  the serial console), with the web admin on by default and no desktop
  on the screen unless switched on (`setup.cfg desktop=1`). The Pi-hole
  build has none of it: every shared-file change is `#ifndef
  PIHOLE_BUILD` and its kernel stays 572 713 bytes (rebuilt, it differs
  from the committed one only in the build date and its CRC). Releases
  go to `versions/server-vX.Y/` (one flavour per folder), numbered like
  the tree.
- **webadmind** (`user/daemons/webadmind/`, a ring-3 daemon like sshd,
  run as SYSTEM, `plat_become(uid)` for everything done for the
  signed-in Administrator): `webadmind.c` HTTP/1.1 + TLS (BearSSL)
  connections, pipelining, lingering close, bodies streamed to files,
  actions after the answer went out (restart/shutdown); `api.c` routes,
  sessions (cookie + CSRF + Origin + Host checks), sign-in with pauses,
  accounts, info/stats/log, the web terminal, power; `files.c` File
  Station; `settings.c` Control Panel (each section runs Terminal
  commands through `SYS_SHELL`, so SSH can do the same), export/import;
  `update.c` update upload/apply/discard; `cert.c`; `ui/` the web
  desktop (plain HTML/CSS/JS, no frameworks), turned into the generated
  `ui_assets.c` (gzip) by `tools/gen_webui.py` — commit the generated
  file with the UI change.
- **Kernel pieces**: `SYS_ACCOUNT` 69, `SYS_STATS` 70, `SYS_KLOG` 71;
  the kernel log ring (`klog.c`); `netcfg.c` + `mdns.c` + the
  fixed/fallback address in `net_proto.c`; `shutdown.c` (clean
  shutdown); `acpi.c` (FADT, power button on the SCI); `qga.c` (QEMU
  guest agent: a *polled* legacy virtio-console with the multiport
  protocol); `srv_serial.c`; `update.c` + `update_fmt.c` (update files;
  `update_fmt.c` is pure code, also built on the host); `vfs_grow.c`
  (C: made again over a bigger disk, with a rescue copy at the disk's
  end). New Terminal commands: `hostname`, `net`, `desktop`,
  `timezone`, `date set`, `log`, `services restart|config`,
  `shutdown`, `restart`, `update check|apply`, `disk [grow [off]]`.
  `services.cfg` has `webadmin`, `serial`, `qga`, `tz` besides the old
  switches.
- **Update files**: `tools/mkupdate.py`, made by `make` next to each
  image (`build*/smolos-5.5-<flavour>.sup`; not for Pi-hole). Header
  layout in `update_fmt.h`. The kernel checks everything a boot checks
  (kernel header CRC, pack CRCs, sizes against the disk layout) before
  writing; the web admin keeps the upload at `C:\system\update.sup`.
- **Tests**: host — `tools/test_webadmin.sh` (149 API checks + an HTTP
  fuzzer, ASan/UBSan; `tools/daemon_host.c` has stand-ins for the
  kernel commands the web admin runs, including the real update
  checker), `tools/test_printf.c`, `tools/test_update.c`,
  `tools/fuzz_mdns.c` (the real mDNS responder: 2 000 000 packets, 77
  checks), `tools/test_klog.c` (the kernel log ring: forged lines, long
  lines, control characters); QEMU suites
  `server` (Chromium: `tools/server_ui_check.js`, 64 checks, 34
  screenshots), `vm` (`tools/test_vm.py`: guest agent, agent off, power
  button, serial console, no serial port, an update installed through
  the web admin, an install from the Server CD), `lan`
  (`tools/test_lan.py`: a raw-Ethernet LAN peer over `-netdev socket`),
  `grow` (`tools/test_grow.py` + `tools/storage_ui_check.js`). The same
  VM features ship in the Desktop Edition: `python3 tools/test_vm.py
  build/smolos.img OUT desktop` (agent, power button, `update` over
  SSH) and `python3 tools/test_grow.py build/smolos.img OUT desktop`
  (`disk grow` over SSH, no grow by itself) run them there (suites
  `vmdesk`, `growdesk`); suite `upgrade` (`tools/test_upgrade.py`)
  repairs versions/v5.4's disk with the new CD. 25 suites in all.
  `tools/qemu_drive.py` gained
  `serial_sock=` (COM1 on a unix socket, output still in serial.log),
  `serial_none=`, and the script verbs `qmp` and `waitexit`.
- **Lessons learned the hard way** (each cost an hour tonight):
  - `ksnprintf` never advanced its format pointer once the buffer was
    full (`EMIT(*fmt++)` skipped its argument): any too-long output
    spun for billions of rounds, since v1.2. Fixed; `test_printf.c`.
  - A polled PCI device still raises its interrupt line, and QEMU puts
    virtio-serial on IRQ 11 with virtio-net: nobody clearing it storms
    the CPU. `irq_dispatch` now clears qga's ISR; a new polled device
    must do the same (or never enable its interrupts).
  - Nothing may sleep before `sched_start()`: `task_sleep_ms` in an
    `*_init()` hangs the boot. Put the waiting into the device's task.
  - A fresh system has one account (the password-less demo "user"):
    "no account made yet" is `users_demo()`, not `users_count() == 0`.
  - Anything that must run before C: is trusted (finishing an
    interrupted grow) runs before `fs_init()` and `users_init()`.
  - QEMU's socket chardev sends every UART byte as its own packet: a
    test client must read all the time or the guest's output stalls.
  - HTTPS in the Server Edition starts once the random generator has
    entropy (QEMU without `rdrand`: ~64 interrupts); tests poke the
    plain port until "listening on port 5001" appears.
- **Sizes**: server kernel 558 KB, desktop 548 KB; stage2 loads at most
  574 KiB (587 776 bytes, `LAY_KERNEL_MAX`), so about 29 KB are left
  for the Server Edition's kernel. Move code to ring 3 before it runs
  out.
- **The owner decides the order of work.** **Work only on the Server Edition**: never on the Pi-hole edition (the owner, 2026-09-24: "Never do the pihole, forget about it") nor on the Desktop Edition (frozen at v5.5 the same day); no
  item-5 drivers unless asked.

## server-v5.6 addendum — several cores, memory (Server Edition only)

Read `versions/server-v5.6/changes.md`, `docs/SERVER_V56_PLAN.md` (the
phases with their measurements) and `STABILITY.md` ("v5.6 — more than one
core": what may run where, the lock order, the hop). The Desktop Edition
stays at v5.5 and the Pi-hole edition at pihole-v2.0; shared files carry
the new code under `#ifdef SERVER_BUILD` (or it is harmless with one core).

- **Cores** (`srv_smp.c`, `ap_boot.asm`): the MADT, up to 8 cores, a TSS
  per core (`cpu_id()` reads it back with STR), the local APIC timer on a
  core only while it has work, wake-up IPIs (`smp_kick`), the TLB
  shootdown (`smp_tlb_shootdown`, callers take turns), `cpu`, `cpu ping`,
  `cpu selftest`. `srv_ioapic.c`: the I/O APIC (the card's interrupts to
  the network's core). `srv_cpu.c`: core modes (kernel, shared, reserved)
  and roles, `C:\system\cpu.cfg`, `cpu set`, `cpu pin`.
- **The scheduler** (`task.c`): one run queue over all cores under
  `g_sched` (a ticket spinlock), per-core idle tasks, `task_hop(core)`
  (the running task continues on that core), homes (`t->home`) and moves
  (`t->want`), borrowing by idle cores (`stealable`, `pick_next`), pins.
  A program's system call hops to core 0 and back (`isr.c`, `syscall.c`);
  a socket call to the network's core (`net_own.h`: `NET_GATE`).
- **Locks** (`spinlock.h`): ticket locks with owner checks and
  `spin_held_here()`; the kernel log, the heap, the page allocator and the
  random numbers are safe from any core (host tests under ThreadSanitizer:
  `tools/test_spinlock.c`, `tools/test_klog_mt.c`).
- **Memory** (Phase 6): `srv_bcache.c` (the disk cache below `fat32.c`:
  write-through, 4 KiB blocks, CLOCK eviction, given back on pressure),
  `srv_mm.c` + `mm.h` (regions, pages on first use with fault-around,
  `proc_user_prepare` pointer checks that pin, commit, `mm_discard`),
  `srv_swap.c` (the encrypted swap file: ChaCha20 + Poly1305 from
  `lib/crypto/openssh`, unchanged; the pager), `srv_mem.c` (`memory.cfg`,
  `mem`, `swap`, `cache`), `pak.c` (shared code: the app pack on page
  boundaries), `proc_int.h` (`struct proc`). `mem.c`: zones with marks
  (reserve, low, high, cache floor), `pmm_alloc_frame_cache`, pressure.
- **Build**: the Server build writes `.d` files (`-MMD -MP`): a changed
  header rebuilds what includes it (a stale object once disagreed about a
  struct's size). `kernel.bin` is LZ4 (`scripts/lz4k.py`), stage2
  unpacks it.
- **Tests**: `SMP=N tools/run_regression.sh OUT` (every VM with N cores);
  suites `srvsmp` (1/2/4/8/12 cores), `srvmem`, `srvswap`; `tools/bench_srv.py`,
  `tools/soak_srv.py`.
- **Lessons learned in the release runs**:
  - A header change must rebuild what includes it: a struct grew and
    stale objects disagreed about its size (a heap overflow). The Server
    build writes `.d` files now; the desktop build still needs `make clean`.
  - Programs touching new memory spend most of their time waiting for
    core 0 (their page faults). A test that looks at "which core runs
    what" must look over the whole run, not a few times at the start.
  - Anything that decides where a task goes back to after core 0 must
    read the task's home again (a pin may have changed it meanwhile).
  - Output that must stay whole (a kernel log line on the serial port)
    must not be interrupted by a task switch on the same core.

## VM Station and Container Manager addendum (after server-v5.6)

Read `docs/VM_STATION.md` (for users and maintainers) and
`HANDOFF_CHECK.md`. Server Edition only, off until an Administrator
uses it.

- **The VMs** (`srv_vm.c`): the `vm` command, a task per VM that starts
  on core 0 (memory, files, loading Linux: the boot protocol, a zero
  page, a GDT and identity page tables), moves to its reserved core,
  turns SVM on there and runs the guest (`vm_svm_run`: VMSAVE/VMLOAD
  around VMRUN). Guest memory is 2 MiB pieces of the high zone
  (`pmm_alloc_2m`), zeroed, mapped with 2 MiB nested pages; the server
  touches it only through `vm_gp` / `vm_copy` (they check the range).
  Every port and MSR traps except the MSRs VMLOAD/VMSAVE switch; string
  port I/O, paging off, a triple fault stop the VM, never the server.
- **The small PC** (`srv_vm_dev.c`): 8259 pair, 8254, two 16550s (COM1
  the console, COM2 the agent), CMOS, kvmclock, PCI with legacy virtio
  disks (SIZE_MAX 1 MiB, SEG_MAX 126, FLUSH) and a virtio-net card.
  Disk requests: about 1 MiB a turn of the VM's loop (`vmdev_work`),
  straight to the file's runs of sectors (`blk_direct`, the ATA driver,
  no flush per write; the guest's FLUSH and the VM's stop flush).
- **Hooks in shared files** (all Server-only): `vfs.c` (`vfs_prealloc_new`
  for new disks, `vfs_vm_disk` pins a running VM's disk files), `mem.c`
  (`pmm_alloc_2m`), `net.c` (the bridge: `vm_net_host_tx`, the rx
  drain), `kernel.c` (`vm_boot`, `vm_net_poll`), `shutdown.c`
  (`vm_stop_all`: Container Manager's agent powers its VM off first).
- **Container Manager**: `srv_ct_ovl.h` is made by `tools/mk_ct_ovl.py`
  (the apkovl: Alpine's settings, the start script, the agent); the
  kernel's `vm containers` checks the two Alpine files against pinned
  SHA-256s (`srv_sha256.c`, OpenSSH's sha2.c). The web admin's
  `APPS.vmstation`, `vmconsole`, `containers` (`ui/apps.js`).
- **Lessons learned**: a virtio device must say its segment limits
  (Linux sent 1.25 MiB, refused: ext4 lost data); serve device work in
  bounded turns or the guest stalls ("soft lockup"); OpenRC starts no
  service from inside a runlevel it is still running; a guest's disk
  through the FAT layer (a flush per write) is 50 times slower than
  its sectors directly.

## The app pack compressed (after server-v5.6, Server Edition only)

The pack's region on the disk (LBA 2048 to 6143, 2 MiB) had 27 KiB left.
It cannot move: the disk layout would change, and existing servers could
not update. So the Server Edition's pack now holds its programs
LZ4-compressed: 1 202 176 bytes instead of 2 069 760 (the 39 programs are
2 067 848 bytes unpacked), and 874 KiB of the region is free.

- **The format** (`tools/mkpak.py --lz4`; only the Server build passes it,
  `PAK_FLAGS` in the Makefile): still `SMOLPAK1`, the same header and
  entries. A program stored compressed has its unpacked size in its
  entry's `pad` field (0: stored as it is), and its bytes are a u32 CRC-32
  of the program followed by the program as one LZ4 block
  (`scripts/lz4k.py`'s compressor, the one that packs `kernel.bin`; mkpak
  checks every round trip). An entry's `crc32` is over the bytes as
  stored, so server-v5.6's update check (`pack_ok` in `update_fmt.c`,
  which never reads `pad`) accepts the new pack in a normal update file.
  Without `--lz4` mkpak writes the very pack it wrote before.
- **Unpacking** (`pak_share` in `pak.c`): every program is unpacked into
  its page-aligned place in the shared run (its size taken from `pad`)
  by `srv_lz4.c`, a bounds-checked LZ4 block decoder (pure C, also built
  on the host). It must come out with the size and CRC-32 the pack says;
  one that does not is left out (the log says it is corrupt) and the
  others run. The kept entries then describe the programs as they run:
  `pak_find` hands out the plain ELF, `mem verify` checks the unpacked
  copies against those CRC-32s. With no run that long free, each program
  is unpacked into heap memory of its own (not shared). Before
  `pak_share`, only a program stored as it is can be found. A CD boot
  keeps the pack as stored: Setup writes it to the disk unchanged.
- **Tests**: `tools/test_lz4.c` (ASan and UBSan; its build line is at the
  top); `tools/test_srv_upgrade.py` (the `srvupgrade` suite:
  server-v5.6's image updated to this build through its web admin);
  `tools/test_srv.py`'s `boot` part damages two programs in a copy of
  the image (both are left out, the others run) and stores every other
  program as it is in another (both kinds run). A kernel built with
  `KDEFS=-DPAK_TEST_NO_RUN` (in its own `BUILD` folder) acts as if no
  run of pages were free, for the path where each program gets heap
  memory of its own.
- **If the region fills up again**: the programs are compressed one by
  one; the whole pack as one block is 872 155 bytes, because the small
  programs share their C runtime. One shared dictionary (e.g. libctest's
  bytes, stored once, that every block may copy from) would get about
  893 000; the decoder would need a dictionary, and a program could then
  not be unpacked without it.

## server-v5.7 addendum — SATA, more disks, exFAT, the write cache, Intel VT-x (Server Edition only)

The owner asked (2026-09-25): "make it bootable with sata, and be able to
add different drives, also make ram cache and make it exfat, make room
for new features ... make it able to run intel ... Also fix the bugs".
Read `versions/server-v5.7/changes.md`, `docs/STORAGE.md`,
`docs/VM_STATION.md` and `STABILITY.md` ("v5.7 — disks, exFAT, the write
cache and Intel VT-x"). The Desktop Edition stays at v5.5 and Pi-hole at
pihole-v2.0: the new code is in `srv_*.c` files or under
`#ifdef SERVER_BUILD` in shared ones.

- **Disks** (`srv_bdev.c`, `srv_bdev.h`): every disk and CD drive, the
  system disk among them; `sysdisk_*` (macros in `kernel.h`) is "the
  disk" for shared code. `srv_ahci.c`: SATA disks and CD drives. `ata.c`
  (Server): 48-bit LBA, so an IDE disk may be bigger than 128 GiB, and
  `ata_reset_by_other()` after `atapi.c`'s probe resets the channel.
- **Volumes** (`srv_vol.c`, `srv_vol.h`): C: and up to 7 more at
  `C:\Volumes\<label>`; the `volume` command (`volume list` also prints
  `disk ...` lines that the web admin reads), `df`. `vfs.c` sends a path
  under `/Volumes/<name>` to its volume and calls the volume layer under
  its lock. `SYS_VOL_SPACE` (73): a volume's size and free space, for File
  Station's uploads, SMB and SFTP (`plat_vol_space`).
- **exFAT** (`srv_exfat.c`, `exfat.h`): pure C over callbacks. Host test:
  `tools/test_exfat.c` (its build line is at the top: ASan + UBSan; modes
  `all`, `fuzz`, `--fsck`). `tools/exfat.py` reads and writes exFAT images
  on the host (the QEMU tests check volumes with it and with `fsck.exfat`).
- **The write cache** (`srv_bcache.c`): writes of kind `BC_DATA` and
  `BC_META` wait in memory, `BC_THROUGH` (FAT32) do not; the flush task;
  `cache write on|off`, `cache config`; `memory.cfg` `wcache=on|off`
  (`srv_mem.c`, which also writes the file for Storage Manager).
- **C: as exFAT**: Setup formats C: as exFAT (`setup.c`,
  `vfs_remake_volume_fs`); the shipped image's FAT32 C: becomes exFAT at
  the first start, a set-up server's at `disk convert` (`vfs_grow.c`: the
  grow's archive with a file system byte in its header). `vfs_sync()`
  writes everything and marks the volumes clean (Setup, the grow).
- **Web admin**: Storage Manager (`ui/apps.js`, `APPS.storage`: C:,
  volumes, disks, the cache), `settings.c` sections `disk`, `volume`,
  `cache`; `api.c` adds `volc` (C:'s file system) to the info.
- **Intel VT-x** (`srv_vmx.c`): VM Station's second backend; `srv_vm.c`
  picks it when the processor has VT-x and no AMD-V (`vm probe` says
  `hv=`). Shared with AMD's: the devices, `vm_msr_other`, `vm_npt_map4k`
  (EPT leaves take the memory type bits), `vm_idle`. `vm_t.vmx` and
  `vm_vmx_t` in `srv_vm.h`.
- **Bochs** (Intel VT-x cannot be emulated by QEMU): `tools/bochs_drive.py`
  starts the server image under Bochs 2.7 (a Haswell model by default,
  `--cpu ryzen` for AMD-V), signs in on the serial console and runs a
  script (`tools/bochs_vmtiny.txt`: VM Station's test guests;
  `tools/bochs_vmtiny_amd.txt` for Bochs's AMD-V, without the guests its
  AMD-V gets wrong);
  `--cpuinfo` decodes a model's VMX/SVM capabilities
  (`tools/bochs_cpuinfo.asm`). `tools/bochs_alpine.py` boots Alpine Linux
  in a VM there (the test guests take no interrupts; Linux does).
- **Also**: `acc.c` lets Administrators rename inside
  `C:\system\vms\NAME\` (Container Manager's download) and has the
  `C:\Volumes` rules (`tools/test_access.c` checks both); `tcp.c`
  (Server) takes 32 KiB before a client must wait (was 8 KiB); the LZ4
  app pack (the addendum above) and the code review's fixes to VM
  Station and Container Manager are in this release too.
- **Tests**: new suites `sata`, `volumes` and `wcache` in
  `tools/run_regression.sh` (`tools/test_sata.py`, `test_volumes.py`,
  `test_wcache.py`); `test_grow.py` converts C: (and cuts the power
  while it does); `test_vm.py`'s CD install checks the exFAT C:.
- **Lessons learned**:
  - QEMU runs with `-no-reboot`: a guest's restart ends QEMU, so a test
    waits for QEMU to exit and starts it again.
  - While a serial console session is open the kernel's messages do not
    go to COM1 (`serial_quiet`): look for them in `C:\system\system.log`
    or in the boot's log before the sign-in.
  - FAT32 keeps labels in capitals: a FAT32 volume made as `data` is
    `C:\Volumes\DATA`.
  - A test that cuts the power leaves the volume marked dirty; start it
    again and shut it down cleanly before checking it on the host.
  - A repair must converge: after `exfat_check` repairs, a second check
    and `fsck.exfat` must find nothing. Three cases did not at first (a
    folder whose size rounded to less than a cluster, an entry whose
    type became the end marker when marked unused, a wrong NameLength).
  - Uploads were held by the 8 KiB TCP window, not by the disk: measure
    the disk with a copy on the server itself.
  - Bochs 2.7 never stops a guest that spins with interrupts off, on
    AMD-V or VT-x: at a VM entry it loads the guest's RFLAGS before it
    is in guest mode and looks at the interrupt mask again only when IF
    changes, so the host's `cli` keeps its interrupts masked. Processors
    and KVM stop it; QEMU's AMD-V test checks it. Its AMD-V also checks
    a CR0 value before the CR0 intercept, and resets itself at a triple
    fault before the SHUTDOWN intercept. Read Bochs's source before
    blaming VM Station for something only Bochs does (the Debian package
    `bochs_2.7+dfsg.orig.tar.xz` has it).
  - A test's pass line must match what the guest can really print:
    `rdinit=/bin/sh` has only the shell's built-ins (no `cat`, no
    `/proc`). A first version of `bochs_alpine.py` waited for `cat`'s
    output and reported "no answer" while the guest had answered.
