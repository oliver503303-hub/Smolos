# SmolOS v1.2 — changes vs v1.1

A focused kernel-stability rollup. **No app, chrome, or on-disk
layout changes.** v1.2 is the same Ubuntu desktop as v1.1, with a
materially harder kernel underneath. Items are grouped by the
sub-system they live in.

## 1. Page-fault handler triage  (`src/kernel/isr.c`)

v1.1's `isr_dispatch` had two outcomes for a fault: kill the user
task if `cs.dpl==3`, otherwise panic. v1.2 splits the kernel-mode
case into three:

1. `vector == 2 / 8 / 18` (NMI / `#DF` / `#MC`)  → still panic.
2. `vector == 14` (page fault) and CR2 looks like a stack-overflow
   (just below the running task's stack base, or inside its 16-byte
   canary zone)  → `task_kill_current("kernel stack overflow")`.
3. Any other kernel-mode fault inside a *non-critical* kernel task
   (anything other than `idle`, `wm`, `pihole`, `piwd`)  →
   `task_kill_current(<exception name>)`.

Critical-task or pre-scheduler faults still panic. The previous
silent-corruption-then-mystery-crash class of bug now produces a
directed log line plus a clean recovery in the common case.

## 2. Stack canaries  (`src/kernel/task.c`)

Every entry in `g_stack_pool` gets a 16-byte canary written to its
lowest address by `stack_pool_get`. `switch_to` validates the
canary on every context switch:

```
if (g_current >= 0 && !canary_intact(g_tasks[g_current].stack_base)) {
    kprintf("[sched] STACK OVERFLOW in task '%s' …\n", …);
    panic("kernel task stack overflow");
}
```

Without an MMU page we can mark not-present (the stacks live in
static BSS), the canary is the next-best lazy detector — it runs at
most one quantum after the overflow, and produces a directed
"task X smashed its stack" log instead of letting the offender
silently corrupt whatever struct landed next in BSS.

`task_addr_is_stack_overflow(addr)` is exposed so the page-fault
handler can also use the canary zone as a hint.

## 3. Growable kheap  (`src/kernel/mem.c`)

The bump heap is now a chain of segments. `kheap_init` grabs a
primary chunk (8 MiB target, 1 MiB floor; falls back to whatever
maximum-contiguous run is available rather than panicking), and
`kmalloc` walks the chain. When every segment is full, kmalloc
calls `kheap_try_grow(need)` which:

- works out the minimum frames required (`need + header overhead`),
- asks PMM for a new contiguous run of up to 256 frames (1 MiB),
- carves the segment header out of the new chunk so we don't
  recurse into kmalloc to allocate it,
- splices the new segment onto the chain.

If PMM is genuinely empty kmalloc returns NULL (and logs once at
the first OOM). All callers in the codebase already check NULL,
so the OOM signal is honoured downstream. Added helpers
`kheap_total_bytes()` / `kheap_used_bytes()` for sysmon/watchdog
reporting.

## 4. `kheap_init` no-panic on fragmented PMM  (`src/kernel/mem.c`)

v1.1's `kheap_init` panicked on the first non-contiguous frame.
v1.2's `alloc_contig(min, max, …)` accumulates a run until it sees
a non-adjacent frame, then stops without panicking. As long as some
contiguous run of at least `KHEAP_MIN_PRIMARY` (1 MiB) exists at
boot, the kernel comes up; the heap will grow itself if it needs
more.

## 5. Kernel watchdog task  (`src/kernel/kwatchdog.c`, new)

A new kernel task `kwd` spawned by `kmain` after `idle`. Samples
`pit_irq_count()` (added in `pit.c`) every second. If the count
hasn't advanced for 20 s the watchdog calls `power_reboot()`.
Otherwise it emits `[kwd] kernel alive: uptime=Xs heap=AK/BK` to
serial every 30 s, so a headless or framebuffer-wedged box still
tells the operator it's alive.

The watchdog is best-effort: if it can't spawn (heap pressure at
boot) the kernel logs a warning and continues. If the scheduler
itself jams the watchdog stops too, but that's the failure mode
that needs an LAPIC NMI watchdog — out of scope for the single-CPU
8259 box.

## 6. CPU memory protections  (`src/kernel/cpu.c`)

`cpu_init` now flips on:

- `CR0.WP`            — kernel writes obey page R/W bits.
- `EFER.NXE`          — page-table NX bit becomes live (no-op until
                        we mark anything NX, but unblocks future use).
