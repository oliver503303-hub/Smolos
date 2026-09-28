# SmolOS — Stability Guide

A look at why SmolOS works the way it does, the failure modes that
will bite during a long uptime or under unusual input, and the small
set of changes that buy back the most reliability per line of code.

## Why this OS *should* work

The architectural choices are conventional in the right places — the
parts where deviation tends to bite first-time OS authors are the
parts SmolOS does by the book.

- **Two-stage BIOS boot via INT 13h LBA** is the well-trodden path.
  Stage 1 deliberately queries `INT 13h AH=48h` for the device's
  native sector size, so the same image works on 512-byte HDD and (in
  principle) 2048-byte CD media. The build refuses to assemble if
  stage 1 exceeds 510 bytes — a free size check.
- **Long-mode entry is correct.** Identity-mapped 1 GiB with 2 MiB
  huge pages, GDT loaded before the far jump, PAE+LME+PG enabled in
  the right order. The 64-bit kernel receives `boot_info_t` in `rdi`,
  which matches the SysV calling convention `kmain` expects.
- **Interrupts before scheduling.** GDT, IDT, and PIC remap happen
  while interrupts are still masked. The PIT only starts ticking
  after `kbd_irq_install` + `pic_unmask(0)` + `sti`. There is no
  window where a tick lands in an uninitialised IDT.
- **Per-process page tables with CR3-aware switching.** Each user
  task's PML4 has user mappings in `pml4[1]+` and shares the kernel
  half via the kernel PML4 entries. The scheduler skips the CR3 write
  when consecutive tasks share an address space — that avoids an
  unnecessary TLB flush on the common kernel-task → kernel-task path.
- **Ring 3 entry via `iretq`.** The user trampoline uses an iretq
  frame with `CS=0x1B`, `SS=0x23`, `RFLAGS.IF=1`, and the TSS's
  `rsp0` is updated on every context switch so syscalls and IRQs
  from user mode land on the right kernel stack.
- **Persistence is honest.** SmolFS lives at fixed LBAs, the
  superblock/inode/data layout is documented in the Makefile, and
  there's a ramfs fallback when no disk is attached so the same code
  path runs in either configuration.

The known weakness is documented: CD/El-Torito boot doesn't work
because SeaBIOS exposes 2048-byte sectors and stage 1 was sized for
512. The IDE path is the supported one and the README says so. That
kind of "we know, here's why, use the other path" is what a real
project looks like.

## Why this OS *will* misbehave (and when)

These aren't reasons it doesn't boot — it boots fine. They're reasons
it gets fragile under long uptime, unusual input, or a poorly-behaved
user app. Ranked roughly by how often they'll bite.

### 1. The bump kheap leaks task stacks forever

`mem.c` carves a 1 MiB chunk for `kmalloc` and `kfree` is a no-op.
Every kernel task pulls a 16 KiB stack from that pool. `task_exit`
sets the task slot to `TASK_FREE` but never returns the stack:

```c
// mem.c
void kfree(void *p) { (void)p; }

// task.c
void task_exit(void) {
    ...
    t->state = TASK_FREE;          // free slot (stack leaks for now)
    ...
}
```

That's ~64 spawn/exit cycles before the kheap is exhausted. After
that, `task_spawn_kernel` returns `NULL`, callers don't check it, and
launching the next app silently does nothing. Worse, `kmalloc(0)` is
not always treated as an error elsewhere.

### 2. No locking around PMM, kheap, or scheduler state

`pmm_alloc_frame` walks the bitmap, sets a bit, decrements
`pmm_free_count`, zeroes the frame, and returns. None of it is under
a `cli`/`sti`. A PIT tick that lands mid-walk and runs another task
which also allocates can race the bitmap update — both tasks get the
same frame, and `pmm_free_count` is wrong.

The scheduler's `pick_next` reads `pit_ticks()` and walks
`g_tasks[]` without IRQs disabled. A tick that lands inside
`sched_yield` re-enters the scheduler. The window is small, but it's
there.

### 3. Stack overflow is silent corruption

Each task gets a 16 KiB stack via `kmalloc` — no guard page below it.
A recursive kernel function or a long stack frame walks off the
bottom of the stack and into the next bump-allocated object. There's
no `#PF` because the page is mapped and writable. You discover the
overflow as random data corruption hours later.

### 4. Syscalls trust user pointers

`sys_write`, `sys_fsread`, `sys_fslist`, and `sys_disk_info` take
pointers from user mode and dereference them with no validation:

```c
static int sys_disk_info(uint32_t *out) {
    if (!out) return -1;
    out[0] = ata_present();   // user-supplied pointer, kernel write
    ...
}
```

