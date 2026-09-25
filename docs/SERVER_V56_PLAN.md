# SmolOS Server v5.6 — plan (multicore, memory, later VMs)

The owner's decisions (2026-09-24):

- The release is **server-v5.6**. Work only on the Server Edition (the
  DSM-like one). The Desktop Edition stays at v5.5 and the Pi-hole
  edition at pihole-v2.0: they are not built, tested, fixed or changed
  any more.
- Use **up to 8 cores**; a VM with more starts only the first 8 (the
  rest are never started, so they cost the host nothing). With 1 core
  everything works as in v5.5.
- **Kernel on core 0, programs and offloaded work on the other cores**,
  then core 0's own work split (the network on its own core). Idle cores
  **sleep** and wake the moment work arrives. Cores are never idle while
  work is waiting anywhere.
- Cores get **modes** (kernel owner / shared / reserved) so a future VM
  can have cores to itself, with the other programs offloaded to the
  rest; a "use only 1 core" switch is the safety fallback.
- Memory: **a disk cache in free RAM** (IDE is slow), **pages handed out
  on first use**, **programs give memory they no longer use back**,
  **shared code** between copies of a program, and **swap on the disk**
  when RAM runs out.
- At the very end, once all of this has matured: **a VM manager that
  runs x86 VMs**, and with it **Docker that runs Linux containers**
  (inside a small Linux VM, as Docker Desktop does on macOS and
  Windows: containers need a Linux kernel).

Every phase ends with the full test run at 1, 2, 4 and 8 cores (and 12,
to check that only 8 start) before the next one starts.

What stays exactly as it is (the owner, 2026-09-24): the VM's screen
shows the status page with the web admin's address (and the desktop when
an Administrator turns it on), the web admin on port 5000 sets up a new
server, and HTTPS on 5001 is the web desktop. The Server Edition is that;
every phase keeps it working (the `server` and `vm` suites run in every
test run).

## Phase 0 — groundwork

1. Record the rules above in HANDOFF.md, NOTES_FROM_LAST_AI.md and
   versions/AGENTS.md.