- `CR4.SMEP`          — kernel jump into a userspace page faults.

Detected but not enforced:

- `CR4.SMAP` — the syscall path dereferences user buffers directly
  and would need STAC/CLAC wrappers around every access; enabling
  SMAP without those would brick `sys_write` / `sys_fsread`. Logged
  as `SMAP=detected,off`.

Boot-time log line:
`[cpu] prot: WP=on NXE=on SMEP=on SMAP=detected,off`

`cpu_has_smep / cpu_has_smap / cpu_has_nx` are exposed for sysmon /
diagnostics.

## 7. ATA timeout-with-abort  (`src/kernel/ata.c`)

`ata_poll_ready` is now `ata_poll_ready_t(check_drq, timeout_ms)`,
wired off `pit_ticks()` rather than a tight spin counter:

- 5 s default for read/write polls.
- 2 s for IDENTIFY at boot.

On timeout the driver pulses SRST on the device control port to
clear a stuck BSY bit. A failed disk no longer leaves the
controller in a state that poisons the next caller.

## 8. virtio-net: link tracking + DHCP renew  (`src/kernel/net_proto.c`)

New state:
- `g_link_was_up`           — last seen link bit
- `g_dhcp_lease_secs`       — pinned at 3600 s by default
- `g_dhcp_lease_tick`       — `pit_ticks()` at bind time

`net_proto_tick` now:

- Detects link-up→down: drops the bound state (`g_ip = 0`), so a
  brief NIC reset on QEMU doesn't leave us claiming our old IP.
- Detects link-down→up: kicks DHCP off again with a fresh xid.
- When bound, re-issues `DHCPREQUEST` after `lease_secs / 2` ticks
  (RFC 2131 T1) using the new state 4 ("renewing").

State 4 transitions back to state 3 on ACK without dropping the
existing lease, so the renew is non-disruptive.

## 9. SmolFS dirty flag + fsck-on-mount  (`src/kernel/smolfs.c`)

Superblock gained two fields in what was `pad[8]`:

```
uint32_t dirty;          // 0 = clean shutdown, 1 = mounted
uint32_t fsck_repairs;   // cumulative count
```

On mount, if `dirty` is set we run a small `sfs_fsck()`:

- `block_count <= SFS_BLOCKS_PER_FILE`
- `size <= SFS_BLOCKS_PER_FILE * 512`
- every block index `< SFS_DATA_BLOCKS`
- name has a NUL terminator inside `FS_MAX_NAME`

Inodes that fail any check are zeroed (their data blocks fall back
into the free bitmap on the next rebuild) and `fsck_repairs` is
bumped. The log line is `[smolfs] WARN: dirty mount detected —
running fsck`.

`sfs_sync_clean()` clears the dirty bit; `power_off` and
`power_reboot` call it before the actual reset path so a clean
shutdown produces a clean mount next time.

## 10. Direct-serial panic mirror  (`src/kernel/panic.c`)

`panic()` now emits `\n*** KERNEL PANIC: <msg> ***\n` to COM1
byte-by-byte via raw `outb`, before touching `kprintf` or `gfx`. A
panic caused by something inside the printf path itself (corrupted
fmt buffer, smashed function-pointer table, broken framebuffer
mapping) still tells the operator what happened on the wire. The
existing rich kprintf log + framebuffer "purple screen" fall
through after.

## 11. Misc

- `pit.c` exposes `pit_irq_count()`, used by the watchdog.
- `kernel.h` gains prototypes for `task_kill_current`,
  `task_addr_is_stack_overflow`, `kheap_total_bytes`,
  `kheap_used_bytes`, `cpu_has_smep / smap / nx`, `pit_irq_count`,
  `sfs_sync_clean`.

## What does NOT change

- `src/boot/*.asm` is byte-for-byte identical to v1.1.
- App set, chrome, palette, syscall numbers, `make` targets.
- Disk image size (16 MiB), partition table, SmolFS layout.
- Build toolchain (host gcc + nasm + xorriso + python3).

## Known issues remaining

- BIOS-only.
- Single CPU.
- ATA PIO is still synchronous (v1.2 bounds the *time* a stuck disk
  can wedge a caller; moving to a worker / virtio-blk is a follow-up).
- No TCP.
- Requires virtio-net-pci.
- SMAP detected but not enforced.