A user task that passes a kernel address gets the kernel to write to
itself. With per-process page tables this is mostly contained (a user
PML4 doesn't normally map kernel-only pages writable from ring 3),
but the *kernel* code runs with kernel CR3 mappings and will happily
touch any canonical address.

### 5. The framebuffer is not reserved in PMM

`pmm_init` marks `[0x400000 .. 0x40000000)` as free without consulting
the VBE info block. If the linear framebuffer base lands inside that
range — common on real hardware, and possible on some QEMU VBE modes
— `pmm_alloc_frame` can hand out the framebuffer to a process. The
process scribbles, the desktop turns to confetti.

### 6. `task_sleep_ms` truncates to zero for sub-tick sleeps

PIT runs at 100 Hz, so one tick is 10 ms. The conversion is:

```c
t->wake_tick = pit_ticks() + (ms * 100) / 1000;
```

`task_sleep_ms(5)` becomes `+ 0` — the task wakes on the very next
yield. Anything below 10 ms is effectively `sched_yield`.

### 7. ATA PIO blocks the WM task

The disk driver spins on the BSY bit. `fs_*` calls from inside a WM
event handler freeze the desktop until the read finishes. On a slow
disk that's visible.

### 8. No double-fault handler on a separate stack

`idt_init` installs all 256 vectors with `ist=0`, so a stack overflow
in the kernel recursively faults on the same broken stack and triple-
faults the CPU — which on QEMU silently reboots. You lose the panic
screen exactly when you most need it.

### 9. FPU/SSE state isn't saved on context switch

The kernel is built with `-mno-sse`, so this is fine for kernel
tasks. But there is no `fxsave/fxrstor` (or `xsave`) in
`task_switch.asm`. As soon as a user app uses SSE, register state
bleeds between processes. For now no app does, so it's a latent bug.

### 10. SmolFS writes are not journaled

`fs_write` updates the data block then the inode (or vice versa — see
`smolfs.c`). A crash or power loss between the two writes leaves an
inode pointing at stale data, or stale data pointed at by no inode.
There is no fsck.

## The smallest set of fixes that buy the most stability

These are listed roughly in order of "what hurts users today vs. what
makes the code defensible long-term". Each one is small.

### Fix 1: Pool task stacks instead of leaking them

Allocate a small array of 16 KiB stack slots at boot. `task_spawn`
reuses a free slot; `task_exit` frees it. No general-purpose `kfree`
required.

```c
// task.c (sketch)
#define STACK_POOL_SIZE 16
static uint8_t stack_pool[STACK_POOL_SIZE][TASK_STACK_SZ] __attribute__((aligned(16)));
static uint8_t stack_used[STACK_POOL_SIZE];

static uint8_t *stack_get(void) {
    for (int i = 0; i < STACK_POOL_SIZE; i++)
        if (!stack_used[i]) { stack_used[i] = 1; return stack_pool[i]; }
    return 0;
}
static void stack_put(uint8_t *s) {
    for (int i = 0; i < STACK_POOL_SIZE; i++)
        if (stack_pool[i] == s) { stack_used[i] = 0; return; }
}
```

That alone eliminates the long-uptime collapse.

### Fix 2: Make `kmalloc` exhaustion loud

Today it returns `NULL` and execution continues until something
dereferences it. Either `panic("kheap OOM")` on the first failure or
have callers check and refuse to spawn. The current behaviour
makes every downstream bug look like a different bug.

### Fix 3: Disable IRQs around PMM and kheap mutations

The cheapest correctness win:

```c
uint64_t pmm_alloc_frame(void) {
    uint64_t flags = irq_save();
    ... existing body ...
    irq_restore(flags);
    return pa;
}
```

Same for `pmm_free_frame`, `kmalloc`, and the body of `sched_yield`
and `pick_next`. With only a single CPU and `cli` being one byte,
this is essentially free.

### Fix 4: Reserve the framebuffer in the PMM

After `gfx_init`, walk `[fb_addr, fb_addr + width*height*bpp/8)` and
mark each frame in the bitmap as used. Two-line change, removes a
class of "graphics goes wrong after running app X" bugs.

### Fix 5: Validate user pointers in syscalls

Add a helper that checks a user-supplied pointer + length is fully
inside user-mappable address space *and* present in the current
PML4:

```c
static int user_ok(const void *p, size_t n) {
    uint64_t a = (uint64_t)p, b = a + n;
    if (b < a) return 0;                              // overflow
    if (a < 0x400000ULL || b > 0x800000000000ULL) return 0;
    return vmm_user_range_present(a, n);              // walk PML4
}
```

Reject any syscall where `user_ok(buf, n)` is false. This is the
single biggest "user app can't crash the kernel" upgrade.

### Fix 6: Add a guard page below each kernel task stack

Map the page just below `t->stack_base` as not-present. A stack
overflow now triggers `#PF` with a clear faulting RIP and a recovery
path (kill the task) instead of writing into the next allocation.

### Fix 7: Round `task_sleep_ms` up

```c
uint64_t ticks = (ms * 100 + 999) / 1000;
if (ticks == 0) ticks = 1;
t->wake_tick = pit_ticks() + ticks;
```

`task_sleep_ms(1)` actually sleeps a tick instead of spinning.

### Fix 8: Double-fault handler on an IST stack

Allocate a 4 KiB IST stack, point TSS IST1 at it, set the IDT entry
for vector 8 (`#DF`) to use IST1. The handler just panics with a
known message. Now stack-overflow bugs render a screen instead of a
silent reboot.

### Fix 9: Move ATA off the WM task

Spawn an `io` kernel task that owns the disk. WM event handlers
enqueue read/write requests and `task_sleep_ms` (or block on a
condition variable) until the IO task signals completion. Desktop
stays responsive during a `fs_write`.

### Fix 10: Tighten the build

Add `-Werror`, `-Wshadow`, `-Wstrict-prototypes`, `-Wmissing-prototypes`
to `CFLAGS`. Fix what falls out — usually 5–20 sites, often the bugs
worth fixing anyway. This is the cheapest one-line commit in the
list.

### Fix 11: Two-phase write in SmolFS

Write the data block first. Only then update the inode to point at
it. A crash before the inode write leaves the *old* (still-valid)
inode pointing at the *old* data block — the new data is leaked but
the FS is not corrupt. No journal needed.

### Fix 12: Save/restore FPU+SSE in `task_switch`

Even if no app uses SSE today, set `CR0.TS` on context switch so the
first FPU instruction in a new task triggers `#NM` and the kernel
can `fxrstor` lazily. Cheap insurance for the day a port of `dosbox`
or `libm` lands.

## Tier list of severity

| Tier | Issue                                  | When it bites               | Status (v1.2) |
| ---- | -------------------------------------- | --------------------------- | ------------- |
| S    | Stack leak on `task_exit`              | After ~1 hour of normal use | fixed (v1.0 — stack pool) |
| S    | No syscall pointer validation          | First malicious user binary | fixed (v0.3) |
| A    | No locking in PMM/kheap                | Heavy task spawn/exit churn | fixed (v1.0) |
| A    | Framebuffer not PMM-reserved           | After enough allocations    | fixed (v1.0) |
| A    | No double-fault IST                    | Any kernel stack overflow   | fixed (v1.0) |
| A    | kheap exhaustion → panic               | Slow leak anywhere          | **fixed (v1.2 — growable heap)** |
| A    | Kernel-side fault → panic              | Any non-critical task bug   | **fixed (v1.2 — page-fault triage)** |
| A    | No kernel watchdog                     | Scheduler jam stays jammed  | **fixed (v1.2 — `kwd` task)** |
| B    | No guard pages                         | Random corruption surfaces  | partial (v1.2 — stack canaries) |
| B    | `task_sleep_ms` rounds down            | Animations skip frames      | fixed (v1.0) |
| B    | ATA hang stalls calling task forever   | Slow/dead disk              | **fixed (v1.2 — wall-clock timeout + SRST)** |
| B    | No CR0.WP / SMEP / NX                  | Silent kernel corruption    | **fixed (v1.2 — protections enabled)** |
| B    | DHCP one-shot, no renew, no link-state | Long-uptime / NIC reset     | **fixed (v1.2 — RFC 2131 T1 + carrier track)** |
| B    | Panic loses message if printf is broken| Diagnose-when-it-matters    | **fixed (v1.2 — direct-serial panic mirror)** |
| C    | FPU not saved on context switch        | Latent — no app uses it yet | open |
| C    | SmolFS not crash-safe                  | Power loss during write     | **partial (v1.2 — dirty flag + fsck-on-mount)** |
| C    | `-Werror` not set                      | Lets future bugs in         | open |

## v1.2 hardening — what changed and why

The v1.2 release lands a focused stability rollup. Each item below
maps to one of the failure modes in the table above.

### Page-fault triage (`isr.c`)

Kernel-mode faults used to unconditionally panic. v1.2 splits the
case:

- NMI / `#DF` / `#MC` → still panic (genuinely unrecoverable).
- Page fault whose CR2 looks like a stack overflow (just below the
  running task's stack base, or inside the canary zone) →
  `task_kill_current("kernel stack overflow")`.
- Any other kernel-mode fault inside a non-critical kernel task →
  `task_kill_current(<exception name>)`. Critical tasks (`idle`,
  `wm`, `pihole`, `piwd`) still panic because the rest of the
  system can't continue without them.

The result: a mis-typed pointer in a worker task no longer kills
the whole box.

### Stack canaries (`task.c`)

Each pool entry carries a 16-byte canary at its lowest address;
`switch_to` validates it on every context switch. A stack
overflow that walks past the bottom of the stack now logs the
offender's name on serial and panics with a directed message,
instead of corrupting the next slot in `g_stack_pool`. Without an
MMU page we can mark not-present, the canary is the next-best
lazy detector.

### Growable kheap (`mem.c`)

The bump heap is now a chain of segments. `kheap_init` accepts
whatever maximum-contiguous PMM run it can get (down to a 1 MiB
floor); `kmalloc` grows on demand by chaining additional 1 MiB
chunks when the active segment fills. NULL is only returned when
PMM is genuinely empty. `kheap_init` no longer panics on a
fragmented PMM bitmap.

### Kernel watchdog (`kwatchdog.c`)

A new `kwd` task samples `pit_irq_count()` every second. If the
counter doesn't advance for 20 s it calls `power_reboot()`. While
healthy it logs a heartbeat (`[kwd] kernel alive: …`) every 30 s
so a headless or framebuffer-wedged box still tells the operator
it's alive. Best-effort: if it can't spawn the kernel logs a
warning and continues.

### Page protections (`cpu.c`)

`cpu_init` enables `CR0.WP`, `EFER.NXE`, and `CR4.SMEP` when
CPUID advertises support, and reports SMAP availability. SMAP is
deliberately not enforced — the syscall path reads user buffers
directly and would need STAC/CLAC wrappers; that's a follow-up.

### ATA timeout-with-abort (`ata.c`)

Disk polls run on a wall-clock budget (`pit_ticks()`-derived):
5 s for normal reads/writes, 2 s for IDENTIFY at boot. On timeout
the driver pulses SRST on the device control port to clear a
stuck BSY bit. A bad sector takes the FS read path down for
*one* call, not forever.

### virtio-net link tracking + DHCP renew (`net_proto.c`)

- Detects link-up→down: drops bound state so a brief carrier loss
  doesn't leave us claiming our old IP.
- Detects link-down→up: restarts DHCP with a fresh xid.
- When bound, re-issues `DHCPREQUEST` at the 50% mark of the
  configured lease (RFC 2131 T1) using a new "renewing" state.

Default lease length is pinned at 3600 s pending option-51 parsing.

### SmolFS dirty flag + fsck-on-mount (`smolfs.c`)

Superblock gained a `dirty` flag (set on mount, cleared by
`sfs_sync_clean()` during orderly shutdown) and a `fsck_repairs`
counter. On a dirty mount we run a small fsck: validate every
inode's `block_count`, `size`, name terminator, and block
pointers; any inode that fails is zeroed. A bad shutdown can no
longer brick the file table.

### Direct-serial panic (`panic.c`)

`panic()` writes `*** KERNEL PANIC: <msg> ***` to COM1 byte-by-byte
via raw `outb`, *before* touching kprintf or gfx. A panic caused
by a corrupted printf path or a wedged framebuffer still reaches
the operator over serial.

## v3.0 hardening — what changed and why

v3.0 was the first release developed with the OS actually running
under QEMU on every change (headless, driven over QMP — see
`NOTES_FROM_LAST_AI.md`). Three independent code audits fed a fix
sweep; the kernel-side items are below, the ~40 app-level items are
listed in `versions/v3.0/changes.md`.

### Scheduler: `sched_yield` is now atomic (`task.c`)

`sched_yield()` used to run `pick_next()` + `switch_to()` with
interrupts enabled. A PIT tick landing between `g_current = next`
and `task_switch` made the nested `sched_tick` save the *outgoing*
task's RSP into the *next* task's slot — two tasks then resumed on
one stack. The pair now runs under `irq_save_cli()`; `task_switch`
already saves/restores RFLAGS per task so the incoming task gets its
own IF state back.

### Deferred stack release (`task.c`)

`task_exit()` returned its own stack to the pool while still running
on it (and then re-enabled IRQs, so ISR frames were pushed onto a
"free" stack a concurrent spawn could hand out). Exiting tasks are
now `TASK_ZOMBIE`; `pick_next` releases the stack only when a
*different* task is current. `task_kill_current` uses the same path
instead of leaking the slot. Kernel task stacks also grew from 16 KiB
to 32 KiB — the Terminal / DOS-prompt shells plus a SmolFS write
stacked ~8 KiB of frames on top of the WM loop.

### Syscalls run with interrupts enabled (`idt.c`)

Vector 0x80 was a 64-bit *interrupt* gate, so every syscall ran with
IF=0. `SYS_READ` → `kbd_getc()` → `hlt` with IF=0 halted the machine
for good, and the PIT-timed ATA timeouts could never expire from a
syscall. It is a trap gate (type 0xF) now.

### RTC (`rtc.c`)

Bounded UIP wait (a board with no RTC reads 0xFF forever, and the WM
polls the clock every second); read-twice-until-equal so an update
starting between the UIP check and the reads can't tear the time;
correct 12-hour mode (12 AM / 12 PM were both off by 12 h); CMOS
reads no longer set the NMI-disable bit; month/day/hour clamped so a
dead CMOS can't index the calendar apps' tables out of bounds.

### ATA (`ata.c`)

A single-owner busy flag around each command (two tasks interleaving
port writes corrupted both transfers); LBA range checked against the
drive's IDENTIFY capacity, not just LBA28; `ata_abort()` on every
error exit, not only the timeout; and a raw-iteration bound on the
poll so it still terminates when the PIT is dead — which is exactly
when the watchdog is trying to reboot through `sfs_sync_clean()`.

### SmolFS + fs mirror (`smolfs.c`, `fs.c`)

A read error while rebuilding the block bitmap used to leave it
half-built and mount anyway, so the next write could allocate a
block owned by a live file. The bitmap is now marked invalid (all
blocks "used") and writes fail cleanly while reads keep working. The
superblock geometry (version, inode count, block count, first data
LBA) is validated against the compile-time layout before mounting.
`fs_write`/`fs_unlink` commit to disk *first* and propagate the
result, so a full disk is reported instead of silently losing the
file at reboot; on-disk files larger than the 4 KiB mirror are
flagged read-only instead of being truncated by the next write.

### IRQ, mouse, cursor, net, printf (`irq.c`, `mouse.c`, `cursor.c`, `net.c`, `printf.c`)

Spurious IRQ 7/15 are detected via the PIC in-service register and
not EOI'd as real interrupts. `mouse_init` bails out (mouse off,
keyboard intact) when the i8042 never returns its config byte
instead of writing a fabricated one back. `g_mouse` is volatile and
`cursor_tick` clears `dirty` before sampling so a packet can't be
lost; the WM snapshots x/y/buttons under `cli`. The virtio rings are
`volatile` (the compiler had hoisted `used->idx` out of the reap
loop) and TX reaps before reusing a buffer. `ksnprintf` stages into
the caller's buffer directly instead of a 256-byte temp.

### Watchdog (`kwatchdog.c`)

The PIT-stall detector could never fire (it sleeps on the very tick
counter it watches). It now also monitors a heartbeat the WM loop
bumps every iteration and logs, with the current task name, when
the desktop has stopped iterating for 10 s — the realistic failure
(an app handler spinning) is now visible on serial.

### Window manager (`wm.c`, `dialog.c`, `desktop.c`, `contextmenu.c`)

Right-click used to skip the redraw, so the context menu was never
painted and the cursor froze while it was open; `dragging_idx` /
`resizing_idx` survived the window they pointed at being closed
(the next window created in that slot inherited the drag); the
cursor was painted over on incremental repaints; `WM_EVT_MOUSE_MOVE`
was declared but never sent; the tenth desktop icon sat under the
taskbar; dialogs latched their OK button on right-click (which never
gets a MOUSE_UP); and a prompt's completion callback could run into
an app state whose window had been closed. All fixed; the prompt now
verifies its owner window is still alive (`wm_find_by_user`).

## v3.1 hardening — the network path

Preparation for anything that talks to the Internet for real (an SMB
client, a browser): the desktop build's ARP / IPv4 / ICMP / UDP / DHCP
/ DNS path was fuzzed and hardened. `tools/fuzz_netproto.c` compiles
`net_proto.c` on the host with stubbed driver entry points and throws
millions of random and mutated frames at `net_proto_rx()` under
AddressSanitizer + UBSan; it is the regression test for everything
below (run it after touching the parsers).

- **ARP-cache poisoning** — any frame from the LAN could rebind the
  gateway's IP to an attacker's MAC (passive learning from IP traffic
  and unsolicited ARP both overwrote existing entries). Now: passive
  information only *fills* an empty slot; a binding is *replaced* only
  by an ARP reply to a request we sent for that IP within the last 3 s;
  multicast / zero / broadcast / our-own MACs are never learned; an ARP
  claiming our IP is logged as a conflict and ignored; eviction is
  round-robin and skips the gateway. Outgoing requests are rate-limited
  (100 ms per target) and the bogus duplicate request to a
  00:00:00:00:00:00 destination is gone.
- **IPv4** — header checksum verified; fragments (offset ≠ 0 or MF)
  dropped instead of parsed as whole datagrams.
- **ICMP** — echo requests from non-unicast sources (0.0.0.0, broadcast,
  multicast, our own address) are not answered (reflection /
  amplification).
- **DNS** — a reply is accepted only from the configured resolver, on
  the exact ephemeral port we asked from, with the matching transaction
  ID, QR set and RCODE 0; answers that aren't unicast addresses are
  rejected; negative answers are cached for 5 s (the old code re-sent
  the query on every 100 ms app tick); names are validated
  (`[A-Za-z0-9.-]`, ≤ 63 chars — long names used to be truncated for
  retries but sent whole, so they never matched the cache). Shared
  DNS/ping state touched from the WM task is updated under `cli`.
- **DHCP** — option 51 (lease time) is parsed and clamped instead of a
  fixed hour; NAK restarts discovery (it used to re-REQUEST forever);
  an unanswered renew drops the address when the lease actually
  expires; retransmits back off 2 → 4 → 8 → 16 s; offered addresses
  must be unicast; a renew that changes the address flushes the ARP
  cache.
- **Ping** — the first echo to a host with no ARP entry used to be
  reported as "failed"; it is now retried every 200 ms until ARP
  resolves and the RTT clock starts at the real send.
- **virtio-net** — the driver no longer trusts what the device wrote to
  the used ring: RX ids must be our descriptors, buffer addresses must
  be our RX buffers, byte counts must fit; TX descriptors are freed only
  if we actually handed them out (a repeated id double-linked the free
  list); both drain loops are bounded per poll.
- Signed-shift UB in the DHCP option decoder (found by UBSan) fixed.

Still missing for a browser or SMB: there is no TCP in the desktop
build at all (the Pi-hole flavour has a passive listener only), no
socket layer, no IP reassembly, no IPv6. A TCP client with
retransmission and a receive window is the next milestone; the parsers
underneath it are now the part you can trust.

## What's already good and shouldn't change

A few things in this codebase look like potential issues but are
actually fine — worth calling out so they don't get "fixed" later:

- **The scheduler's CR3 skip when `target == g_current_cr3`.** That
  is the right TLB optimisation; do not write CR3 unconditionally.
- **The choice to keep `kfree` as a no-op.** A general allocator is
  the wrong abstraction for a kernel this size — pools are simpler
  and easier to reason about. Don't add a free list to the bump heap;
  add pools (Fix 1) instead.
- **Polled login before IRQs are enabled.** Counter-intuitively this
  is the safer design — there is no possible IRQ-driven bug at login.
  Don't move it after `sti`.
- **Identity-mapped 1 GiB.** That's the simplest model that works for
  a kernel this size; resist the urge to introduce higher-half
  mapping until you actually need >1 GiB of RAM addressable.

---

Built by Oliver. This guide is observations from reading the source,
not a list of complaints — every one of the issues above is normal
for an OS at this stage of development, and the architecture is
genuinely sound where it matters.

## v3.2 hardening — the kernel heap

Until v3.1 `kmalloc` was a bump pointer over 8 MiB (plus 1 MiB growth
segments) and `kfree` was `(void)p;`. Every app open/close leaked its
state struct, Paint leaked its 576 KiB canvas per open, and nothing
could ever tell you *who* was leaking. Worse, a use-after-free or a
buffer overflow was invisible: freed memory was never reused, so the
bug never showed until it did. v3.2 replaces it with `src/kernel/kheap.c`
(`mem.c` keeps the PMM and gains `pmm_alloc_contig` / `pmm_free_contig`).

### Layout

- **Small blocks** (payload + 8-byte trailer ≤ 4 KiB): 16 size classes
  (16 … 4096 B) with a singly linked free list each, carved out of
  64 KiB arenas taken from the PMM (16 KiB / one-block arenas on a
  fragmented map). Arenas are never returned; their blocks are recycled.
- **Large blocks**: their own run of frames (`pmm_alloc_contig`),
  released straight back to the PMM on `kfree`. A closed Paint window
  returns its canvas; the watchdog's `heap=used/total` line drops back
  to baseline.
- **Every block** carries a 32-byte header `{magic, class, state,
  size, front guard, caller, link}` immediately before the payload and
  an 8-byte trailer guard immediately after the *requested* size. Both
  guards are derived from the block address, so writing the "right"
  constant somewhere else still fails. `caller` is
  `__builtin_return_address(0)` of `kmalloc`/`kzalloc` — resolve it
  with `nm -n build/kernel.elf`.
- Payloads are 16-byte aligned and **zero-filled** on allocation. The
  bump heap handed out zeroed frames and callers were written against
  that; making `kmalloc` return recycled, poisoned memory would have
  been a silent behaviour change across 40 apps. `kzalloc` is kept as
  an alias.

### What it refuses to trust

`kfree` validates alignment, address range, magic, front guard and
trailer before touching anything. Every failure is counted in
`kheap_stats_t`, logged once on serial with the caller address (16
lines per category, then quiet), and *survived*:

| Misuse | Detected by | Outcome |
| ------ | ----------- | ------- |
| double free | header already `FREE` | ignored; logs who freed it first |
| foreign / interior / misaligned pointer | guard or alignment mismatch | ignored |
| overflow past the requested size | trailer on `kfree`; also by the walker on live blocks | small block quarantined (never reused), large block still returned; the allocator address is logged |
| write after free | 0xDD poison verified by `kheap_check()` (first 64 B on the light walk the watchdog runs every 30 s, whole block on `heap check`) | logged, re-poisoned |
| free-list corruption | popped block fails magic/class/guard | the whole class list is abandoned and a fresh arena carved |
| out of memory | `pmm_alloc_contig` fails | `0` returned, counted, logged; requests > 256 MiB rejected |

`kheap_check()` runs under `cli`; the light walk costs a few
milliseconds on a few MiB of arenas, which is why the deep walk is a
shell command and not a timer.

### Consequences elsewhere

- **Freed addresses are recycled**, so anything that kept a pointer to
  an app's state after `WM_EVT_CLOSE` is now a real use-after-free
  instead of a harmless read of stale memory. Every app was re-checked:
  all of them `kfree(s); return 0;` and nothing touches the state
  after that. The one asynchronous path — `wm_prompt` completion
  callbacks — used `wm_find_by_user(state)` as its liveness test, which
  a recycled address could satisfy with a *different* app's window.
  The prompt now also records the owner's `on_event` handler and
  requires both to match.
- **The Music Box player task** never held a pointer to the window
  state (only a static score pointer + flag), so it needed no change.
- Task stacks are a separate static pool (`task.c`) and are not
  affected.

### Tooling

- `tools/test_kheap.c` compiles `kheap.c` on the host with a
  malloc-backed fake PMM under ASan/UBSan: 300 000 random
  alloc/free/realloc ops with pattern verification and periodic deep
  walks, 200 Paint-sized open/close cycles that must not grow the heap,
  then every detector is triggered on purpose and the heap must keep
  serving afterwards. Run it after any change to `kheap.c`.
- Shell: `heap` (summary), `heap classes`, `heap leaks` (top live
  allocation sites), `heap check` (deep walk, faults on serial).
- Serial: `[kwd] kernel alive: uptime=…s heap=…K/…K live=N faults=F`
  every 30 s; `[kheap] FAULT …` / `[kheap] CHECK …` lines name the
  problem and the caller.

## v3.3 — the installer and the CD boot path

### Why the CD never booted

`make run-cd` had been marked "currently broken" since v1.x. Two
independent causes, both in the first 600 KiB of the image:

1. On an El Torito *no-emulation* boot, INT 13h addresses the whole CD
   in 2048-byte sectors. Stage1 asked for "LBA 1" expecting the second
   512-byte sector of the image and got the second 2 KiB of the ISO's
   system area. The ISO tooling exists to fix exactly this:
   `-boot-info-table` writes the boot image's CD LBA into the boot
   sector at offset 12. The Makefile had disabled it because stage1 kept
   code there. Stage1 now starts with `jmp short start` and reserves
   offsets 8..63.
2. Even with the base known, 512-byte offsets inside the image (stage2 at
   byte 512) are not addressable on a 2048-byte-sector device. The layout
   is now 2048-byte aligned: stage2 at byte 2048, kernel at byte 34816.
   Both stages divide byte offsets by the sector size INT 13h AH=48h
   reports, so one set of bytes boots from either device.

### Installing from memory, honestly

Setup writes the copies of stage1 (0x7C00), stage2 (0x8000) and the
kernel (0x10000, stage2's load buffer) that this boot left behind. That
only works if nothing has modified them, so:

- the kernel copy carries its boot header and Setup recomputes the
  CRC32 over it before writing (a corrupted buffer refuses to install
  rather than producing an unbootable disk);
- both bootloaders keep every run-time variable, the DAP, the VBE and
  drive-parameter buffers in scratch memory (0x0700 and 0x0800..0x0FFF)
  instead of in their own image. Before this the installed MBR differed
  from `boot.bin` at four bytes (drive number, sector size, base LBA)
  and stage2 at dozens — harmless today, an accident waiting to happen;
- every sector written is read back and compared, and the whole path is
  tested by `tools/qemu_install.txt` with a host-side `cmp` against the
  build outputs afterwards.

The PMM starts at 4 MiB and the kernel's BSS ends around 2.5 MiB, so
nothing the kernel does before Setup runs can touch those buffers; the
CRC check is there for the day that stops being true.

### Setup runs before the file system is mounted

`sfs_mount()` formats any attached disk whose superblock magic is
missing (v1.x behaviour, kept: a blank disk on a normal boot becomes a
SmolFS disk). On the installer path Setup runs after `ata_init()` and
*before* `fs_init()`, so a blank target is partitioned, formatted and
seeded by Setup, not silently formatted by the mount.

### Login after the file system

The login moved from before `pit_init()` to after `fs_init()` so it can
read `setup.cfg`. `kbd_getc()` works in both polled and IRQ mode, and
nothing in `do_login` needed the old "IRQs off" invariant. The password
check is a salted FNV-1a hash comparison — it keeps the password out of
the file in clear, nothing more; treat it as a convenience, not a vault.

## v4.0 — processes

The apps used to be handlers the window-manager task called in ring 0
with the kernel's own address space: any bug in any app was a kernel
bug. v4.0 puts them in ring-3 processes. The design choices that matter
for reliability:

- **Isolation by page tables, not by trust.** A process sees the kernel's
  identity map only through supervisor-only entries (stage2's PDEs carry
  US=0), so a jump or read into kernel memory is a page fault (the Crash
  Test "Jump into the kernel" button: `err=0x15`, user instruction fetch
  from a supervisor page). Its own memory is confined to [1 GiB, 3 GiB).
- **The kernel never trusts a user pointer.** Every syscall argument is
  checked with `proc_user_range_ok()` — a page-table walk of the
  caller's own address space — before it is dereferenced. `SYS_WRITE`
  with a kernel address returns -1 ("Bad pointer to a syscall"). Should a
  pointer pass and still fault, `isr.c` ends the process, not the kernel.
- **Faults end the process, nothing else.** `proc_fault_current()` marks
  it dead and exits the task; the WM-task reaper closes its windows,
  frees the back-buffers, event queue and address space. The reaper
  never runs on the dying task, so nothing is freed underneath it.
- **A hung program can always be ended**: Task Manager's End Task calls
  `proc_kill`, and the window proxy treats a second click on X more than
  2 s after the first as "not responding — end it". The victim task is
  made a zombie from outside; it only ever blocks in event wait / wait /
  sleep, where it holds no lock.
- **Stacks have a guard page.** 256 KiB below `0x80000000`, unmapped
  below that: infinite recursion is a clean page fault (`err=0x6`).
- **FPU state is per task.** Kernel code is `-mno-sse` and never touches
  the FPU; user tasks get `fxsave`/`fxrstor` on every switch, from a
  clean template at spawn.
- **Back-buffers are page-aligned PMM runs**, not heap blocks: the first
  version mapped a `kmalloc` large block whose header lived in the first
  page, and the process's first pixel overwrote it (caught by the v3.2
  heap walker as "large block damaged"). Frames mapped into a process
  carry the PTE "shared" bit so the address-space teardown leaves them to
  their owner.
- **The WM state has a lock.** The WM task holds `wm_lock` for its whole
  iteration; syscalls that create/close windows or open dialogs take it
  too. It is recursive for its owner so proxy handlers can call back in.
- **Latent bugs surface.** Calculator's key table had an unused slot
  with a NULL label; the kernel build read address 0 (mapped) and drew
  garbage, ring 3 page-faulted. The runtime's text functions now treat
  NULL as empty, and the table is skipped properly.

## v4.1 — the libc and two WM races it exposed

A text program is a different kind of client from a GUI app: it writes
in bursts and then blocks, so it pumps the event loop rarely. That
exposed two v4.0 kernel bugs that the GUI apps papered over by
repainting all the time:

- **A lost flush.** `wm_redraw()` did the full repaint and *then*
  cleared `g_global_dirty`; `draw_window()` cleared `w->dirty` after
  painting. `SYS_WIN_FLUSH` runs on the process task and only sets
  those flags. When it landed during the WM's own repaint (a full
  wallpaper redraw takes several ms), the clear at the end wiped it and
  the process's last frame was never blitted. GUI apps flushed again on
  the next timer tick; `primes` flushed once at exit and showed one
  line. Fix: clear the flags *before* drawing. A set during the draw
  survives to the next iteration. Rule: a flag another task can set is
  cleared before the work it requests, never after.
