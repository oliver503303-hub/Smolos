# Check everything: handoff from the server-v5.6 session

This file is for the next AI session. The owner will say something like
"read HANDOFF_CHECK.md and check everything". Do that: go through
section 4 in order, run what it says, compare with what it expects, and
report plainly what passed, what failed and what you could not run.
Fix only what is broken, and keep to the owner's rules (section 1).

Read also: `HANDOFF.md` (what is left to do), `NOTES_FROM_LAST_AI.md`
(how the code is organised, one addendum per release), `STABILITY.md`
(the rules the kernel follows; "v5.6 — more than one core"),
`docs/SERVER_V56_PLAN.md` (every phase with its measurements) and
`docs/VM_STATION.md` (VM Station and Container Manager).

## 1. The owner's rules (do not break them)

- Work only on the **Server Edition** (the DSM-style one, built with
  `make BUILD=build-server SERVER=1`). The Desktop Edition is frozen at
  v5.5 and Pi-hole at pihole-v2.0: don't build, test, fix or change them.
  Shared files carry Server-only code under `#ifdef SERVER_BUILD` (or it
  is harmless with one core).
- Never work on the Pi-hole edition or bring it up.
- Network services are OFF by default; the ICMP ping answer stays on.
- Crypto only from proven sources; never edit `lib/crypto/openssh`,
  `lib/bearssl` or `lib/stb`.
- `/etc/ssl/certs` and `/usr/local/share/ca-certificates` in the sandbox
  hold TLS-intercepting proxy CAs. The only CA list is
  `lib/certs/cacert.pem`. `/root/.ccr/ca-bundle.crt` may be used by
  host-side test tools only, never copied into the repo or an image.
- Don't add Start-menu rows.
- File system: nothing outside `vfs.c` calls `fat_*`, and `vfs.c` calls
  `fat_*` only under `vlock()`.