2. Tests move to the Server Edition. Programs run without a window when
   the server's screen shows the status page: a program's window request
   is refused, the C library then prints to the log (tagged with the
   program's name), and Administrators may `run` programs from SSH and
   the serial console. New suites run on the server image: the C
   library self-test, files, crashes (a new headless `crashme`),
   `kill`, 8 GiB of RAM, SSH, SFTP, file sharing, the web server and
   time sync.
3. `tools/qemu_drive.py` starts VMs with N cores (QEMU's multi-threaded
   TCG, so the virtual cores really run in parallel);
   `tools/run_regression.sh` runs the server suites, at `SMP=N` cores.
4. Numbers before any change (server-v5.5, 1 core): sign-in time,
   web admin requests per second, SFTP and SMB copy speed, File Station
   download speed, the host CPU an idle VM uses.

Phase 0 is done. The baseline (`tools/bench_srv.py`, the Phase 0 build,
1 core, QEMU 8.2 without KVM on a 4-core host; for comparing builds, not
real speeds):

| What | Baseline |
| --- | --- |
| boot until the web admin listens | 11.7 s |
| web admin sign-in (HTTPS, PBKDF2) | 0.9 s |
| web admin requests/s, 1 connection / 4 connections | 49.7 / 198.7 |
| SFTP up / down (4 MiB) | 0.21 / 0.31 MB/s |
| SMB up / down (4 MiB) | 0.20 / 0.30 MB/s |
| File Station download (HTTPS) | 0.35 MB/s |
| `primes 20000000` alone / slowest of 4 | 1.79 s / 2.07 s (4 took 10.9 s) |
| host CPU of the idle VM | 4.8 % of a core |

The disk is written by programmed I/O, one `outw` per two bytes (256 per
sector): the IDE part of Phase 6 (string I/O or DMA, the RAM cache) is
where the transfer numbers should move; the programs and the crypto
behind SSH and HTTPS gain from the cores in Phase 3.

## Phase 1 — start the cores (nothing moves yet)

0. Room for a bigger kernel: stage2 reads at most 575 KiB of kernel and
   v5.5's was 567 KiB. kernel.bin is now the kernel compressed with LZ4
   (scripts/lz4k.py, 567 -> 364 KiB); stage2 unpacks it, checks the
   unpacked image's CRC, and still starts a plain kernel. The linker
   stops a kernel whose image and BSS would reach the page allocator
   (4 MiB).
1. The ACPI MADT: the cores (local APIC ids), the I/O APIC, interrupt
   overrides. At most 8 cores.
2. The local APIC on every core (inter-core interrupts). Device
   interrupts stay on the 8259 PIC and core 0 in this phase (the I/O
   APIC takes them over in Phase 4, where the network gets its own
   core); with 1 core (or the 1-core switch) nothing changes from v5.5.
3. The local APIC timer, calibrated against the PIT (used from Phase 3).
4. A startup page at 0x7000 (16 -> 32 -> 64-bit), INIT-SIPI-SIPI, one
   core at a time with a timeout; a core that does not answer is skipped.
5. Per core: its own GDT slot for its TSS (the core's number is read
   back with STR), kernel stack, double-fault stack, idle loop.
6. The new cores only sleep in this phase.

Phase 1 is done (`src/kernel/srv_smp.c`, `ap_boot.asm`). The Terminal's
`cpu` lists the cores, `cpu ping` wakes each one and waits for its
answer, `cpu cores N|all` (Administrators) sets how many start next
time (`C:\system\cpu.cfg`). The `srvsmp` suite boots 1, 2, 4, 8 and 12
cores (12: only 8 start), checks `cpu ping`, the 1-core switch and back,
and what the sleeping cores cost the host (4 % of a host core at 8 cores
idle, as at 1). The full test run passed at 1, 2, 4 and 8 cores, except
once at 2 cores: `srvnet` found an old bug in the `fetch` program (when
its first read returned more than 4 KB, it counted where the file began
from the wrong end and lost the first KBs, yet said it had saved the
file); fixed, and `srvnet` passes again at every core count.

## How the cores share the kernel: the hop

The kernel keeps running on core 0 only; programs run on the other
cores. A program that needs the kernel (a system call, a page fault, a
crash) *hops*: its task is moved to core 0, the call runs there exactly
as in v5.5, and the task moves back to its own core before it returns
to the program. The devices' interrupts go to core 0 too. So the whole
kernel (files, disk, network, processes, the page allocator, the kernel
heap) still runs on one core at a time, and its `irq_save_cli()`
sections (84 in 17 files) stay correct as they are: they keep out the
interrupts of the one core that runs that code.

What does run on the other cores, and gets real locks: the scheduler
(which task runs where; its table is shared), the entry and exit paths of
interrupts and system calls, the inter-core interrupts (wake up, flush
the memory map, stop a killed program), the kernel log (so any core can
write to it), and later the offload jobs (password checks, SHA-256),
which only compute on their own buffers. Phase 4 adds a second owner
core, the network's: a task hops there to use the network.

## Phase 2 — real locks where cores meet

Spinlocks (ticket locks; an interrupt-safe variant; a debug mode that
records the owner and reports a lock held too long); the scheduler's
table and the kernel log get them; per-core data (the running task, the
loaded address space, the idle task and counters of each core); atomic
counters; the rules written down (which code may run on which core, the
lock order) in STABILITY.md; host tests with real threads under
ThreadSanitizer.

Phase 2 is done. `src/kernel/spinlock.h`: ticket locks, taken with
interrupts off on the core that holds them; taking one twice on a core
or releasing one a core does not hold panics, and one held more than 5 s
is reported on the serial port. The scheduler (`task.c`) runs on every
core: one lock (`g_sched`) guards the task table and each core's state
(its task, its idle task, the address space it has loaded, its counters:
task switches, time busy and idle), and it is held across a switch (the
task switched to lets go of it). Each core has its own idle task; a core
with nothing to run sleeps in HLT until another core wakes it with an
inter-core interrupt (`smp_kick`). A task can move to another core
(`task_hop`, which Phase 3's system calls use). A task running on
another core is ended there, at that core's next interrupt or when it
switches away. Each core other than core 0 runs its local APIC timer
(100 Hz) only while it has a task to run (moved here from Phase 3:
without it a task that computes kept its core), so an idle core costs
its host nothing: the whole idle VM uses 4-5 % of a host core, at 1 core
as at 8. The kernel log takes a lock and `kprintf` writes whole pieces,
so lines from two cores do not mix. A panic stops the other cores (an
NMI). A core that answers the start-up late is settled with one
compare-and-swap. The rules (what may run on which core, the lock order)
are in `STABILITY.md`, "v5.6". A review of the new code found a kill
that could be lost (a task ended while it ran, which then blocked before
its core took the interrupt) and a sleep on another core that came back
on the wrong core; both are fixed and tested.

Tests: `cpu selftest` (Administrators): kernel tasks move between the
cores 18 000 times in random order and check where they land, sleep on
the way, block on one core and are woken from core 0; one is ended from
core 0 while it spins on another core; 20 are ended while they run with
interrupts off and then block; every core writes to the log. The
`srvsmp` suite runs it at 1, 2, 4, 8 and 12 cores, and a soak ran it 40
times at 4 cores and 40 at 2 (about 1.4 million moves) without a
failure. On the host, under ThreadSanitizer: `tools/test_spinlock.c` (8
threads, 1.6 million lock rounds, exact totals, misuse caught; with the
lock taken out, the race is reported) and `tools/test_klog_mt.c` (8
threads write to the log while one reads it: no line mixed or torn);
`tools/test_printf.c` also checks kprintf's pieces.

## Phase 3 — programs on the other cores, offloading

Kernel tasks on core 0; programs on cores 1..7 (home core from the
table below, work stealing when a core runs dry, sleeping otherwise,
woken by an IPI). A program that needs the kernel (system call, page
fault, crash) moves to core 0 for that and back afterwards. Memory-map
flushes (TLB shootdown) before core 0 reuses memory another core may
still map. Killing a program that runs on another core. The offload
queue: password checks (PBKDF2), SHA-256 of update files and of the
grow copy, clearing memory for new programs. A stress suite.

Phase 3 is done. A new program gets a home core other than 0, the one
with the fewest programs (`sched_place_program`). Its system calls and
its faults move it to core 0 and back (`isr.c`); a crash on another core
is reported with that core's number and ends only the program. A core
with nothing to run takes over a program waiting for a busy core, and
such a core is woken when that happens (work stealing). Password hashes
(PBKDF2, about a second each) and the check of an update file's
signature and checksums (`upd_verify`) run on another core
(`task_offload_begin`/`_end`: the task moves there for the computation
and back), so core 0 goes on with the rest meanwhile. The grow copy's
checksum stays on core 0: it runs once, at start-up, before the other
cores have work. Clearing a new program's memory stays on core 0 too (a
few hundred KB per start, done as the pages are taken). Killing a
program that runs on another core uses Phase 2's kill. TLB shootdown: a
program's page tables change in its own system calls (on core 0, while
its core runs another task: every switch between two address spaces
writes CR3), and in one other place, the window manager growing or
dropping a program's window buffer, which it maps into the program
while the program may be running on another core. There the old pages
are given back only after every core running that address space has
flushed its TLB and answered (`smp_tlb_shootdown`, vector 0xF2, about a
second at most; if a core does not answer, the old pages are kept, not
reused). Swap (Phase 6) uses the same shootdown. `cpu` shows what each core runs.