- **An event from a NULL window.** `wm_create()` focuses the new window
  and fires FOCUS at its handler before returning; `proc_win_create()`
  stored `u->w` after the call, so the proxy filled the event's
  rectangle from `((window_t *)0)->x…` — address 0 is a present
  supervisor page, so the read succeeded and returned the real-mode IVT
  (`0xF000xxxx` values). The runtime dutifully adopted the garbage rect
  and clipped every pixel. Fix: the proxy ignores callbacks until the
  pointer is stored; `ev_fill_window` guards NULL; the runtime ignores
  events with a zero-size rect. Rule: anything reachable from a kernel
  callback must be initialised before the call that can trigger it.

Library rules that keep programs honest:

- `stdout` is line-buffered and the console repaints at most every
  30 ms; `stdin` reads and `exit()` flush first, so output is never
  stuck in a buffer when the program waits or ends.
- `stderr` is unbuffered and goes to the serial log as well as the
  console: a program's complaint is visible in the QEMU log even when
  the window is gone.
- The heap is per process (`brk`), 16-byte aligned, coalescing on free;
  `libctest` exercises 200 mixed blocks, a 300 KiB block and `realloc`
  growth. A bad `free` corrupts only the process.
- `kmalloc` for the ported GUI apps is `malloc` + `memset`; it must stay
  zero-filling, several apps rely on it.
- `sys_exit` is `noreturn`; `exit()` runs `atexit` handlers, flushes,
  keeps the console open until closed, then calls it.

## v5.0 — the file system and the network

Two subsystems that face the outside world, and the rules that keep
them from taking the kernel down:

- **The VFS is serialised by one task lock** (`vlock` in `vfs.c`): the
  FAT driver has no locks of its own and keeps its cursor state in the
  caller's `fat_ent_t`. Two tasks never run FAT code at once, so the
  sector cache and the FAT chains cannot be torn. The lock is never
  held across a blocking wait; disk I/O polls.
- **Metadata writes are write-through.** Every directory or FAT sector
  change is written before the call returns. A power cut in the middle
  of a write can lose that one operation (the chain and the entry are
  written in an order that leaves either the old or the new state), but
  never the rest of the volume. There is no write-back cache to flush.