- Plain, simple English in docs and in the web admin.
- With one core (`cpu set cores=1`) the server must behave as v5.5.
- Test properly and say plainly what was tested and what does not work.
- Every kernel must stay at most 587 776 bytes as stored (`kernel.bin`,
  LZ4-compressed; stage2's window).

## 2. What the last session did

On branch `claude/modest-turing-masnrh` (see the pull request):

1. **server-v5.6**, released as `versions/server-v5.6` (Phases 3-7 of
   `docs/SERVER_V56_PLAN.md`): programs on up to 8 cores, the network on
   its own core, core modes and pins (`cpu`), the disk cache, pages on
   first use, shared code, `free()` giving memory back, the encrypted swap
   file. `versions/server-v5.6/changes.md` lists it all with the test
   results.
2. **Fixes found by the release runs** (all in `changes.md`): a stale
   build (the Server build now tracks headers, `-MMD -MP`); two programs
   sharing one core for good at 8 cores (`stealable`, `task.c`); a pin
   that did not move a program that was on core 0 for a page (`isr.c`);
   kernel lines and programs' lines mixed on the serial port
   (`serial_write` and `serial_port_write` in `serial.c`, used by
   `sys_write` in `syscall.c`); a race in `cpu selftest`'s page-move test
   (`srv_smp.c`); test fixes (sampling in `srvsmp`, cancelled requests in
   `server_ui_check.js`, `bench_srv.py` signing in again, and the soak's
   memory load now really needs the swap file).
3. **After the release: VM Station and Container Manager** (commits
   after the release commit; `docs/VM_STATION.md`): virtual machines
   running 64-bit Linux with AMD SVM and nested paging, on the cores kept
   free for them; disks as files in `C:\system\vms\NAME\` (read and
   written directly, the file pinned while the VM runs); a bridged
   network card; a serial console in the web admin; Container Manager
   runs Docker in an Alpine VM it downloads and checks by SHA-256.
   Their first whole test runs found and fixed: virtio disk segments
   bigger than the device took (I/O errors in the guest), all queued
   disk requests served at once (the guest stalled, "soft lockup"),
   guest disk writes at 0.15 MB/s through the file system (now direct:
   16 MiB in 2 s), Docker never started at boot (OpenRC was still in its
   runlevel) and gave up on a slow containerd on a second start (now
   retried), and a length check in the network card that could wrap.
4. **After that: the app pack compressed** (Server Edition only;
   `NOTES_FROM_LAST_AI.md`, "The app pack compressed"). Its 2 MiB region
   had 27 KiB left and cannot move, so `apps.pak` now holds the programs
   LZ4-compressed (1 202 176 bytes instead of 2 069 760), unpacked at
   boot (`pak.c`, `srv_lz4.c`). server-v5.6 installs it with a normal
   update file. Tests: `tools/test_lz4.c` (ASan, UBSan) and
   `tools/test_srv_upgrade.py` (the `srvupgrade` suite).

What the last session measured (all under QEMU without KVM on a 4-core
host):
- server-v5.6's release runs: every Server suite at 1 and 4 cores (12 of
  12 each), `srvsmp srvprog srvnet` at 2 and 8 cores (all pass), the
  host tests (ThreadSanitizer and ASan), a 30-minute soak at 8 cores
  (84 rounds, 0 failed; again with the swap file in use: 66 rounds, 0 failed), the numbers in `docs/SERVER_V56_PLAN.md` (Phase 7).
- VM Station: `tools/test_vmstation.py` 47 of 47 (the direct disk path: 16 MiB written in 2 s, read in 3 s).
- Container Manager: `tools/test_containers.py` 28 of 28 (Docker's
  first start 186 s; nginx:alpine loaded from a file on disk 2 because
  this sandbox's proxy re-signs HTTPS, so Docker Hub could not be
  reached; a real network should let `pull` work: not tested).
- Uploads got slower than in v5.5 because every write is now really
  flushed (QEMU dropped most flushes before): read `STABILITY.md`,
  "A flush waits for the write before it".

## 3. How to build and test

```sh
# the Server Edition (host gcc is fine; no cross compiler)
make BUILD=build-server SERVER=1 CC=gcc LD=ld OBJCOPY=objcopy NM=nm -j4
# for a release always from clean: rm -rf build-server first

SMP=4 bash tools/run_regression.sh OUT            # every Server suite, each VM with 4 cores (about 1 h)
SMP=1 bash tools/run_regression.sh OUT            # the same with one core (v5.5 behaviour)
bash tools/run_regression.sh OUT srvsmp           # 1, 2, 4, 8 and 12 cores (about 30 min)
python3 tools/bench_srv.py build-server/smolos-5.6-server.img OUT --smp 4
python3 tools/soak_srv.py build-server/smolos-5.6-server.img OUT --minutes 30 --smp 8 --mem 128
python3 tools/test_vmstation.py build-server/smolos-5.6-server.img OUT      # about 15 min
python3 tools/test_containers.py build-server/smolos-5.6-server.img OUT    # about 20 min; the guest needs the internet
# or through the runner: bash tools/run_regression.sh OUT vmstation containers
```

Needs: `qemu-system-x86_64`, Python 3 with Pillow, `curl`, `openssl`,
`smbclient`, `ssh` + `sshpass`, Node with Playwright (Chromium). The VM
tests use QEMU's `-cpu EPYC` (AMD SVM with nested paging, emulated by
TCG); they download Alpine Linux 3.24.2's netboot files once into
`tools/.cache/alpine` (pinned SHA-256, never committed).

## 4. What to check, in this order

1. **The build.** From clean. Expect no warnings except one `RWX LOAD
   segment` from `ld`; `kernel.bin` at most 587 776 bytes (the last
   session's: 465 231; 466 673 with the pack's unpacker); `apps.pak` at
   most 2 097 152 bytes (2 069 760; 1 202 176 with its programs
   compressed). `build-server/test_lz4 build-server` (`tools/test_lz4.c`,
   build line at its top): 0 failed.
2. **Nothing but the Server Edition changed.** `git diff origin/main --stat`
   and read every change to a shared file (`src/kernel/*.c` without the
   `srv_` prefix, `user/`, `lib/`): it must be under `#ifdef SERVER_BUILD`
   or be harmless with one core. The Desktop and Pi-hole release folders in
   `versions/` must not change at all.
3. **The full runs.** `SMP=4` and `SMP=1` `tools/run_regression.sh`: every
   suite PASS. The web admin's screenshots in `OUT/server/*.png` should
   look right (the DSM-style desktop, Control Panel pages, Info Center's
   Processor and Memory tabs).
4. **The scheduler at many cores.** `srvsmp`: at 8 and 12 cores three
   programs run on three different cores, a pin moves a program at once,
   the idle cores take over waiting programs.
5. **VM Station.** `tools/test_vmstation.py`: every check PASS (the test
   guests, the no-AMD-V server, Alpine Linux with a disk and the network,
   the web pages).
6. **Container Manager.** `tools/test_containers.py`. In the last
   session's sandbox Docker Hub could not be reached from a guest (the
   sandbox re-signs HTTPS), so the test loads the image from a file; with
   a normal internet connection `pull nginx:alpine` should work directly.
7. **Security review of the new code.** A guest is untrusted: read
   `src/kernel/srv_vm.c` and `srv_vm_dev.c` for every place the server
   reads or writes guest memory (only through `vm_gp` / `vm_copy`, which
   check the range), every guest-controlled length and index (virtio
   descriptors and rings, the UART, PCI config space, the port bus), the
   intercepts (every port and MSR traps except the ones VMLOAD/VMSAVE
   switch; string port I/O stops the VM), and what text from the guest
   reaches the web admin (it must be shown as text, never as HTML).
   Also the web admin's new requests (`vm ...` commands run through the
   Administrator-only Terminal API) and the agent protocol on COM2.
8. **The docs.** Plain English, and true: `versions/server-v5.6/*.md`,
   `docs/VM_STATION.md`, the web admin's Help for the new apps.
9. **The numbers.** Re-run `tools/bench_srv.py` at 1 and 4 cores and
   compare with `docs/SERVER_V56_PLAN.md` (Phase 7). They are rough (QEMU
   without KVM on a shared host): look for big differences only.

## 5. Known limits and open items

- A program's page faults are dealt with on core 0: a program touching a
  lot of new memory waits for core 0 each time (up to 16 pages at once);
  while core 0 is busy, such a program runs slower.
- No DMA for the disk; every file-system write is still flushed on its
  own (uploads are limited by that).
- VM Station: AMD only (no Intel VT-x); 64-bit Linux started directly
  (no BIOS, UEFI, ISO or Windows); one CPU per VM; serial console only;
  no snapshots. QEMU's TCG skips nested paging while a guest runs with
  paging off, so such a guest is stopped.
- Container Manager: one port and one variable per container; no
  volumes, networks, compose files, registry passwords or limits.
- In the test sandbox the kernel log sometimes shows a stray `[` at the
  start of a line on the serial port (seen before v5.6's changes too;
  the kernel's own log in Log Center is whole). Not looked into.
- The soak's first release run never used the swap file (its memory
  load fit into the free memory); `tools/soak_srv.py` was fixed to need
  it and run again: 66 rounds, 0 failed, 347 384 pages out and 334 851 back in.
- Guest disk I/O goes straight to the disk file's sectors only when the
  file lies in at most 64 runs; a file in more pieces goes through the
  file system at about 0.15 MB/s (VM Station's own disks are one or a
  few runs; a big file copied onto a fragmented C: may not be).
- Not tested on a real Proxmox host, on KVM, or on an Intel CPU (VM
  Station needs AMD SVM; the sandbox only has QEMU's emulation).
- VM Station and Container Manager are not in a release yet:
  `versions/server-v5.6` and the image's `CHANGELOG.TXT` are server-v5.6
  without them. The next Server release adds them (its numbers, docs,
  `versions/` folder and `CHANGELOG.TXT` entry).

## 6. Where things are

| What | Where |
| --- | --- |
| cores, the hop, the scheduler | `src/kernel/srv_smp.c`, `ap_boot.asm`, `task.c`, `isr.c`, `syscall.c`, `spinlock.h` |
| core modes, roles, pins, `cpu.cfg` | `src/kernel/srv_cpu.c` |
| the network on its own core | `src/kernel/net_own.h`, `srv_ioapic.c` |
| memory | `srv_mm.c`, `mm.h`, `srv_swap.c`, `srv_bcache.c`, `srv_mem.c`, `pak.c` (with `srv_lz4.c`), `mem.c` |
| VM Station, Container Manager | `srv_vm.c`, `srv_vm_dev.c`, `srv_vm_tiny.h`, `srv_ct_ovl.h` (from `tools/mk_ct_ovl.py`), `srv_sha256.c` |
| the web admin | `user/daemons/webadmind/` (`ui/apps.js`: VM Station, the VM console, Container Manager) |
| tests | `tools/run_regression.sh`, `tools/test_srv.py`, `tools/bench_srv.py`, `tools/soak_srv.py`, `tools/test_vmstation.py`, `tools/test_containers.py`, `tools/server_ui_check.js`, `tools/vm_ui_check.js`, `tools/test_srv_upgrade.py`, `tools/test_lz4.c` |
| the release | `versions/server-v5.6/` |
