# SmolOS Server v5.6 — changes

server-v5.5 ran on one core and took every page a program might use when
the program started. server-v5.6 runs on up to 8 cores and manages memory
the way a server OS should. The plan and every phase's notes, with
measurements, are in `docs/SERVER_V56_PLAN.md`; the rules that keep the
kernel correct on several cores are in `STABILITY.md` ("v5.6 — more than
one core"). Only the Server Edition changed: the Desktop Edition stays at
v5.5 and Pi-hole at pihole-v2.0.

## Several cores (Phases 1-5)

- **The cores start** (Phase 1): the MADT is read, each other core gets
  its own stacks, GDT, TSS and local APIC, and sleeps in `hlt` when it has
  nothing to do (a sleeping core costs the host little).
- **Real locks** (Phase 2): ticket spinlocks with owner checks; one
  scheduler over all cores (per-core idle tasks, wake-up interrupts);
  the kernel log, the heap, the page allocator and the random numbers
  safe from any core.
- **Programs on the other cores** (Phase 3): core 0 runs the kernel;
  programs run on the other cores and move to core 0 for a system call
  and back ("the hop"). TLB shootdown, killing a program that runs on
  another core, idle cores taking over waiting programs, the password
  hash (PBKDF2) on an idle core.
- **The network on its own core** (Phase 4): with 2 or more cores the
  network (the card, TCP/IP, sockets, mDNS) runs on core 1 only; the
  device interrupts go through the I/O APIC (the card's to core 1, the
  rest to core 0).
- **Core modes and settings** (Phase 5): each core is kernel, shared or
  reserved; the network programs get homes by role (web admin, HTTPS
  hosting, SSH, file sharing, background work, programs);
  `C:\system\cpu.cfg` (`cores=`, `reserve=`, `net=`, `ioapic=`,
  `pin.NAME=`) from the Terminal (`cpu set ...`) or Control Panel >
  Hardware & Power > Processor; `cores=1` behaves as v5.5. Resource
  Monitor shows a graph per core, Info Center a Processor tab.

## Memory and the disk (Phase 6)

- **Correctness first**: the kernel clears the direction flag on every
  entry (a program's `std` made kernel copies run backwards); `memcpy` and
  friends move 8 bytes at a time; a stricter TLB shootdown; a task waiting
  for the disk sleeps and is handed the disk in turn.
- **Faster disk I/O**: READ/WRITE MULTIPLE (16 sectors a request) and
  4-byte port I/O, each self-tested at start (`C:\system\disk.cfg` can turn
  them off). Every write is still flushed.
- **The disk cache**: a write-through copy of recently used disk blocks
  in memory nobody uses; programs get that memory back the moment they
  need it. `cache`, `cache drop`; `memory.cfg` `cache=off|N`.
- **Shared code**: every program's code and constants are the app pack's
  own pages, mapped read-only (a write into code ends the program).
- **Pages on first use**: heap, stack and `.bss` get memory when touched;
  the four network programs start in 0.8 MiB instead of 3.0 MiB.
- **Pointer checks that pin**, and **commit**: a system call's buffers
  are made present and pinned before use; memory is promised at spawn and
  brk, so asking for too much fails at once (malloc returns NULL).
- **free() gives memory back** (`SYS_MDISCARD`).
- **The encrypted swap file**: `C:\system\swapfile` on a disk with room,
  open to nobody, each page sealed with ChaCha20-Poly1305 under a key made
  at every start; a pager moves the least used pages there when memory is
  short. `swap`, `mem`; `memory.cfg` `swap=auto|off|N`; Info Center >
  Memory.

## Found and fixed by the release runs (Phase 7)

- **A stale build**: a struct grew in a header and some objects were not
  rebuilt, so they disagreed about its size (a kernel heap overflow in
  `SYS_STATS`). The Server build now tracks headers (`-MMD -MP`): a
  changed header rebuilds everything that includes it.
- **Programs sharing one core while others idled** (8 cores): two
  programs borrowed by one idle core (the second taken while the first
  was on core 0 for its pages) stayed together for good. Now any program
  waiting for a busy core can be borrowed (`stealable` in `task.c`).
- **A pin that did not move the program**: `cpu pin NAME K` given while
  the program was on core 0 for a page left it on its old core (a pinned
  program is not borrowed, and each page fault sent it back there). Now a
  pinned program goes to its home after a page fault (`isr.c`).
- **Two kernel log lines mixed on the serial port**: a task switched away
  in the middle of writing a line let the next task on that core print
  inside it ("listening on po[swap] off: ... rt 80"; a test waiting for
  that line timed out). A line now goes out with interrupts off while the
  port takes each byte at once, as a VM's port does (`serial.c`); the
  same for programs' text, which mixed the same way at boot ("listening
  on port 4[ssh43"; the memory test at 96 MiB timed out waiting for
  that line). The log in Log Center was always whole.
- **`cpu selftest` on a busy host**: its page-move test read the test
  program's counts before the program had counted anything (with pages
  on first use that page is not there yet) and failed. It now waits for
  the first count.
- Test fixes: `srvsmp` looks until each program was seen on its core
  (a few looks could miss programs waiting for core 0 for their pages), and
  the web admin check no longer counts a request the browser itself
  cancelled (the notifications poll when Sign out changes the page).

## Tests

- New suites: `srvsmp` (1, 2, 4, 8 and 12 cores: the cores, `cpu ping`,
  `cpu selftest` with the TLB shootdown check, what sleeping cores cost,
  the 1-core switch, pins), `srvmem` (64, 96, 128 and 1024 MiB: every
  service starts; memtest's modes; the disk cache), `srvswap` (the swap
  file, a tampered page, no page in the clear).
- Every suite runs at 1, 2, 4 and 8 cores (`SMP=N tools/run_regression.sh`).
- Host tests: ThreadSanitizer runs of the locks, the log, the heap and the
  random numbers (each also without its lock, where the race must be
  found); `test_string.c`; `test_fakedisk.c` (fat32.c over a disk that
  can be cut at any command).
- `tools/bench_srv.py` (numbers in the plan), `tools/soak_srv.py` (a long
  run under load).

## Verified for this release

On the released build (the binaries in this folder), QEMU 8.2 without
KVM on a 4-core host:

| Test | Result |
| ---- | ------ |
| `SMP=4 tools/run_regression.sh` (every Server suite, each VM with 4 cores) | 12 of 12 suites pass |
| `SMP=1 tools/run_regression.sh` (one core: as v5.5) | 12 of 12 pass |
| `SMP=2` and `SMP=8`: `srvsmp srvprog srvnet` | 3 of 3 pass at each |
| `srvsmp` (in every run above): 1, 2, 4, 8 and 12 cores | 139 checks pass |
| `tools/soak_srv.py`: 30 minutes, 8 cores, 128 MiB, under load | 84 rounds, 0 failed; its load fit into memory (the swap file was on, unused), so again with a load that needs the swap file: 66 rounds, 0 failed, 347 384 pages out to the encrypted swap file and 334 851 back, 0 write errors, 0 damaged |
| `tools/bench_srv.py` at 1, 2, 4 and 8 cores | the numbers below |
| host tests: `test_spinlock.c`, `test_klog_mt.c` (ThreadSanitizer) | 8 and 3 pass |
| host tests: `test_printf.c`, `test_string.c`, `test_klog.c`, `test_fakedisk.c` (ASan + UBSan) | 100 914, 1 377 673, 21 and 45 checks pass |
| `test_update.c` on `smolos-server-v5.6.sup` | 8 351 checks pass |

The suites: `server` (the web admin in Chromium, every page, 70 checks,
the screenshots here), `srvweb`, `vm` (guest agent, power button, serial
console, an update through the web admin, an install from the CD), `lan`,
`grow`, `srvprog`, `srvmem8g`, `srvnet`, `srvboot`, `srvsmp`, `srvmem`
(64, 96, 128 and 1024 MiB) and `srvswap`.

## The numbers

`tools/bench_srv.py`, QEMU 8.2 **without KVM** on a 4-core host, one run
each: rough, for comparing builds (the host has 4 real cores, so 8
virtual ones cannot beat 4). Details in `docs/SERVER_V56_PLAN.md`,
Phase 7.

| What | Phase 0, 1 core | v5.6, 1 core | 2 cores | 4 cores | 8 cores |
| ---- | ---: | ---: | ---: | ---: | ---: |
| start until the web admin listens, s | 11.7 | 11.3 | 6.7 | 6.7 | 6.9 |
| web admin sign-in (HTTPS, PBKDF2), s | 0.9 | 0.44 | 0.41 | 0.36 | 0.39 |
| web admin requests/s, 1 connection | 49.7 | 49.8 | 335.9 | 190.3 | 184.3 |
| web admin requests/s, 4 connections | 198.7 | 198.7 | 374.7 | 286.7 | 273.5 |
| SFTP upload (4 MiB), MB/s | 0.21 | 0.12 | 0.18 | 0.18 | 0.18 |
| SFTP download, MB/s | 0.31 | 0.32 | 2.67 | 2.7 | 2.7 |
| SMB upload, MB/s | 0.20 | 0.12 | 0.18 | 0.19 | 0.18 |
| SMB download, MB/s | 0.30 | 0.32 | 2.47 | 1.73 | 1.77 |
| File Station download (HTTPS), MB/s | 0.35 | 0.33 | 3.28 | 1.73 | 1.77 |
| TCP to the server (netbench), MB/s | — | 0.33 | 13.05 | 9.72 | 10.64 |
| TCP from the server, MB/s | — | 0.34 | 10.85 | 9.03 | 9.61 |
| TCP echo, median ms | — | 19.99 | 0.38 | 0.81 | 0.7 |
| `primes 20000000` alone, ms | 1790 | 1250 | 1870 | 2160 | 2930 |
| 4 at once: the slowest, ms | 2070 | 1750 | 5650 | 2460 | 3680 |
| 4 at once: all done, s | 10.9 | 7.1 | 6.4 | 5.1 | 5.5 |
| a move to core 0 and back (average), µs | — | — | 213 | 262 | 300 |
| the network services at start, KiB | 3072 | 1076 | 972 | 968 | 968 |
| host CPU of the idle VM, % of a core | 4.8 | 4.8 | 9.1 | 9.8 | 11.5 |

- With one core the server works as v5.5 did.
- From two cores on the network has a core of its own: downloads and TCP
  8 to 40 times faster, a TCP echo in under a millisecond instead of 20.
- The web admin serves most at 2 cores; with more, each of its socket
  calls moves to the network's core and back, which costs 200-300 us
  under emulation (far less with KVM).
- **Uploads are slower than in v5.5, and safe now**: every write is
  really flushed. Before, QEMU's IDE disk ignored most flushes (they
  came while it was still writing), so uploads were faster but not safe
  against a power cut. Measured the same hour: 0.24 MB/s for the old way,
  0.12 MB/s now at one core (0.18 with more cores).

## Not done (the owner's lean scope)

- DMA for the IDE disk, and batching the FAT's writes (uploads keep one
  flushed write per sector touched).
- The kernel's own web server and NTP stay on core 0 (they reach the
  network through its gates).
- A program's page faults are dealt with on core 0 (the kernel's core).
  A program that touches a lot of new memory waits for core 0 each time
  (about 16 pages at once); while core 0 is busy (for example printing a
  long `log` on the serial console) such a program runs slower.
- VM Station and Container Manager come after this release.