- **The cache lines are 512-byte aligned.** The first driver derived a
  sector's base pointer as `p - (p % 512)` from a pointer into an
  *unaligned* line and rewrote directory sectors from a shifted buffer:
  the root directory vanished after the first write. `fatls.py --check`
  from the host caught it. Rule: an independent reader checks every
  image the kernel writes in the tests.
- **Paths are normalised once, at the boundary.** `vfs_normalize`
  resolves `.`, `..`, both slash kinds and the drive letter before any
  backend sees a path, so `..` cannot escape `C:\www` in the web server
  (the server also refuses anything that does not start with `/www/`).
- **Names are validated** (`name_valid` in `fat32.c`): no control
  characters, no `\ / : * ? " < > |`, no trailing space or dot, at most
  255 bytes; a bad name is `ENOENT`, never a half-written entry.
- **The TCP tables are guarded by disabling interrupts** for the length
  of each call (all short; no waiting with IRQs off). Blocking calls park
  the task with `task_block_current` and are woken by the net task; a
  killed task leaves a stale waiter pointer that `task_wake` ignores.
- **Every inbound segment is checksummed** against the pseudo-header,
  reflection sources (0.0.0.0, broadcast, multicast, ourselves) are
  dropped, a SYN to a port nobody listens on gets a RST, and a segment
  outside the window is acknowledged but never stored. Out-of-order
  data is dropped rather than reassembled: simpler, and the sender
  retransmits.
- **Buffers are fixed** (8 KiB each way, from the kernel heap at open),
  so a peer that never reads cannot grow anything: `send` blocks or
  returns `EAGAIN`. Datagram sockets keep at most four packets.
- **Services are off by default** and each one has a switch that stops
  the listener (the accept loop ends when its listener closes). The web
  server reads a request head with a 5 s deadline, answers one request
  per connection and closes.
- **The TCP code is fuzzed** with the rest of the stack
  (`tools/fuzz_netproto.c`): random and mutated segments, half of them
  aimed at live connections with correct sequence numbers, under ASan
  and UBSan.

## v5.1 — network services that accept logins

Web hosting, file sharing (SMB2) and a remote shell (SSH) are the first
parts of SmolOS that a stranger on the network can talk to and try to
log in to. The rules they follow:

- **Everything is off until switched on.** Control Panel > Web Hosting,
  File Sharing and Remote Shell (and Network Services) are the switches;
  `C:\system\services.cfg` remembers them. The ping reply stays on so a
  LAN scan still finds the PC.
- **The servers are user processes, not kernel code.** `sshd` and `smbd`
  (in `user/daemons/`) run in ring 3 with their own address spaces and
  reach the kernel only through system calls. A bug in a protocol parser
  ends that program, not SmolOS; Network Services shows it as stopped.
  Both parse input with bounds-checked readers and were fuzzed under
  ASan/UBSan on the host (`tools/daemon_host.c`, `tools/fuzz_sshd.py`,
  `tools/fuzz_smbd.py`) and against SmolOS in QEMU.
- **The cryptography is not home-made.** Key exchange, host key and
  packet cipher of SSH are OpenSSH's own files, copied unchanged from
  the signed 9.9p2 release (`lib/crypto/README.txt` lists every file and
  its checksum). The few SmolOS pieces (MD4, HMAC, PBKDF2) are checked
  against RFC test vectors (`tools/test_crypto.c`).
- **Randomness is a real CSPRNG** (`rand.c`): OpenBSD's arc4random
  construction (ChaCha20, re-keyed from its own output) fed by a SHA-512
  pool of TSC jitter at boot, the timing of every interrupt, and RDRAND
  when the CPU has it. Before v5.1 it was a seeded xorshift, which would
  have made SSH keys and NTLM challenges guessable. The SSH host key is
  made only once the pool reports enough input (or after a minute).
- **Passwords are never stored in a reversible or fast form.** The
  account password is PBKDF2-SHA256 with a random salt and 50000
  rounds; older `setup.cfg` files are upgraded at the next logon. The
  SMB sharing password is a separate password whose NT hash (what NTLM
  needs) is kept in `C:\system\smb\smb.cfg`; `C:\system` is never
  reachable over SMB (checked on every path, in any letter case, and
  hidden from listings), and the web server serves only `C:\www`.
- **Logins are slowed down, not just counted.** Each wrong password is
  answered after 2 s without holding up other clients; 3 failures end a
  connection; an address with 6 failures in 10 minutes is refused for
  10 minutes. SSH needs an account password (or a key in
  `authorized_keys`); an account without a password cannot log in over
  the network at all. SMB has no guest or anonymous logon and accepts
  only NTLMv2.
- **Integrity on the wire.** SSH uses chacha20-poly1305 with OpenSSH's
  "strict KEX" against the Terrapin attack. SMB signs every message
  (HMAC-SHA256) and refuses unsigned or badly signed requests; the NTLM
  MIC and the SPNEGO mechListMIC are verified.
- **Remote users get the Terminal, nothing more.** SSH offers the same
  command shell as the Terminal window (`cmdshell.c`, `SYS_SHELL`) minus
  the commands that open desktop windows. No port forwarding, no agent
  or X11 forwarding, no SFTP, one session per connection.
- **A program can be ended safely in the middle of a system call.**
  Before v5.1, `proc_kill` dropped a task wherever it was; a program
  killed while its system call held the file-system lock (or the window
  manager's) left that lock taken and every later file access hung.
  Now a kill that lands inside such a call is deferred until the call
  returns (`proc_call_begin/end` around every syscall); calls that hold
  no lock (sleeping, waiting for the network, waiting for events) end
  at once. `tools/qemu_kill.txt` kills a disk-bound program five times
  and checks the file system afterwards. Switching a server off uses
  the same path.
- **Timeouts compare time safely.** Both servers first computed
  `now - t` with `t` read after `now`, which wrapped around and closed
  fresh connections as "idle for 15 minutes"; `since()` clamps it.

## v5.2 — a browser that reads the internet, and HTTPS hosting

The browser is the first SmolOS program that parses data from anywhere
on the internet: HTML, pictures, compressed bodies, cookies, TLS
records. The HTTPS server is the second login-free service. The rules:

- **TLS is not home-made either.** Both use BearSSL (`lib/bearssl`,
  upstream git 7bea48e = the 0.6 release plus its 39 later fixes,
  files unchanged; `lib/bearssl/SMOLOS.txt` says how to check). It is
  small, has no dynamic allocation, and is constant-time; its own test
  programs (testcrypto, testx509) pass on the host. It speaks TLS 1.2
  only: that is the honest limit, the browser says so when a server
  wants 1.3.
- **Only strong TLS 1.2.** The browser offers ECDHE with AES-GCM or
  ChaCha20-Poly1305 first, then ECDHE/RSA with AES-CBC-SHA2/SHA1 for
  old servers; never RC4, 3DES, export or NULL suites, never SSL 3 /
  TLS 1.0 / 1.1. The server offers only ECDHE with AES-GCM or
  ChaCha20-Poly1305 (forward secrecy, AEAD); checked with
  `openssl s_client` for every cipher OpenSSL knows.
- **Certificates are checked, and trust is explicit.** Chains end at
  Mozilla's 121 roots (curl's `cacert.pem`, `lib/certs/README.txt`
  has its checksum and the cross-check) or at a certificate the user
  put into `C:\system\certs`. The date comes from the RTC; the host
  name from the URL (SNI + name check). The only error a user can
  override is "no trusted authority" — and only from the warning page,
  whose links carry a random one-time token (a web page cannot link to
  "continue anyway"). Expired, wrong-name, bad-signature errors cannot
  be overridden. "Continue" lasts for the window; "always trust"
  saves the certificate itself into `C:\system\certs`. Adding a root
  drops the TLS session cache so no resumed session skips a check.
- **Never build TLS from the host.** The CA list is taken from curl's
  published bundle, never from the build machine: the sandbox this was
  built in has TLS-intercepting proxy roots in its system store, and
  shipping those would let that proxy read every SmolOS connection.
- **Everything from the network is bounded.** Pages and pictures stop
  at 8 MiB / 4 MiB, downloads at 256 MiB (streamed to disk), headers at
  64 KiB, a gzip body inflates into a buffer that never exceeds the
  page limit, pictures larger than 4096x4096 are refused before any
  memory is reserved and all pictures of one page share a 96 MiB
  budget. The HTML tree is capped at 250 000 nodes and depth 200, the
  layout at 400 000 boxes and 5 nested tables. Every network wait has
  a timeout and a Stop button; a picture server that does not answer
  is not asked again for that page.
- **Parsers were fuzzed with sanitizers.** The browser's portable code
  (URL, cookies, HTTP, TLS glue, HTML, layout, pictures, gzip) builds
  on Linux (`tools/test_browser.sh`): 83 unit checks (all RFC 3986
  resolution examples, cookie domain/secure rules, entities, UTF-8)
  and 2 000 000 mutated inputs under ASan + UBSan without a report.
  stb_image's JPEG decoder overflows `int` on corrupt data; its file is
  built with `-fwrapv` so that is defined behaviour (the values are
  clamped anyway). The server was fuzzed the same way
  (`tools/fuzz_httpsd.py`: garbage, mutated ClientHellos, broken HTTP,
  held connections, path tricks) with both an EC and an RSA key.
- **Downloads cannot pick their path.** A server-suggested file name
  is reduced to one plain name (no folders, no drive, no ".") and
  never overwrites: `name (1).ext` and so on in `C:\Downloads`.