## Phase 4 — split core 0's work

The I/O APIC replaces the 8259 PIC with 2+ cores (polarity and trigger
from the MADT's overrides), so a device's interrupt can go to any core.
Kernel parts get an owner core; a task moves to the owner to use it.
The network (card interrupts, TCP/IP, sockets, DHCP, mDNS, NTP, the
kernel's web server) on its own core; disk, files and processes stay on
core 0. Measure disk and network working at the same time.

Phase 4 is done. With 2 or more cores the network runs on core 1: the
net task, the mDNS task and programs' socket system calls run there,
and other kernel code reaches the network through gates (`net_own.h`)
that move the calling task to core 1 and back. The I/O APIC sends the
network card's interrupt to core 1 and every other device's to core 0;
the card's interrupt now wakes the net task at once (before, a packet
waited for the next 20 ms poll). The kernel's web server and NTP keep
their tasks on core 0 (they read files and set the clock) and use the
gates. With 3 or more cores core 1 runs no programs. `cpu net off` /
`cpu ioapic off` (C:\system\cpu.cfg `net=0`, `ioapic=off`) keep
v5.5's arrangement at the next start; one core is v5.5 exactly. Before
the move, bugs found in the network code were fixed: a connection left
behind when a program was killed in connect(), transmit buffers reused
while the card still read them, wake-ups given to a task slot's next
owner, and the card's handler run for every interrupt of lines 9-11.
The kernel heap, the page allocator and the random numbers got real
locks, so any core may use them.

## Phase 5 — core modes, pinning, settings

Modes kernel / shared / reserved; `C:\system\cpu.cfg` (most cores to
use, modes, pins, the 1-core switch); a Terminal `cpu` command; the web
admin's Control Panel > Hardware & Power > Processor, a graph per core
in Resource Monitor, cores in Info Center and on the VM screen.
"Reserved for VMs" keeps a core free until the VM manager exists.

Default roles (home roles: an idle core helps the busy ones):

| Cores | Roles |
| --- | --- |
| 1 | 0 everything |
| 2 | 0 disk, files, processes, screen · 1 network + programs + offload |
| 3 | 0 disk, files, processes, screen · 1 network + network services · 2 programs + offload |
| 4 | 0 disk, files, processes · 1 network · 2 web admin + HTTPS hosting · 3 SSH + file sharing + offload |
| 5 | as 4, with offload on 4 |
| 6 | 0 · 1 network · 2 web admin · 3 HTTPS hosting · 4 SSH + file sharing · 5 offload |
| 7 | as 6, with SSH and file sharing on 4 and 5, offload on 6 |
| 8 | 0 · 1 network · 2 web admin · 3 HTTPS hosting · 4 SSH · 5 file sharing · 6 offload · 7 programs (later: VMs) |

Phase 5 is done. Each core has a mode (kernel: core 0 and the network's
core 1; shared: the others; reserved for VMs: the last N cores, which run
nothing) and the roles of the table above ("offload" is called
"background work": password checks and update checks). Programs start on
their role's core (webadmind, httpsd, sshd, smbd) or on the programs
core; an idle core borrows a waiting program and gives it back at its
next system call, so the homes stay put. `C:\system\cpu.cfg` has five
kinds of lines: `cores=`, `reserve=`, `net=`, `ioapic=`, `pin.NAME=`;
a line that cannot be read is left out, so a damaged file never stops a
start. The Terminal: `cpu` (the cores, their modes and roles, how busy),
`cpu config`, `cpu programs`, `cpu cores`, `cpu reserve`, `cpu net`,
`cpu ioapic`, `cpu pin NAME K|off`, `cpu set`, `cpu defaults`,
`cpu help` (changes: Administrators only; pins apply at once, the rest
at the next start). The web admin: Control Panel > Hardware & Power >
Processor (a row per core, the settings, where the services run),
Resource Monitor (a graph per core, a Cores tab), Info Center (Cores, a
Processor tab), Log Center (Processor, Cores). The VM screen shows the
number of cores and their mean use. Decisions the table left open: at
4-7 usable cores "programs" goes with background work (as at 2 and 3);
core 0 keeps the screen; the kernel's web server and NTP stay on core 0.

## Phase 6 — memory

1. A disk cache in free RAM: whole file data too, write-through (a power
   cut loses nothing a v5.5 disk would keep), given back first when
   programs need memory.
2. Pages on first use: a program's stack and heap get real pages when
   touched (page faults), not up front.
3. Programs give memory back: the C library returns large free blocks
   to the kernel.
4. Shared code: two copies of a program share its read-only pages.
5. Swap: `C:\system\swapfile`; when RAM is short, the pages least used
   go there (clock algorithm), and come back on the next touch. Its
   contents are encrypted with a random key made at each start
   (ChaCha20, the kernel's own), so nothing readable is left on the
   disk. Kernel memory is never swapped.

The work goes in steps, each landing on its own and passing the full
run: 0 measure; 1 correctness first (the kernel clears the direction
flag on entry, copies memory a word at a time, a stricter TLB shootdown,
a task waiting for the disk sleeps until it is free); 2 faster
programmed I/O and fewer disk commands (each still flushed); 3 the disk
cache; 4 DMA; then checked and pinned pointers, shared code, pages on
first use, memory given back, the swap file, swap, the accounting.

**Step 0: measured before anything changes.** New, and nothing else
changes: `disk stats` (the disk's read, write and flush commands since
the start: how many, their sectors and time; how busy core 0 was), `disk
bench` (Administrators: raw reads of C: in commands of 1 to 128 sectors,
then 4 MiB through the file system in 32 KiB calls), the hops in `cpu`,
a program's start time in the log (`spawned ... in N us`), the test
program `memtest`, the `srvmem` suite (`tools/test_srv.py ... mem`: the
server at 64, 96, 128 and 1024 MiB), new keys in `tools/bench_srv.py`,
and `tools/fakedisk.c`, a disk in memory for host tests (every command
logged, a power cut at any command, torn writes, errors), tested with
fat32.c by `tools/test_fakedisk.c`. The numbers (`tools/bench_srv.py`,
QEMU 8.2 without KVM on a 4-core host other VMs shared: rough, for
comparing builds):

| What | 1 core | 4 cores |
| --- | --- | --- |
| SFTP up / down / the same file again (4 MiB), MB/s | 0.18 / 0.31 / 0.31 | 0.21 / 0.31 / 0.29 |
| the disk busy during them | 49 / 10 / 10 % | 38 / 10 / 10 % |
| core 0 busy during them | 54 / 25 / 25 % | 42 / 19 / 22 % |
| SMB up / down, MB/s (the disk busy) | 0.21 (41 %) / 0.29 (11 %) | 0.19 (41 %) / 0.30 (9 %) |
| File Station download, MB/s (the disk busy) | 0.33 (12 %) | 0.34 (11 %) |
| disk writes per 32 KiB uploaded, each flushed | 385 | 385 |
| `disk bench`: a raw read of 1 / 128 sectors | 97 µs / 14 ms | 129 µs / 18 ms |
| `disk bench`: 32 KiB written / read by the file system | 66 ms / 8 ms | 52 ms / 9 ms |
| a program's start (`hello_c`, 75 pages) | 1.02 ms | 1.05 ms |
| a page of heap (`memtest pagebench`) | 13 µs | 12 µs |
| a hop to core 0 (the average) | — | 163 µs |

At 64, 96, 128 and 1024 MiB every network service starts, and 54, 86,
118 and 1014 MiB stay free. The four network programs take 3.0 MiB at
start (webadmind 1568 KiB, httpsd 588, sshd 584, smbd 360), 6.0 MiB
after the bench's transfers.

What things cost today, and so what each step can win:

- Reading costs 100-160 µs of core 0 a sector, whatever the command's
  size: QEMU makes a request per sector for READ SECTORS, and core 0
  reads each sector 2 bytes at a time (256 port reads). Step 2 (READ
  MULTIPLE, a request per 16 sectors; 4 bytes at a time) and step 4 (DMA:
  no port reads, core 0 free meanwhile) go after exactly this. A write
  costs about 50 µs a sector; the flush after it 85-470 µs (the host's
  disk sync, which varies with the host's load).
- Uploads: 32 KiB written on the 16 MiB test image (512-byte clusters)
  is 385 write commands, each flushed: per cluster four FAT writes (the
  new entry and the link, each in both FATs), a zeroed sector and the
  data, then the folder entry (225 with 1 KiB clusters, 105 with 4 KiB):
  52-66 ms, two thirds of it in flushes. That is 40-50 % of an upload's
  time; TCP's 8 KiB window is the rest. Step 2 makes it about 6
  commands, so uploads can get up to twice as fast before TCP (Phase 4)
  holds them.
- Downloads: TCP holds them at about 0.3 MB/s (8 KiB buffers, 4 segments
  in flight); the disk is 10 % of their time. A second download reads
  the disk again; with the cache (step 3) it will not, but downloads get
  faster only once Phase 4 grows TCP's buffers.
- Memory: every page a program may use is taken and zeroed when it
  starts or moves its break: 12 µs a page on core 0 (a touch afterwards:
  0.3 µs). Memory a program frees comes back only when it ends (`memtest
  hold`: 32 MiB freed, nothing back until then).
- A hop takes 0.16-0.35 ms at 4 cores (more when core 0 is busy): a page
  fault through core 0 (step 7) pays it twice.
- Found: a program that sets the direction flag makes the kernel copy
  backwards (`memtest std`: read, write and stat come back right, but
  SYS_STATS writes 232 bytes below the program's buffer and hands it as
  much of the kernel heap); and a task waiting for the disk looks again
  only every 10 ms, so one sending command after command can keep it
  waiting (2.5 s once during `disk bench`). Step 1 fixes both.

**Step 1: correctness first.** Every way into the kernel clears the
direction flag (`isr_common`), so a program's `std` no longer turns the
kernel's copies around: `memtest std` gets 4 of 4 system calls right (the
`programs` and `mem` parts check it). With that, `memset`, `memcpy` and a
forward `memmove` move 8 bytes at a time (`rep stosq` / `rep movsq` from
64 bytes on), and the page allocator clears its frames with `page_zero`;
`tools/test_string.c` checks them on the host (every size to 9000 at every
alignment, overlapping `memmove`; guard bytes catch a copy that runs past
its end even inside the assembly). The TLB shootdown got stricter:
callers take turns, each request to a core is numbered and the core's
answer names the request it served, and a waiting task lets others run.
`cpu selftest` now moves a page 1000 times under a program that reads it
on another core (`memtest tlb`), filling each old frame with poison after
the shootdown: the program never reads poison, while a build without the
shootdown (`KDEFS=-DSMP_TEST_NO_SHOOTDOWN`) read it 208,265 times in 1.5
million reads at 4 cores and failed. A process's page tables change only
under its `mm_lock` (its own brk and window calls, the window manager
growing a window buffer, the selftest, the reaper). A task that finds the
disk busy waits in line and is handed the disk by the one before it:
`disk bench` with `diskstress` running made 8,967 waits of 0.33 ms on
average, and diskstress went on the whole time.

**Step 2: faster programmed I/O.** At start the IDE driver reads what
the disk can do (IDENTIFY words 47, 49, 83, 88) and turns on READ/WRITE
MULTIPLE (16 sectors a request on QEMU) and 4-byte port I/O, each only
after a self-test reads the disk's first sectors the new way and gets
the same bytes; `C:\system\disk.cfg` (`mult=off`, `io32=off`) turns
either off. Every write is still flushed. Batching the FAT's writes and
DMA were left out (the owner's lean scope): uploads keep their flushes.

**Phase 6 is done.** What changed, all in the Server Edition only:
- *The disk cache* (`srv_bcache.c`): a write-through copy of disk blocks
  (4 KiB) below the FAT code. A miss reads whole blocks, up to 64 KiB a
  command; writes go to the disk first, flushed, and then into the cache.
  It grows only while more than a floor of memory is free (5 % of the
  memory above the pager's marks) and gives memory back to any
  allocation that finds less. `memory.cfg` `cache=off|N`; `cache`,
  `cache drop`. A 2 MiB file read twice: 4144 sectors from the disk, then 0.
- *Shared code* (`pak.c`): the app pack is laid out on page boundaries
  once at boot (2.1 MiB) and every program's code and constants are those
  pages, mapped read-only (a write into code now ends the program with
  err=0x7; `read()` into it is refused).
- *Pages on first use* (`srv_mm.c`): the heap, the stack and `.bss` get
  memory when touched (fault-around: up to 16 pages at a time). The four
  network programs start in 40 KiB (sshd), 36 (smbd), 108 (httpsd) and
  624 (webadmind): 0.8 MiB, where they took 3.0 MiB.
- *Pointer checks that pin* (`uok_in`, `uok_out`): see STABILITY.md.
- *Commit*: memory is promised at spawn and brk; asking for more than
  memory and swap together fails at once (malloc returns NULL).
- *free() gives memory back* (libc, `SYS_MDISCARD`): `memtest hold 32`
  gets its 32 MiB back while it still runs.
- *The encrypted swap file* (`srv_swap.c`): `C:\system\swapfile`, open to
  nobody, made at the first start with room (`memory.cfg` `swap=auto`:
  as much as the memory, 64 MiB to 1 GiB, a quarter of C:'s free space at
  most; `swap=off`, `swap=N`); each page sealed with ChaCha20-Poly1305
  (a new key each start); a pager on core 0 with a clock hand. With 96 MiB
  of memory three programs of 32 MiB each run through it with every page
  right; a page changed in the file ends its program; the disk image
  holds none of their pages in the clear. Idle daemons go there first
  (webadmind 524 KiB -> 60 KiB in memory under pressure).
- `mem` (where the memory is, per program), `swap`, and Info Center's
  Memory tab in the web admin.
Tests: the `mem` part checks the new behaviour and the cache, the new
`swap` part (suite `srvswap`) the swap file.

## Phase 7 — release server-v5.6

Before/after numbers at 1/2/4/8 cores; STABILITY.md (the multicore
rules), proxmox.md (the VM's cores), HANDOFF, README; the full test run
at 1, 2, 4, 8 and 12 cores and a long soak run at 8; the release folder
`versions/server-v5.6`, screenshots, pull request, plain report.

**Phase 7 is done.** The full runs found, and the release fixes:
- *A stale build*: a struct grew in a header and objects that include it
  were not rebuilt (a heap overflow in `SYS_STATS`). The Server build
  writes `.d` files now (`-MMD -MP`).
- *Two programs sharing one core for good* at 8 cores while others
  idled: a borrowed program was never offered again (`stealable`).
- *A pin that did not move the program*: given while the program was on
  core 0 for a page, the fault sent it back to its old core each time;
  a pinned program now goes home after a fault (`isr.c`).
- *Lines mixed on the serial port*: a task switch on core 0 in the middle
  of a kernel log line or a program's text let another task print inside
  it; a piece now goes out with interrupts off while the port takes bytes
  at once (`serial.c`).
- *`cpu selftest` on a busy host*: the page-move test read the program's
  counts before it had counted (pages on first use); it waits now.
- Test fixes: the placement checks look until each program was seen
  (programs touching new memory wait for core 0), the web admin check
  ignores requests the browser cancelled.

The numbers (`tools/bench_srv.py` on the released build, QEMU 8.2
without KVM on a 4-core host, one run each: rough, for comparing
builds; the host has 4 real cores, so 8 virtual ones cannot be faster
than 4):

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

What they say:
- *One core works as v5.5 did*: the web admin, downloads and the
  network are where Phase 0 measured them.
- *From two cores on the network has its own core*, woken by its own
  interrupts: a TCP echo takes 0.4-0.8 ms instead of 20 ms (one core
  serves the card at its 10 ms tick), and downloads (SFTP, SMB, File
  Station, TCP) run 8 to 40 times faster.
- *The web admin* serves the most requests at 2 cores, where it shares
  core 1 with the network. From 3 cores on it has a core of its own and
  every socket call moves to the network's core and back: 200-300 us a
  move under emulation, so fewer requests a second. With KVM a move costs
  far less (not measured here).
- *Programs run side by side*: four at once are all done in 5-6 s at 4
  and 8 cores, 11 s at one core in Phase 0.
- *Uploads got slower, and safer*: every write is now really flushed.
  Before Phase 6 the flush went to the disk while it was still busy with
  the write, and QEMU's IDE disk ignores a command then, so most flushes
  were dropped (Phase 6 step 1 waits for the write first). Measured the
  same hour on the same host: the Phase 6 start build uploads 0.24 MB/s
  (32 KiB through the file system: 45 ms), the release 0.12 MB/s at one
  core (164 ms), 0.18 MB/s with more cores. Batching the file system's
  writes (left out: the owner's lean scope) is what would speed them up.
- *An idle VM* costs its host 5 % of a core with one core, 9-12 % with
  2 to 8 (each core wakes for its own timer while it has work).
- *Memory*: the four network services start in about 1 MiB instead of
  3 MiB.

The soak (`tools/soak_srv.py`, 30 minutes, 8 cores, 128 MiB: SFTP and
SMB transfers, the web admin polled all the time, memory hogs and
programs, `cpu selftest` every fifth round): 84 rounds, 0 failed, 49 772
web admin requests answered. Its two memory hogs fit into the free
memory, so the swap file was on but unused: the soak now sizes them from
the memory and fails when no page went out, and ran again: 66 rounds,
0 failed, 347 384 pages out to the encrypted swap file and 334 851 back
in, 0 write errors, 0 damaged, 42 780 web admin requests.

## Later — VMs and containers (after the above has matured)

A VM manager for x86 guests: the CPU's virtualization (AMD-V/SVM can be
tested here under QEMU's emulation; Intel VT-x needs a host with KVM
and nested virtualization), the guest's memory, a virtual disk,
network card and firmware, and VMs on reserved cores. Proxmox must
expose virtualization to the SmolOS VM (CPU type "host", nested
enabled). Then a Container Manager: Linux containers run inside a small
Linux VM that the VM manager starts, driven from the web admin.
