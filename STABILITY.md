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

`pmm_init` marks `[0x200000 .. 0x10000000)` as free without consulting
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

| Tier | Issue                                  | When it bites               |
| ---- | -------------------------------------- | --------------------------- |
| S    | Stack leak on `task_exit`              | After ~1 hour of normal use |
| S    | No syscall pointer validation          | First malicious user binary |
| A    | No locking in PMM/kheap                | Heavy task spawn/exit churn |
| A    | Framebuffer not PMM-reserved           | After enough allocations    |
| A    | No double-fault IST                    | Any kernel stack overflow   |
| B    | No guard pages                         | Random corruption surfaces  |
| B    | `task_sleep_ms` rounds down            | Animations skip frames      |
| B    | ATA PIO on WM task                     | Desktop stutters on save    |
| C    | FPU not saved on context switch        | Latent — no app uses it yet |
| C    | SmolFS not crash-safe                  | Power loss during write     |
| C    | `-Werror` not set                      | Lets future bugs in         |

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