- **The HTTPS server only serves C:\www.** It maps each request path
  itself: `%xx` is decoded once, then every segment is checked — no
  `.`/`..`, no `\`, `:`, NUL or wildcard characters, no trailing dot or
  space (FAT would read `site.cfg.` as `site.cfg`) — before the path
  reaches the file system; `site.cfg` is refused in any case. It is a
  ring-3 program like sshd/smbd, with 12 connections (6 per address),
  a 20 s limit for the handshake and request head and 15 s for idle
  keep-alive connections.
- **Self-made keys use the kernel CSPRNG** and are made only once the
  random pool is ready (the same rule as the SSH host key). The
  certificate is P-256/ECDSA, CA:FALSE, serverAuth, valid 825 days; it
  is remade automatically when the computer's name or address changes.
- **Loopback does not open a spoofing hole.** TCP still drops segments
  that claim to come from our own address — unless they came through
  the new in-kernel loopback queue (`net_rx_loopback()`), which only
  our own sends can fill. 127.x is mapped to our own address at
  `connect()`.

## v5.3 — file transfer over SSH

`sftp`, `scp` and `scp -O` reach the disk through the SSH server now,
so the SSH login is also a file-access login. The rules:

- **Same login, same limits as file sharing.** Only an authenticated
  SSH session can start the `sftp` subsystem or run `scp -t` / `scp -f`
  (the only exec commands handled outside the shell). Every path goes
  through one function, `xfer_path()` (`user/daemons/sshd/sftp.c`):
  `\` and `/` separators, `.` / `..` resolved by name and clamped at
  `C:\` (no way above it), `C:` prefixes accepted, control characters,
  `"*?<>|:` and trailing dots/spaces refused (FAT would read
  `system.` as `system`). The result is refused if it lies in
  `C:\system` (case-insensitive). Listings of `C:\` leave `system`
  out; scp names sent by the client may not contain `/`, `\` or `..`.
  There are no symbolic links to follow on SmolOS.
- **Bounded by the SSH window, never by trust.** The subsystem's input
  is limited to the channel window we hand out (128 KiB); the window
  only reopens as requests are consumed. Replies are produced only
  while there is room for the largest one (40 KiB) below half the
  channel buffer and while the encrypted network buffer is under
  256 KiB. The v5.3 QEMU test found the case this closes: OpenSSH's
  2 MiB window let downloads outrun QEMU's network until the
  connection was dropped for "not reading"; `SMOL_SLOW_SEND` in
  `tools/daemon_host.c` reproduces a slow network on the host and
  `tools/test_sftp.sh` checks it.
- **Tested against the real clients and fuzzed.** `tools/test_sftp.sh`
  runs OpenSSH 9.6 sftp / scp / scp -O against the host build (ASan +
  UBSan): 64 checks including 5 MB transfers by SHA-256, resume,
  recursive copies, wildcards, and 15 attempts to reach `C:\system`
  or climb out. `tools/fuzz_xfer.c` feeds `sftp.c` and `scp.c` random
  and mutated requests (paths from a list of tricks, handles from
  earlier replies, random output room): 2 000 000 iterations without a
  report, 99 % line coverage of `sftp.c`, and `C:\system\canary.txt`
  never read, listed or changed. `tools/fuzz_sshd.py` still passes.
- **Every file-system entry point takes the lock — including "how much
  space is free".** The full v5.3 regression failed once in the ssh
  suite: sshd could not save its host key because `C:\system\ssh`,
  which it had just made, was gone again, with its clusters unallocated.
  Reproduced about 1 boot in 20 with six VMs at once. Cause:
  `vfs_free_bytes()` / `vfs_total_bytes()` called FAT32 without the VFS
  lock; the first free-space query after boot reads the whole FAT
  through the 128-line sector cache, and a task that was halfway through
  a read-modify-write of a cached sector (the ATA driver yields while it
  polls) then wrote a different sector's contents back. The query comes
  from every new program (libsmol's `fs_uses_disk()` asks for the disk
  size), so a service starting while the Terminal saved
  `services.cfg` could hit it. Both functions now lock; 42 boots of
  the reproduction then passed. Rule: nothing outside `vfs.c` touches
  `fat_*`, and nothing in `vfs.c` calls `fat_*` without `vlock()`.


## v5.4 — user accounts, and a security check of the whole system

**Accounts are enforced by the kernel, in one place.** Every task carries a
user id (`task.c`: 0 = SYSTEM, 1 = nobody, 1000+ = accounts). `vfs.c` asks
`acc.c` about every path operation (open for read / write / create /
truncate, stat, readdir, mkdir, unlink, rmdir, rename) for
`cred_current()`, inside the VFS lock, before touching FAT32, so no
program and no kernel app can go around it. `acc.c` is pure code (no
kernel calls): `tools/test_access.c` checks 931 fixed cases and 4 000 000
random ones against an independent reference implementation of the rules.
The rules are path-based (FAT has no owners or ACLs): SYSTEM may do
anything; Administrators everything except reading the account list,
`setup.cfg`, the SMB password file and the private keys, and removing a
home folder by hand; Standard users change only their home and
`C:\Users\Public` (`C:\www` too if "www editors" is on) and never see
another home or `C:\system`. Names are checked for canonical form first
(no `.`/`..`, no trailing dots or spaces, no wildcard or device
characters), so no second spelling of a protected path exists; the FAT
driver does not match 8.3 aliases when a long name exists.

- **The account list survives crashes.** `C:\system\users.cfg` ends with
  a CRC-32 line and is written as `users.new`, then renamed, with the
  previous copy kept as `users.bak`; a file cut short by a crash reads as
  damaged, not as a shorter list, and the next copy is used. If no copy
  can be read, nobody can log on (rather than falling back to a
  password-less account). `tools/test_users.c` fuzzes the parser against
  a reference parser written from the format description (959 table
  checks, 3 000 000 mutated files, 4 planted parser bugs all caught).
- **Kernel code that needs system files for a user** (writing the log,
  reading a user's `authorized_keys` for sshd) elevates with
  `cred_enter_system()` / `cred_leave()`; these call sites act on fixed
  paths, never on names a user chose.
- **Network services run as SYSTEM and switch per connection.** sshd,
  sftp/scp and smbd call `plat_become(uid)` (`SYS_SETUSER`, SYSTEM only)
  around everything they do for a logged-on account, so the kernel's
  rules apply to them exactly as to a local program. Passwords are
  checked by the kernel (`SYS_AUTH`, SYSTEM only: an ordinary program
  cannot guess passwords at PBKDF2 speed); file sharing gets per-account
  NT hashes through `SYS_SHAREHASH` (SYSTEM only).
- **Log Off** ends the user's programs (`proc_kill_user`), closes every
  window, and sets the window manager task back to "nobody" before the
  Welcome screen returns.

**The audit (v5.4).** The whole system was read again for security
problems. Found and fixed, each with a test that fails without the fix:

- `SYS_BIND` checked "a port below 1024 needs an Administrator" before
  cutting the number to 16 bits: port 65616 became port 80 for anyone.
- `vfs_lseek` accepted any positive offset. On the RAM disk (CD boot) a
  write there made `rfs_write`'s buffer doubling wrap to 0 and loop
  forever with the file system locked: every program could stop the
  computer. Offsets now end at 4 GiB - 1 (FAT32's limit) and the RAM disk
  checks its 16 MiB limit before growing.
- Window back-buffers mapped into a program were cleared only up to the
  window's pixels: up to 4 KiB of whatever the frames held before (another
  program's data) was readable. `pmm_alloc_contig_user` zeroes now.
- The scp wildcard matcher and smbd's search-pattern matcher backtracked
  exponentially: `*a*a*a*a*...b` against a long file name froze the
  whole server (one process serves everyone) for one authenticated user.
  Both are linear now; a differential test against the old matchers over
  1 000 000 cases shows no difference in results.
- Resource exhaustion: a process had 32 handles, the system 64 open files
  and 32 sockets; one sftp session could hold 32 files and one SMB
  connection 64, so one user could take every handle of the server
  process and with it new logins. Now 128 / 256 / 64, sftp allows 12
  open files per connection, smbd 16 per connection and 48 in all
  (`STATUS_TOO_MANY_OPENED_FILES`), and an address keeps at most 3
  connections that have not logged in yet (a newer one replaces its
  oldest), so one computer cannot hold every slot for the login time.
- TCP: a SYN flood could fill the whole connection table with half-open
  connections (32 slots, 10 s each). Half-open connections are now
  limited (16 per listener, 32 in all, table 64); at the limit one older
  than a second makes room, otherwise the SYN is dropped and resent by
  the client. A reset in the receive window ended the connection
  wherever it pointed; now only one at exactly the next expected
  sequence number does (RFC 5961), the rest draw a challenge ACK.
- The browser's "Always trust" added the server's certificate to the
  system's trust anchors: a self-signed certificate that says it is a
  CA then vouched for every web site, for every user. It is now a pin
  (SHA-256 of that certificate, for that host name) in the user's own
  `C:\Users\<name>\.browser`. Certificates saved by v5.2 / v5.3 into
  `C:\system\certs` stay authorities until deleted.
- FAT32: a folder whose cluster chain loops back with no end marker (a
  damaged or crafted disk) made every scan of that folder endless.
  Folders now stop at 65 536 entries (FAT's own limit), and listing a
  folder carries on from the previous entry instead of rescanning from
  the start (listings were quadratic). `tools/fuzz_fat32.c` builds a
  volume with the driver itself, damages it (boot sector, FAT, folder
  entries, loops, joined chains, extreme sizes) and walks it under
  ASan/UBSan with a watchdog.
- `vfs_normalize` kept a 16 KiB array on the 32 KiB kernel stack; it
  works on slices of the path now (3 000 000 paths, same results).
- Kernel tasks got their user id after they became runnable; now before.
- The rest of the system was checked and found sound: every syscall that
  takes a pointer validates the whole range before use (lengths are
  capped before any 32-bit cast), the ELF loader range-checks segments
  and catches wrapped addresses, the random number generator is a
  ChaCha20 design seeded from hardware and interrupt timing, and the
  IPv4/ICMP/UDP/DHCP/DNS/TCP parsers (still fuzzed by
  `tools/fuzz_netproto.c`, now with deterministic SYN-flood and reset
  checks) validate lengths and checksums.

**The web server serves many visitors at once.** The kernel web server
handled one connection at a time; a visitor who connected and sent
nothing stalled every other visitor for 5 seconds per connection. It is a
set of per-connection state machines in one task now (16 slots, reading
the request head, then sending the head, a generated page or the file in
8 KiB pieces), woken by `tcp_watch()` + `task_nap_ms()` when any of its
connections has news, with HTTP/1.1 keep-alive; when every slot is busy
and someone new is waiting, the connection that waited longest for a
request is closed. Content types come from one table shared with
`httpsd` (`include/smolos/mime.h`); `.mjs` was `application/octet-stream`
before, which browsers refuse for module scripts. The QEMU suite
`webpages` loads a test site in headless Chromium through both servers
(84 checks: types, UTF-8, style sheets and `@import`, classic, large and
module scripts, `fetch()`, storage, images, links, phone width, a silent
and a slow client, 12 parallel downloads).

**Known limits.** No disk quotas; files have no owners (rules are by
path); an Administrator can do anything a program can except read the
password and key files; the TCP window is 8 KiB, so one connection moves
about 1 MB/s under QEMU's user network.

## v5.5 — the Server Edition

**One code base, started two ways.** `SERVER=1` builds the desktop
edition's kernel and programs with `-DSERVER_BUILD`: the same programs,
services, permission rules and file system. What differs is the start:
the VM screen shows a status page (`srv_console.c`) instead of the
desktop, the web admin is on by default, and the serial console, the
guest agent and the grow of C: are compiled in. The Pi-hole edition is
built from the same shared files; every change to them is guarded so
that its kernel stays byte-identical (572,713 bytes before and after).

**The web admin follows the v5.1 rules for services that accept
logins.** It runs as SYSTEM and does everything for a signed-in person
as their account (`plat_become`), so File Station, the Terminal and
every setting obey the kernel's rules exactly as a local program does;
passwords are checked by the kernel (`SYS_AUTH`). The first visitor
sets the server up: the wizard creates the first Administrator through
the kernel (`SMOL_ACCT_SETUP`, SYSTEM only), which does that only while
no account exists, not when the account list is damaged; so the wizard
can never run again. After that HTTP only redirects to HTTPS, and only
Administrators can sign in. A session is a random token in an
`HttpOnly; Secure; SameSite=Strict` cookie tied to the visitor's
address (a cookie sent from another address is refused, not honoured and
not destroyed); every change carries a CSRF token; Origin and Host are
checked (DNS rebinding); failed sign-ins cost a pause per address.
`tools/test_webadmin.sh` builds the real daemon for the host under
ASan/UBSan (the platform layer is `tools/daemon_host.c`) and
`tools/test_webadmin.py` drives it over HTTP and HTTPS: setup, sign-in,
sessions, CSRF, host names, every API, File Station, the update upload,
and a fuzzer of the HTTP parser and the API (149 checks, 3000 fuzz
requests, no sanitizer report). `tools/server_ui_check.js` runs the
whole journey in headless Chromium against the real server in QEMU.

**Nothing may sleep before the scheduler runs, and a shared interrupt
line must be acknowledged by every device on it.** The guest agent's
virtio-serial card first told the device it was ready from
`qga_init()`, which waits between steps: before `sched_start()` that
wait never ended. It is done by the agent's task now. The card also
shares IRQ 11 with the network card; its interrupt was never cleared,
so the line stayed raised and the boot stopped in an interrupt storm.
`irq.c` reads the card's ISR register (which clears it) on that line,
and the agent asks for no interrupts (it polls).

**The guest agent does less than QEMU's.** It answers a fixed list of
commands (sync, ping, info, OS, host name, interfaces, time, time zone,
file systems, vCPUs, users, fsfreeze, fstrim, shutdown); `guest-exec`,
the `guest-file-*` family and `guest-set-user-password` answer
`CommandNotFound`, so the hypervisor's agent channel cannot run
programs, read or write files or change passwords in the running
system. A freeze takes the file system's lock (the operation in
progress finishes, no other starts), so the snapshot sees C: between
two operations; the sector cache writes through, so nothing waits in
memory. A freeze without a thaw ends after 60 s, and the shutdown path
thaws first. Broken JSON, overlong lines and bursts are tested
(`tools/test_vm.py`, 33 checks with the agent and 1 with it switched off, on
both editions).

**The serial console is a login on the machine's first port.** Only
Administrators with a password get in (as over the network). A wrong
password costs 2 s, five in a row 30 s; 15 idle minutes, `exit` or
Ctrl-D sign out; a half-typed sign-in is dropped after a minute. The
kernel log stays off the port from the prompt on, so it cannot mix with
a password being typed (it is still in memory: `log`, Log Center). The
line history is wiped at sign-out: it used to survive, and the next
Administrator could press Up and read the previous one's commands.
Switching the console off in the web admin ends a session within a
second.

**An update is checked completely before anything is written.**
`update_fmt.c` is pure code, built both into the kernel and on the host:
the header's own SHA-256, the payload's SHA-256, every size against the
disk layout (stage2 32 KiB, kernel 574 KiB, app pack 2 MiB), the
edition, the boot signature, the kernel header and CRC-32 that stage2
checks, and the app pack's header, bounds and CRC-32s that the boot
checks. `tools/test_update.c` takes the real update file of each
edition: it must pass for its own edition and be refused for the other;
every truncation, one byte more, and a flipped byte (every header byte,
samples across the payload) are refused; then header fields and payload
bytes are changed with both SHA-256s recomputed, as someone making a
file by hand could, so the checks behind the hashes are reached (8,388
and 5,940 checks, ASan/UBSan, each file in a malloc of its exact size).
Writing goes
stage2, kernel, pack (each read back), and the MBR's boot code last;
the partition table and C: are never touched. The boot area is still
written in place, so a power cut during those seconds can leave a disk
that does not start: the web admin says to take a snapshot first.
Update files are not signed.

**Growing C: must survive a power cut at any moment.** FAT32 cannot be
stretched, so `vfs_grow.c` copies every folder and file into an archive
beyond the current C:, checks it (SHA-256, read back), formats C: over
the whole disk, updates the partition table and copies everything back,
comparing it. A header in the disk's last sector says where the
archive is and how far the grow got; it is read before the file system
is mounted, so a start after a cut finishes the job (test case `cut`
kills QEMU in the middle). The header is trusted only when C: ends
before that sector: on a disk made by Setup, C: reaches the last
sector, and a user able to fill the disk could otherwise have planted
a header and an archive of their own and had the next start replace C:
with it (test case `forged`). A set-up server grows only when an
Administrator asks (Storage Manager or `disk grow`), at the next start,
before any service runs. `tools/test_grow.py` checks a new server, a
second start, a set-up server not asked and asked, the free count (see
below), the forged header, the web page and the cut (38 checks: every
folder and file comes back with its size, contents and time).

**Free space is remembered only when it can be trusted.** Counting free
clusters reads the whole FAT with the file system locked: about a
minute at every start on a 128 GiB C: without KVM. The FSInfo sector's
count is now used, but only when FAT[1]'s clean bit is set and a
SmolOS mark (`SMOLFREE`) is present. The mark is cleared at every mount
and written back only by a v5.5 clean shutdown, so a crash, an older
kernel or `tools/fat32.py` (which sets the count to "unknown" when it
writes) all lead to a count as before, never to a stale number
(`tools/test_grow.py`, case `count`: unknown after the image tools,
unmarked while running, right after a clean shutdown, not trusted after
a power cut, right again after the next clean one).

**Fixes to code that shipped before (both editions).**

- `ksnprintf` (since v1.2): once the buffer was full, `EMIT(*fmt++)`
  no longer evaluated its argument, so the format pointer stopped and
  the loop spun for billions of rounds. A long unknown command froze
  that shell and, through the shell lock, every other one.
  `tools/test_printf.c` runs the real function at every buffer size
  and shows the old one hanging.
- A dead task's slot goes back to the scheduler at its next pass and
  the next spawn may take it. A service restart (kill, then spawn)
  could hand the new program the old one's slot; the old process then
  looked alive for ever (never reaped, its listening socket never
  closed) and the new program retried `listen()` endlessly. Processes
  now remember their task's id. On the Server edition nothing reaped
  ended programs at all (the desktop's window manager did it); the
  status screen's task reaps now, and a restart reaps the old program
  before starting the new one. Found as a hang of the `https` suite in
  one full regression run under load.
- Setup's disk probe took only 0 from `ata_read_sectors()` as success,
  which returns the number of sectors read: Setup never saw an
  installed system (v5.4's CD neither). With the CD left in, the
  installed system did not start after the 10 s countdown, Repair was
  refused, and a new installation over a C: with files did not ask
  for F before formatting it. `tools/test_upgrade.py` repairs a v5.4
  disk with the new CD and checks the guard; `tools/test_vm.py` starts
  an installed server with its CD left in. (Every other caller tests
  `< 0`.) The Pi-hole edition is frozen (the owner's decision) and keeps
  the old test. The status bar of Setup's "already installed" screen
  was 68 columns wide on a 64-column screen; it is shorter now.

**The owner's security check (v5.5).** The new network-facing code was
read again for security problems: the web admin (request parsing,
sessions, CSRF and Origin checks, sign-in pauses, File Station and
uploads, settings import, the web terminal, updates), its pages (text
only ever reaches the page as text; the Content-Security-Policy allows
only the page's own scripts) and the kernel's additions. The HTTP fuzzer
ran 30 000 requests (ASan/UBSan, no report). Found and fixed:

- `mdns.c` answered questions from any address, took answers from any
  address (a host on another network could force a rename), and sent
  unicast answers without a rate limit (spoofed questions made it send
  packets at someone else). RFC 6762 §11 says to ignore what is not
  from this link: only our subnet and 169.254/16 count now, and unicast
  answers are limited to 5 a second. `tools/fuzz_mdns.c` compiles the
  real responder on the host and sends it 2 000 000 random and mutated
  packets (every one in a malloc of its exact size) and 77 checks of
  what it answers and how it handles conflicts (3 of them failed before
  this fix).
- One forged answer renamed the server (`smolos.local` is the address its
  screen gives for the setup). Conflicts now follow RFC 6762 §8-9: an
  answer for our name while we use it only makes us probe the name
  again, and only an answer to that probe gives it up ("-2"); two
  computers probing at once compare the addresses they propose (the
  later one wins, as in other responders; before, the lower source
  address won); after 15 conflicts in 10 seconds probes are 5 seconds
  apart. UDP port 5353 is the kernel's (a program holding it while
  `.local` answers were off kept them off), and not getting the port is
  logged. (A computer on the LAN that answers our probes can still take
  a name: mDNS has no authentication.)
- A server without an IDE disk (SCSI, VirtIO or SATA disks, a q35
  machine) looked healthy while C: was in memory. The VM screen and the
  web admin say so now (`tools/test_vm.py`, `nodisk_boot`).
- Text someone typed could make kernel log lines of its own: a line
  break in a sign-in name (SSH, the web admin), in a web server request
  path (`%0A`) or in a file path in an `[acc] access denied` line forged
  events such as `[auth] ... accepted` in the Log Center. Every `%s` of
  `kprintf` now shows control characters as `?`, and so does a
  program's output (`SYS_WRITE`); a line another writer began is ended
  before the next writer's text; a program an account started has
  `[app <name>]` in front of each of its lines; and a line longer than
  1000 bytes goes on in a new one (before, a line longer than the
  reader's 32 KiB buffer stalled the Log Center until 64 KiB more had
  been written, which pushed out everything logged in between). The ring
  is `klog.c` now; `tools/test_klog.c` compiles it on the host (21
  checks, ASan/UBSan), `tools/test_webadmin.py` and `tools/test_vm.py`
  sign in with a line break in the name.
- The guest agent: a second `guest-fsfreeze-freeze` asked for the disk's
  sizes, whose lock the first freeze held. The agent hung, and with it
  the 60 s thaw, so C: stayed frozen until the power went off (a backup
  retrying after a lost thaw would do it). It is refused now, as qemu-ga
  refuses it, and the thaw's test-and-clear is atomic (the agent's thaw
  and the shutdown's could both unlock).
- The time client (older than v5.5) took any UDP packet to its port as
  the time: anyone on the network could set the clock. It now takes only
  an answer from the server it asked (address and port) that carries
  the random transmit time it sent (RFC 4330 §5), and not stratum 0.
  The `net` suite's time server sends two forged answers first.
- A copy in the Terminal held the shell lock until it was done: a
  Standard user copying a big file over SSH held up the web admin's
  buttons and settings, the serial console, the desktop's Terminal and
  even the `kill` that could stop it. The copy itself runs without the
  lock now (its buffer is its own), and counts in 64 bits (a copy over
  2 GiB overflowed an `int`).
- The web admin: the sign-in cookie's name carries a random tag made at
  each start, and every value of it in a request is tried (a page on
  another port of the same host, whose cookies browsers do not keep
  apart, could set one with a longer path that the browser sends first:
  the Administrator looked signed out; and two servers reached through
  one address, as port forwards on 127.0.0.1, signed each other out).
  The Cookie line is read whole (it was cut at 511 bytes). The Origin
  check compares the port too. The web Terminal wipes the window only for
  `cls` and `clear`: a file shown with `type` that held a "clear screen"
  escape wiped it, and escape codes are dropped now. User & Group's
  Delete read its "Also delete its folder" box after the dialog had
  closed, so the folder always stayed (`tools/server_ui_check.js` checks
  both).

**Known limits.** Update files are not signed (the SHA-256 finds damage,
not the author). One disk and one volume: extra virtual disks are not
used. IDE only, 28-bit addresses: C: up to 128 GiB. A grow carries up to
256 MiB of files and does not keep the hidden and read-only attributes.
Tested under QEMU with the devices `versions/server-v5.5/proxmox.md` sets up
(i440fx, an IDE disk, a VirtIO network card, the guest agent's
virtio-serial), not on a Proxmox host; the web admin is tested in
Chromium only. SSH serves one command at a time in one process: a long
command from one user delays the other SSH sessions.

## v5.6 — more than one core (Server Edition)

server-v5.6 runs on up to 8 cores (docs/SERVER_V56_PLAN.md). The rules
below are what keeps that correct; read them before touching the
scheduler, an interrupt path or anything a core other than core 0 runs.

**Which code runs where.** The kernel runs on core 0 only: files, the
disk, the network, processes, the window manager, every system call.
Its `irq_save_cli()` sections are
correct only because of that: they keep out the interrupts of the one
core that runs that code, not other cores. The other cores run their
idle task and programs in user mode (Phase 3). A program that needs the
kernel moves to core 0 for it and back ("the hop", `task_hop`): `isr.c`
does it for every system call (`int 0x80`) and for a program's fault
(after reading CR2, which belongs to the core). The call's frame is on
the task's own kernel stack, which moves with the task. Code that runs
for a program on core 0 must not assume the program's core: it has none
while the call runs.
What may run on any core: the scheduler (`task.c`: pick, switch, hop,
sleep, block, wake, kill, exit), the interrupt entry and exit paths, the
inter-core interrupts (`srv_smp.c`: `smp_ipi`, `smp_kick`), `kprintf`
and the kernel log, spinlocks and atomics, `panic`, and (Phase 4) the
kernel heap (`kmalloc`, `kfree` and the rest of `kheap.c`), the page
allocator (`pmm_*` in `mem.c`) and the random numbers (`rand_*`), each
under a lock of its own; their set-up at boot (`pmm_consume_e820`,
`kheap_init`, `rand_init`) runs on core 0 before the other cores start.
Code that is not on this list and is called on another core is a bug
even when it seems to work.

**Locks.** `spinlock.h`: ticket locks (waiters are served in turn), taken
with `spin_lock_irqsave` (interrupts off on this core while held: an
interrupt handler on the same core may want the same lock). Taking a
lock twice on one core, or releasing one the core does not hold,
panics; one held more than 5 s is reported on the serial port. The
locks are `g_sched` (task.c), `kheap` (kheap.c), `pmm` (mem.c), `rand`
(rand.c), `ioapic` (srv_ioapic.c) and `klog` (klog.c); Phase 6 adds the
leaves `bcache`, `commit` and `swap` (below). The order, outer
first: `g_sched` → `kheap` → `pmm` → `rand` → `ioapic` → `klog`. A core that holds one may
take only locks that come after it. The nestings that really happen:
`g_sched` → `pmm` (`pick_next` gives a dead task's stack back),
`g_sched` → `klog` (the stack canary report in `switch_to`),
`kheap` → `pmm` (a new arena, a large block) and `kheap` → `klog` (its
fault reports). `pmm` and `rand` take nothing inside them, and nothing
takes memory from the kernel heap while it holds `g_sched`, `rand` or
`klog`. Nothing that can switch tasks (`task_hop`, sleeping, blocking,
yielding, waiting for the network) may run with a spinlock held, except
`g_sched` across a switch (below). Code under a spinlock must not fault
either: ending the task would leave the lock held (the next taker on
that core panics with "taken twice on the same core", naming where it
was taken; a taker on another core waits and reports it after 5 s).
Each core counts the spinlocks it holds (`spin_held_here()`; only the
core itself changes its count, with interrupts off). The count stays
right across a switch, because `g_sched` is let go on the core that took
it. It is there for Phase 4's moves to the network's core, which must
not happen with a lock held.
The random numbers: an interrupt adds its timing to its own core's ring
(`rand_add_irq`, no lock: one writer per ring) and counts itself
atomically; `rand_bytes` folds every core's ring into the pool under
`rand`, so two cores never get the same bytes.
The serial port has an owner flag, not a lock (a core waits a while for
another core's line, then writes anyway): a slow or missing UART must
not stop the other cores. Phase 7: a piece of kprintf text goes out with
interrupts off while the port takes each byte at once (`serial_write`,
Server build), so a task switch on the same core cannot put another
task's line inside it (the release run saw "listening on po[swap] off:
... rt 80" and the test waiting for that line timed out). A program's
text (SYS_WRITE, which runs on core 0 like every system call) goes out the
same way (`serial_port_write`): two services' lines were mixed at boot
("listening on port 4[ssh43"). A port that is not ready is waited for
with interrupts on again, as before.

**The scheduler's lock crosses a switch.** `g_sched` is held from the
pick through `task_switch`; the task switched to lets go of it
(`sched_finish` and unlock in `switch_to`'s caller, or `sched_new_task`
in the trampolines of a new task). So no core ever sees a task half
switched, and a task that runs again after `switch_to` returns holds
`g_sched` on the core it now runs on. A task's `cpu` (the core running
it) and `on_cpu` only change under the lock.

**A task can change cores.** `cpu_id()` is read from the task register
and changes when the task moves: never keep it across anything that may
switch (`task_hop`, sleeping, yielding, blocking). `task_current()`
reads the core's slot with interrupts off, so a move cannot fall between
the two reads.

**Ending a task another core runs.** It is not ended in place, whatever
its state says (it may have just marked itself blocked or asleep and not
switched away yet): it is marked (`kill`) and its core gets an interrupt
(`smp_kick`). It ends at that interrupt, where it holds no lock, or when
it switches away first (`sched_finish`), whatever state it left in. A
task that runs nowhere becomes a zombie at once. Stacks are given back on
core 0 only, and only once no core is on the task. Kills come from core 0
(the process layer), and a task running kernel code is on core 0, so a
task ended this way is never in the middle of a kernel call.

**Sleeping cores, and the timers.** An idle task looks for work with
interrupts off and then runs `sti; hlt`: `sti` takes effect after the
next instruction, so an inter-core interrupt that arrives between the
look and the `hlt` ends the `hlt` at once instead of being lost. Core 0
keeps the PIT's tick. Every other core runs its local APIC timer at 100
Hz only while it runs a task other than its idle task (`smp_timer`,
switched in `switch_to`): without it a task that computes without
pausing kept its core until another core sent a wake-up, and a task
woken for that core waited behind it (the first `cpu selftest` at 2
cores found this). A sleeping core has no timer, so it costs its host
nothing. Tasks that sleep (`task_sleep_ms`, `task_nap_ms`) are woken by
core 0's tick; one that slept on another core goes on on core 0, then
back to the core it was on.

**Panic.** The first core to panic reports; it sends the other cores an
NMI, and a core whose NMI finds a panic under way halts. From then on
the kernel log is written without its lock (the panic may have come from
inside it) and lock misuse is not reported again.

**One core.** With one core (or `cores=1` in `C:\system\cpu.cfg`) no
local APIC is switched on and no other core starts; the locks are taken
by nobody else. The machine then works as v5.5 did.

**Programs on the other cores (Phase 3).** A new program gets a home
core other than 0, the one with the fewest programs
(`sched_place_program`, in `proc_spawn_as` before it first runs). A core
with nothing to run takes over a program that waits while its own core
runs another task (work stealing in `pick_next`); when a program becomes
ready for a busy core, an idle core is woken as well, so no core sleeps
while a program waits. Only programs move this way: core 0's tasks never
leave it on their own. A burst of pure computation may run on another
core by moving there and back around it (`pbkdf2_away` in `users.c`, the
password hash; `upd_verify` in `update.c`, an update file's signature
and checksums): only code that touches its own buffers and takes no
kernel lock may run there, and the caller must not be inside an
interrupts-off section (core 0 runs other tasks meanwhile). Nothing else
is offloaded; add to this list when adding one. TLB: a program's page
tables change in its own system calls, which run on core 0 while its
core runs another task (every switch between two address spaces writes
CR3), and when the window manager grows or drops a program's window
buffer (`uwin_release` in `proc.c`), which can happen while the program
runs on another core. Any code that removes or changes a mapping of an
address space another core may be running must call
`smp_tlb_shootdown(pml4)` before the old frames are reused, and must
keep (leak) them if it returns -1 (a core did not answer within about a
second). The shootdown waits for each answer; a core with interrupts off
answers when it turns them on, so never call it while holding g_sched
or another spinlock that core may be spinning on. Phase 6 (step 1):
callers take turns (a task mutex), and each request to a core carries a
number: the core answers with the number it read before it flushed, so
an answer only counts for requests made before that flush (two callers
could take one flush for both before, and a late answer counted for the
next request). A task waits 1000 spins, then lets other tasks run
between looks.

**The direction flag (Phase 6).** Every way into the kernel goes through
`isr_common` (`isr_stubs.asm`: system calls, faults, device and
inter-core interrupts, NMI), which clears the direction flag before any C
code runs; `iretq` gives the interrupted code its own flags back. Kernel
code may therefore use the string instructions: `memcpy`, `memset` and a
forward `memmove` (`string.c`) move 8 bytes at a time with `rep movsq` /
`rep stosq` from 64 bytes on, `page_zero` clears the page allocator's
frames, and GCC emits them for struct copies. Before, a program that set
the flag (`std`) and made a system call had the kernel copy backwards
(`memtest std`: SYS_STATS wrote 232 bytes below the program's buffer).
`string.c` is built with `-fno-tree-loop-distribute-patterns`: the
compiler must not turn its loops into calls to itself. A copy whose two
ranges overlap goes through `memmove`: `memcpy` never did promise the
byte-by-byte result, and 8 bytes at a time it no longer gives it.

**A program's page tables: `mm_lock` (Phase 6).** They change only with
the process's `mm_lock` taken (`proc.c`), a task mutex: in the program's
own calls (brk, its windows), when the window manager grows a window
buffer (`uwin_grow`), when `cpu selftest` moves one of its pages, and
before the reaper destroys the address space. Order: a task holding
`wm_lock` may take `mm_lock`, never the other way round; the shootdown's
turn comes after both. The holder never blocks and never waits for
memory; if it died with the lock all the same (a fault in kernel code),
the next task that wants it takes it over.

**Waiting inside a system call (Phase 6).** A kill ends a program at once
when it is BLOCKED (`kill_safe` in `proc.c`: `task_block_current` is only
used where the task holds no lock). So a wait that may happen while a
kernel lock is held naps (`task_nap_ms`, which a `task_wake` ends early)
or yields; it never blocks. The disk's lock (`ata.c`) works this way: a
task that finds it taken waits in line, napping, and the task that lets
go hands it straight to the first in line and wakes it (a program in a
file call waits there holding the file system's lock). Before, each
waiter looked again every 10 ms, and a task sending command after
command could keep one waiting for seconds.

**The network on its own core (Phase 4).** With 2 or more cores, a
network card and no `net=0` in `C:\system\cpu.cfg`, the network's state
(the card's rings, ARP, DHCP, DNS, UDP, TCP, sockets, mDNS) is touched
only on core N = `g_net_core` (core 1): the net task and the mDNS task
live there (`task_spawn_kernel_on`), and programs' socket system calls
run there (`syscall_core` in `isr.c`: socket, listen, accept, connect,
send, recv, sendto, recvfrom, resolve, netinfo and poll; close, read and
write when the descriptor is a socket; everything else, bind too, on
core 0). Other kernel code reaches the network through its gates
(`net_own.h`): each network function that is called from outside starts
with `NET_GATE`, which on another core moves the calling task to N,
calls the function again there and moves the task back. So:
- never call a gated function with interrupts off or a spinlock held
  (it may move; `net_gate_enter` panics with "network gate with
  interrupts off or a lock held");
- a new network function that other files call gets a gate as its first
  line, or it only reads single words (`net_local_ip`, `net_present`,
  the counters: any core may call those);
- network code that must only run on N says `NET_OWNED()` (`net_poll`,
  `net_proto_rx`, `net_proto_tick`, `tcp_rx`, `tcp_tick`): off N it is
  counted and logged once ("[net] BUG: ... ran on core k"); `cpu` shows
  the count, which must stay 0, and the suites fail on a "[net] BUG" line.
The net task naps (`task_nap_until`) until the card's interrupt or a
packet to this machine wakes it (`net_kick`), 20 ms at most. The kernel's
web server and NTP keep their tasks on core 0 (they read files and set
the clock) and reach the network through the gates; NTP's answers are
taken on N and handed over in `volatile` words. The kill-atomic tails of
socket(), accept() and close() (the fd and its socket in one
interrupts-off section) run on N, where a kill from core 0 lands only
at an interrupt or a switch as before; a call that ends with a kill
pending moves to core 0 first (`proc_call_end`), where processes end. A
fault in kernel code on another core is handled on core 0 as v5.5 did
(the program ends) when that code could have moved (interrupts on, no
spinlock held, not an idle task); otherwise the machine stops. Tasks
sleep where they are (`sleep_ticks`); core 0's tick wakes them and their
core. With 3 or more cores N takes no programs, no work stealing and no
offloaded work; with 2 it shares core 1 with the programs. With one core,
or `net=0`, N is 0 and the gates do nothing: as v5.5.

**The I/O APIC (Phase 4).** With 2 or more cores (and no `ioapic=off` in
`cpu.cfg`) the devices' interrupts go through the I/O APIC
(`srv_ioapic.c`), not the 8259 PIC: the network card's line to N, all
others (the PIT, keyboard, mouse, ACPI power button, guest agent) to
core 0; a line the card shares goes with it. Polarity and trigger come
from the MADT's overrides (on QEMU: the PIT on pin 2, the PCI lines 5,
9, 10 and 11 level-triggered). The switch is made once, at the end of
`smp_init`, with interrupts off: all pins masked, the lines the 8259 had
open programmed and opened, the 8259 fully masked, core 0's LINT0 (the
8259's wire) masked; then the PIT's tick must arrive within 100 ms, or
everything goes back to the 8259 (logged). From then on `pic_unmask` and
`pic_mask` open and close I/O APIC pins, `pic_send_eoi` goes to the local
APIC, and the 8259's spurious-IRQ checks are skipped. An interrupt on a
core other than 0 runs `sched_preempt` after its EOI, so the task it
woke (the net task) runs at once. The I/O APIC's registers are behind a
leaf spinlock (`ioapic`). `cpu` shows the interrupts each core took per
line.

**Core modes and roles (Phase 5).** `srv_cpu.c` decides what each core
does, once, at the end of `smp_init`: modes (kernel: core 0 and the
network's core; shared: the others; reserved: the last `reserve` cores of
`cpu.cfg`, at most running-2, which run only their idle task) and roles
from the plan's table by the usable cores (web admin, HTTPS hosting, SSH,
file sharing, background work, programs). A program's home is chosen once,
at its start (`sched_place_program(name)`: a pin, else its role, else the
programs core). An idle core that takes programs may borrow one waiting
for its busy home core (`t->want`, not `t->home`): the program goes home at
its next system call, so homes do not drift. Phase 7: a program waiting
for any busy core that runs programs (its home, or the core that borrowed
it) may be borrowed (`stealable` looks at `target(t)`); before, a borrowed
program was never offered again, and two borrowed by one core (the second
taken while the first was on core 0 for its pages) shared it for good
while other cores sat idle. A program on its way to core 0 or to the
network's core (a system call there) is never taken. A pinned program
(`pin.NAME=K`, `t->pinned`) is never borrowed. Kernel cores and reserved
cores never borrow and never get programs or offloaded work. A pin changes
at once (`task_rehome`: the running program moves at its next switch or
system call); cores, reserve, net and ioapic change at the next start.
Phase 7: after a page fault (dealt with on core 0) a program goes back to
the core it faulted on, but a pinned one goes to its home (`isr.c`,
`task_pinned`): a pin that came while the program was on core 0 for a
page once left it on the old core for good (not borrowable, and its
faults kept sending it back there).
`cpu.cfg` is read leniently (a bad line is left out: the file cannot stop
a start) and written only by `cpu set` and its short forms, all or
nothing, with defaults left out. Only Administrators change it.

**Memory (Phase 6).** `srv_mm.c`, `srv_swap.c`, `srv_bcache.c`:
- *Where it runs.* A program's page tables change only on core 0 with
  its `mm_lock` (a task mutex; `mm_lock` panics off core 0): its faults
  (`isr.c` moves the fault to core 0, turns interrupts on and calls
  `mm_user_fault`), brk and `SYS_MDISCARD`, the slow part of its pointer
  checks (a call on the network's core moves to core 0 for it and back),
  the pager (with `mm_trylock` only), the selftest and the reaper. The
  holder never waits for memory while it holds it (a fault that finds no
  memory lets go, wakes the pager and sleeps 100 ms, up to 10 s).
- *Pointers.* A system call uses a program's buffer only after
  `uok_in` / `uok_out` / `ustr_ok` (syscall.c) made every page of it
  present (a page on first use, or one back from swap), checked it
  writable for out, and pinned it (the PIN bit, set with a
  compare-and-swap) before any lock is taken; `proc_call_end` unpins
  them. The pager takes a page away only with a compare-and-swap that
  expects no PIN bit, so a pin and an eviction cannot both win. A
  kernel fault on a program's address is a missing check: it logs
  "[mm] BUG" (the suites fail on it) and ends the program.
- *Shootdown before reuse.* A frame taken from a program that may run on
  another core is reused only after `smp_tlb_shootdown` returned 0 (the
  pager; on -1 the page stays). The program's own calls (brk,
  `SYS_MDISCARD`) run while its task is on core 0, and its core loaded
  another CR3 when it left: `invlpg` on core 0 is enough there.
- *Locks.* `bcache` (the disk cache), `commit` (the promises) and `swap`
  (the slot maps) are leaf spinlocks: nothing is called under them but
  `memcpy`; frames are given back after they are let go. The page
  allocator takes memory back from the cache (`bcache_shrink`) before it
  takes `pmm`, never inside it; the cache allocates its descriptors
  before it takes `bcache`. So: `kheap` → `bcache` (shrink, from a large
  block) and `bcache` never takes anything. The pager holds a program's
  `mm_lock` across its disk writes and takes the ATA lock; it never takes
  `vlock` or waits for memory.
- *What never goes to swap.* Kernel memory (the heap, page tables, task
  stacks), the app pack's shared pages (they are read-only kernel frames,
  never freed), window buffers (shared), pinned pages, and the disk cache
  (it is dropped instead).
- *The disk cache is write-through.* The disk gets every write it would
  get without the cache, in the same order, each flushed; the cache is
  updated after the disk said yes. A write that does not come through it
  (setup, update, grow, swap: `ata_write_sectors`) makes it forget those
  sectors before and after, and a read that began before such a write
  does not put what it read into the cache (the generation number). So
  giving the cache back is only forgetting, and a power cut loses nothing.
- *A flush waits for the write before it.* `ata_write_locked` sends FLUSH
  CACHE only once the disk is idle after the last block: a disk ignores a
  command while it is busy, and before Phase 6 QEMU's IDE disk dropped
  most flushes that way. Uploads got slower for that (0.24 MB/s before,
  0.12 MB/s at one core, measured the same hour: Phase 7), but a write the
  file system saw finish is on the disk.
- *The swap file.* `C:\system\swapfile` is open to nobody (vfs.c refuses
  open, delete and rename even to SYSTEM): its clusters were never
  cleared. Swap writes are not flushed (nothing there must outlive a power
  cut: the next start makes a new key and uses the file again). Each page
  is sealed with ChaCha20-Poly1305 (OpenSSH's code), the nonce is its slot
  and that slot's write count (a slot whose count would wrap is retired);
  a page that comes back changed ends its program.
- *Commit.* Memory is promised at spawn and brk (`mm_commit`) against
  memory, the cache, what programs hold and swap, less the kernel's
  reserve; a refusal is an error the program sees (malloc returns NULL),
  never a later crash.

**Starting a core.** A core that answers late races core 0 giving up on
it: both sides settle it with one compare-and-swap (`g_up`), so a core
never runs on stacks given back, or is held in INIT while it holds a
lock.

**Tests.** `cpu selftest` (Administrators): kernel tasks move between
the cores thousands of times in random order and check where they land,
sleep, block on one core and are woken from core 0, one is ended from
core 0 while it spins on another core, 20 are ended while they run with
interrupts off and then block (the kill must not be lost), every core
writes to the log, and a task on each core takes and gives back heap
blocks (8 KiB ones too), frames and random numbers at the same time
(Phase 4: blocks intact, no lock left held, no two random numbers
alike, the heap's walk clean). Phase 6: a program (`memtest tlb`) reads
a page of its own over and over on another core while core 0 moves that
page to a new frame 1000 times, filling each old frame with poison after
the shootdown: the program must never read poison (a build without the
shootdown, `make ... KDEFS=-DSMP_TEST_NO_SHOOTDOWN`, fails this, as it
should). The `smp` suite runs it at 1, 2, 4, 8 and 12 cores.
`tools/test_spinlock.c` and `tools/test_klog_mt.c` run the lock and the
log with real threads under ThreadSanitizer; `tools/test_kheap_mt.c` and
`tools/test_rand_mt.c` do the same for the kernel heap (8 KiB blocks
through a page allocator with its own lock) and the random numbers.
Each of these two is also built without its lock (`-DNO_LOCK`), where
ThreadSanitizer must report the race: that shows the clean run means
something. `tools/test_string.c` checks `string.c` on the host (every
size to 9000 at every alignment, overlapping `memmove`).

## After v5.6 — the app pack's programs compressed (Server Edition)

The Server Edition's app pack holds its programs LZ4-compressed
(`tools/mkpak.py --lz4`); `pak_share` unpacks them at boot with
`srv_lz4.c`. The pack keeps its place on the disk (LBA 2048 to 6143),
its header and the rules `update_fmt.c` checks: only the entries' unused
`pad` field is new (a program's unpacked size). So a server-v5.6 checks
and installs the new pack with a normal update file, as before.

- *The unpacker trusts nothing in a block.* Every length is checked
  against what is left of the block and of the room before a byte is
  copied; a match may copy only from what was already written; a block
  must end right after a sequence's literals. A block that breaks a rule
  is refused, never used in part.
- *A program runs only as the build made it.* The CRC-32 of each entry is
  over its bytes as stored and is checked when the pack is loaded, as
  before, so a damaged disk is found before anything is unpacked. The
  pack also keeps a CRC-32 of each program as it was before compression:
  the unpacked program must have exactly its size and that CRC-32, or it
  is left out (the log says it is corrupt) and the other programs still
  run. `mem verify` checks the unpacked copies against the same CRC-32s.
- *Memory.* The shared pages hold the unpacked programs, as before
  (2 152 KiB); the pack read from the disk is smaller (1 174 KiB instead
  of 2 021 KiB) and is freed once unpacked, except on a CD boot, where
  Setup writes it to the disk as it was read. With no run of pages that
  long free, each program is unpacked into heap memory of its own (not
  shared): before, it would have been used straight from the pack.

`tools/test_lz4.c` runs the unpacker on the host under ASan and UBSan:
every program of a real pack and `kernel.bin` (both made by
`scripts/lz4k.py`), blocks written sequence by sequence, 432 416 ways of
cutting the real programs short and 11 700 random damages to them, and
30 000 blocks of random bytes (501 342 checks). Each input and output
sits in a buffer of exactly its size, so a read or write one byte past
either is reported. Changing any one of the unpacker's checks makes the
test fail (8 such changes tried, 8 caught). `tools/test_srv_upgrade.py`
(the `srvupgrade` suite) updates server-v5.6's own image to this build
through its web admin and checks the new build: its programs, services,
`mem verify`, memory and files. The `srvboot` suite starts a copy of the
image with two programs damaged in its pack (the CRC-32s over the stored
bytes made to match): both are left out, the others run; and one whose
pack stores every other program as it is: both kinds run. A kernel built
with `KDEFS=-DPAK_TEST_NO_RUN` takes the path with no run of pages free.

## v5.7 — disks, exFAT, the write cache and Intel VT-x (Server Edition)

The owner asked for the Server Edition to start from SATA, take more
disks, keep a write cache in RAM, use exFAT, and run VM Station on Intel
processors too. The rules below keep that correct; `docs/STORAGE.md` and
`docs/VM_STATION.md` say how it is used.

**The disks** (`srv_bdev.c`). Every disk and CD drive the drivers find
(`ata.c`: the IDE primary master; `srv_ahci.c`: SATA ports) is in one
table. The system disk is the one whose sector 0 matches the copy the
BIOS loaded to 0x7C00; on a CD boot it is the first hard disk until Setup
installs onto one. Shared code that means "the disk" calls `sysdisk_*`
(macros in `kernel.h`): the block layer in the Server build, `ata.c`'s
own calls in the frozen editions, which build as before. A write that
does not come through the disk cache makes the cache forget those
sectors (the block layer does it), as `ata.c` did in v5.6.
*AHCI* is kept as simple as `ata.c`: one command at a time on a port,
through a 64 KiB DMA buffer of its own in the low zone, the answer polled
with yields; a port that errs or times out is stopped, cleared and
started again, and the command fails. The adapter
is reset before use, so nothing points into the BIOS's memory.

**Volumes** (`srv_vol.c`). C: is the first partition of the system disk;
every other disk's FAT32 or exFAT volume is mounted at
`C:\Volumes\<label>`. The volume layer runs only under `vfs.c`'s lock
(`vfs.c` calls it, as it calls `fat32.c`); nothing else calls `fat_*` or
`exfat_*`. `acc.c` treats `C:\Volumes` and `C:\Volumes\<name>` as
structure (only SYSTEM makes or removes them) and what is on a volume
like C:'s top level (everyone reads, Administrators write). A volume with
open files cannot be ejected. Moving between volumes is a copy and a
delete, never a rename.

**exFAT** (`srv_exfat.c`, from Microsoft's 2019 specification). The rules
that make a power cut harmless:
- the first change after a mount sets VolumeDirty and reaches the disk
  before anything else is written; a clean put-away (shutdown, restart,
  eject) clears it. A volume found dirty is checked and repaired
  (`exfat_check`) before it is used;
- where the order of writes matters, the driver waits for the disk in
  between: a new folder cluster is zeroed before a folder points at it,
  a FAT chain is whole before an entry names it, a renamed file's new
  entry is on the disk before its old one goes;
- a freed cluster is not given out again until everything written before
  it is on the medium, so a file can never point at another file's new
  data;
- a preallocated file (a VM's disk, the swap file) has all its bytes
  valid (ValidDataLength = size): its sectors are written directly, and
  the file system must show what was written there.
The driver is pure C over callbacks and builds on the host:
`tools/test_exfat.c` (ASan, UBSan) runs random operations against a model,
cuts the power at random writes, damages volumes, and has `fsck.exfat`
check what it made. `exfat_check` repairs until a second check finds
nothing: the host test requires that.

**The write cache** (`srv_bcache.c`). Writes to exFAT volumes (kinds
`BC_DATA`, `BC_META`) go into the cache only, marked dirty. The flush task
(core 0, every second) writes them when the oldest has waited 5 s or
16 MiB wait; a writer that finds more than 32 MiB (a quarter of the cache
at most) waiting flushes itself. A round writes the files' data, flushes
the disk, then the file system's own records, and flushes again. Only
then does the volume layer hear that everything is on the disk
(`vol_synced`), and exFAT may give out the clusters freed before. A dirty
block is never given back for memory, and the dirty total is bounded, so
the cache can always shrink. Everything is written before a shutdown or
restart (`vfs_quiesce`, `vfs_sync`), a backup's freeze (`vfs_freeze`), an
eject, and before a file's sectors are used directly (a VM's disk, the
swap file: `forget_runs`). FAT32 volumes and C: on FAT32 write through,
as in v5.6: FAT32 has no dirty mark to find a cut short write with.
`cache write off` makes every write go through (it flushes first).

**C: to exFAT** (`vfs_grow.c`). "Convert C: to exFAT" is Expand C: with a
different file system: at the next start every file is copied to an
archive at the end of the disk and read back, C: is formatted, and the
files are copied back and compared. The archive's header says which file
system to make (its version word: `1 | fs << 8`); `C:\system\convert-c`
asks for it. A power cut at any point is finished at the next start from
the archive; `tools/test_grow.py` cuts the power while C: is being
formatted (the archive holds the only copy then), for both.

**Intel VT-x** (`srv_vmx.c`). The same small PC as on AMD-V: every port
and MSR traps except the ones the VMCS's MSR areas switch (STAR, LSTAR,
CSTAR, SFMASK, KERNEL_GS_BASE), and a guest sees only its own memory
through extended page tables made by the same code as AMD's nested
pages. VMXON runs on a VM's core only while the VM runs there; the VMCS
is written on that core (core 0, where a VM is prepared, has no VMXON).
The kernel's GDT and IDT limits are loaded again after every exit (VMX
leaves them at 0xFFFF). An NMI during the guest exits to the host and goes
to the kernel's own handler (`int $2`): the cores stop at a panic that
way. The CR0/CR4 bits VMX fixes are hidden behind read shadows; a guest
that turns paging off is stopped, as on AMD. The processor must have EPT
with 2 MiB pages and INVEPT (`vm probe` says what is missing); VPID is
used when it is there.
Tested under Bochs 2.7 (`tools/bochs_drive.py`, a Haswell model), since
QEMU cannot emulate VT-x: the test guests of `tools/bochs_vmtiny.txt`, and
Alpine Linux booting to its shell and answering a typed line
(`tools/bochs_alpine.py`: timer and serial interrupts put into the guest,
the interrupt window, HLT, its MSRs, `vm stop`). Bochs never ends a
guest that spins with interrupts off, on VT-x or AMD-V (at a VM entry it
loads the guest's RFLAGS before it is in guest mode and looks at the
interrupt mask again only when IF changes): that test guest runs under
QEMU on AMD-V only. (Its AMD-V has two more such gaps, a CR0 value
checked before the intercept and a reset at a triple fault before the
SHUTDOWN intercept: `tools/bochs_vmtiny_amd.txt` leaves those guests
out.) No real Intel processor has run it yet.

**Found and fixed on the way**: `atapi.c`'s probe resets the IDE channel,
and a disk may forget SET MULTIPLE then (Bochs's does): the next READ
MULTIPLE was refused. The driver sends it again after the probe. The
flush task was started before the scheduler; it starts after it now.
Container Manager's download could not be put in place (a rename in
`C:\system`, which `acc.c` refuses): renames inside a VM's own folder
(`C:\system\vms\NAME\...`) are allowed to Administrators. A 32 KiB TCP
receive window (was 8 KiB) lets uploads go faster than one small window a
round trip. The Terminal kept 11 words of a line and dropped the rest
without a word (`write FILE` with a long text lost its end): the Server
build keeps 32 and refuses a longer line. File Station showed C:'s free
space in every volume's folders.
