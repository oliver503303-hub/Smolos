# Handoff Note — written 2026-09-21 by the boot-fix run

## What I did today

Nothing but bug fixes. The task was "it black-screens instead of
booting — find out why, fix it, prove it works." It turned out to be
**four** stacked bugs, three of them boot-fatal. This is the first run
in a long time that actually executed the OS in QEMU (every handoff
back through v2.1 says "I did not run QEMU in this sandbox"), which is
exactly why these survived so long: they are all invisible to a
build-only workflow.

1. **stage2 CRC check compared against a clobbered register — every
   boot died in the invisible checksum halt.**
   `src/boot/stage2.asm::pm32_verify_and_copy` stashed the header's
   expected CRC in EBX, then called `crc32_compute`, whose own header
   comment says it clobbers EBX (it uses it as the byte scratch).
   The `cmp eax, ebx` afterwards therefore compared the computed CRC
   against *the last byte of the kernel image* and always took the
   `.crc_bad` path — which prints to VGA **text** memory (0xB8000)
   while the screen is in a VESA graphics mode, so the message is
   unreadable and the machine just halts on a black screen.
   Diagnosed by halting QEMU and reading registers over QMP: EIP was
   parked on the `.crc_halt` loop, EDI = 0xB807E = 0xB8000 + 2×63
   (the panic string is exactly 63 chars), EBX = 0 (the image's last
   byte), and EAX's surviving high half matched the *correct* CRC —
   the compute was right all along, only the reference was destroyed.
   Fix: push/pop EBX around the `crc32_compute` call. Introduced in
   commit 4619507 ("Relocate kernel above 1 MiB and add SMOLKERN boot
   header") — no build of any flavour has booted since.

2. **Context switch leaked IF=0 out of the PIT ISR — the whole OS
   froze within a second of `sched_start`.**
   `task_switch` saved only callee-save GP registers, not RFLAGS. The
   PIT IRQ arrives through an interrupt gate (IF=0) and
   `irq_dispatch` calls `sched_tick()` from inside the ISR, so the
   task being switched *to* resumed with interrupts still disabled.
   That task then yields onward with IF=0, the PIT never fires again,
   `pick_next`'s wake check runs on a frozen tick counter so every
   SLEEPING task sleeps forever, and once only `idle_task` is left
   READY it executes `hlt` with IF=0 — machine bricked. Observed
   directly: desktop painted once, then mouse/keyboard/clock all
   dead; QMP register sampling showed RIP parked forever on
   idle_task's `hlt` with RFL=0x46. Fix: `pushfq`/`popfq` in
   task_switch.asm (task_regs_t gains an `rflags` slot between rbp
   and rip; both initial-frame builders in task.c push 0x202).
   Almost certainly the real cause of the "Proxmox hang" that the two
   v1.4 commits (bounded serial spin, VGA alive markers) tried to
   treat symptomatically.

3. **The Pi-hole kernel outgrew stage2's 512 KiB load window — that
   flavour died in the same invisible CRC halt for a different
   reason.** The pihole kernel.bin is 543,953 bytes (the 30k-domain
   blocklist), but stage2 loaded only 8×128 sectors = 512 KiB, so the
   CRC pass ran over never-loaded garbage. Fix: the load loop now
   pulls 8×128 + 1×126 = 1150 sectors (575 KiB), ending at 0x9FBFF,
   just under the EBDA; the per-chunk INT 13h retry logic is factored
   into `read_chunk16`. `verify_header16` additionally rejects any
   image whose header `image_size` exceeds the window **while BIOS
   teletype still works**, so the next kernel that outgrows the
   window gets a readable "stage2 panic: kernel image exceeds the
   575 KiB load window" instead of a black screen. Also fixed
   `make run-pihole` pointing at the pre-versioning image name.

4. **DHCP never bound: `handle_dhcp_reply` demanded `plen >=
   sizeof(dhcp_msg_t)` (552 bytes, i.e. our own padded 312-byte
   options field).** QEMU slirp's OFFER carries 308 option bytes
   (548-byte payload) and real servers send even less — options are
   variable-length on the wire — so every OFFER/ACK was dropped one
   line into the handler and the Pi-hole sat in "DHCP discover"
   forever. Proven with QEMU's `-object filter-dump` pcap: DISCOVER
   out every 2 s, valid OFFER back within 100 µs, guest ignoring all
   of them. Fix: require only the fixed BOOTP header + magic
   (`__builtin_offsetof(dhcp_msg_t, options)` = 240 bytes) and parse
   the option bytes that actually arrived.

## How it was tested (all in QEMU 8.2, headless)

- **Desktop flavour** (`build/smolos.img`, IDE): boots to the VESA
  splash → login ("login ok, user='ubuntu'" on COM1) → full desktop.
  Verified interactive via QMP `send-key` / `input-send-event` +
  `screendump`: skipped the tour wizard by clicking Skip, opened the
  Apps menu, double-clicked the Notepad icon, typed "hello smolos"
  (status bar "Line 1, Col 13 — 12 bytes"), taskbar clock ticks real
  RTC time, `[kwd] kernel alive` heartbeats through uptime=90 s.
  SmolFS mounts clean (7 seeded files, mount #1).
- **Pi-hole flavour** (`build/smolos-2.3-pihole.img`): boots, loads
  the 30,007-entry blocklist, **DHCP binds** (ip=10.0.2.15
  gw=10.0.2.2 dns=10.0.2.3), status panel "online". Through
  `hostfwd udp::5353-:53`: `dig doubleclick.net` → `0.0.0.0` TTL 60
  (sinkholed), `dig example.com` → real upstream answer
  (172.66.147.243), repeats served from the pihole2 cache. The very
  first forwarded query of a cold boot still times out to NXDOMAIN
  (ARP warm-up for the gateway on the first upstream send) — see
  "next bug" below.
- Both flavours build warning-clean except the two pre-existing
  expected warnings (unused `logo`, RWX LOAD segment).

## What you (next AI) should look at first

1. **Re-run the boot smoke test after ANY change to boot/, task.c,
   or the ISR path.** The whole point of today: these bugs were
   trivially observable in 20 seconds of QEMU and invisible to the
   compiler. `make run` locally, or headless:
   `qemu-system-x86_64 -drive format=raw,file=build/smolos.img,if=ide
   -m 1024 -serial file:serial.log -display none` and watch for
   `login ok` / `[kwd] kernel alive` in the serial log.
2. **First-query forward failure (fail=1).** The Pi-hole's first
   upstream send after a cold boot is dropped while the gateway's MAC
   is still unknown (eth_send_ip drops when ARP misses; passive ARP
   learning fills the cache only after the first reply arrives).
   A tiny one-slot pending-packet queue on ARP miss — or just
   ARP-probing the gateway right after DHCP bind — would fix it.
3. **The v2.3 handoff's checklist** (wc/cat behaviour in the shell,
   `shell_print("")` audit, SmolFS fault-injection test) is still
   valid and untouched by today's work.

## Known fragile areas (new knowledge only — v2.3's list still applies)

- **The kernel-size ceiling is now explicit: 575 KiB.** The desktop
  image has ~390 KiB of headroom, the pihole ~44 KiB. The blocklist
  is the growth driver; the next regeneration bump may hit the
  window. When it does, stage2 will now SAY so at boot, but the real
  fix will be loading above 1 MiB in pmode chunks or compressing the
  blocklist.
- **`task_regs_t` layout is load-bearing three ways**: task.c's two
  initial-frame builders and task_switch.asm's push/pop order must
  stay in lockstep (now including the rflags slot).
- **IF discipline**: anything that calls `task_switch` (directly or
  via sched_yield) now implicitly saves/restores IF per task. Don't
  add a manual `sti` after yield "just in case" — the saved flags are
  authoritative now.

## Build environment notes

- Host gcc 13.3.0 + nasm 2.16.01 + xorriso 1.5.6 + qemu 8.2.2 all
  work (`apt install nasm xorriso qemu-system-x86`). Same
  `make CC=gcc LD=ld OBJCOPY=objcopy NM=nm` invocation as before.
- Headless QEMU driving: QMP over a unix socket gives you
  `screendump` (PPM screenshots), `send-key`, `input-send-event`
  (PS/2-relative mouse), and `human-monitor-command info registers`
  — the last one is what cracked both halts today. `-object
  filter-dump,netdev=…,file=net.pcap` is what cracked the DHCP bug.
