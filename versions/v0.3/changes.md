# SmolOS v0.3 — changes vs v0.2

A focused bug-fix rollup. No new user-facing features; this release
exists to harden the OS against bugs that survived the v0.2 push.

## Bug fixes

### Syscall pointer validation

User binaries that pass a kernel address to a pointer-taking syscall
(`sys_write`, `sys_read`, `sys_fsread`, `sys_fswrite`, `sys_fslist`,
`sys_puts_gfx`, `sys_disk_info`) now get `-1` back instead of having
the kernel dereference the pointer.

The validator rejects:
- pointers in the kernel's identity-mapped lower half (< 1 << 46),
- pointers in the kernel's canonical upper-half range (>= `0xFFFF8000_00000000`),
- pointer + length pairs that wrap around the address space.

Was the single biggest "user binary can crash the kernel" footgun
remaining after v0.2. Closes Tier-S item from `STABILITY.md`.

### PMM allocation cursor (perf)

`pmm_alloc_frame` previously walked all ~65,000 bits of the bitmap
from index 0 on every call. v0.3 keeps a cursor pointing at the next
likely-free index and starts from there, falling back to a wrap-around
pass if the tail comes up empty. `pmm_free_frame` rewinds the cursor
to the freed index so freshly-released memory gets reused first.

Average-case allocation cost drops from O(n) to O(1) once the heap is
warm. Visible on busy app-launching sessions.

### `task_sleep_ms` pre-sched safety

The pre-scheduler fallback path was a tight `while (pit_ticks() < end)`
loop. If it was invoked before PIT IRQs were unmasked (i.e. before
`pic_unmask(0)`), `pit_ticks()` would never advance and the boot
would hang. v0.3 caps the loop at ~10 million `pause` iterations as
a safety guard. No in-tree code path actually triggered the original
bug, but the guard is cheap and removes the foot-gun.

### Build hygiene

Added `-Wstrict-prototypes` and `-Wshadow` to `CFLAGS`. The kernel
builds clean under both flags as of this release. Future changes that
introduce a `void f()` instead of `void f(void)` or shadow a name
will fail to build.

(`-Wmissing-prototypes` was tried but produces false-positives for
the per-app `*_launch` symbols, which are linked across files via
inline `extern` declarations rather than a header.  Not worth the
refactor today.)

## Compatibility notes

- Same on-disk SmolFS layout as v0.1 / v0.2.
- Same syscall ABI — no syscalls were added or renumbered.
- Same network behaviour as v0.2.

## Known issues remaining

The big residuals from `STABILITY.md` that are still open:

- **No guard pages below stacks.** Stack overflows still corrupt
  whatever was below the stack before any fault fires. The IST1
  double-fault handler from v0.2 catches the eventual blow-up, but
  the first byte of corruption isn't caught.
- **ATA PIO blocks the WM task.** Saving a file briefly stalls the
  desktop.
- **No FPU/SSE save on context switch.** Latent — no in-tree app
  uses SSE.
- **SmolFS isn't crash-safe.** Power-loss between data and inode
  writes can leave a stale pointer.
- **No TCP.** ICMP and UDP only.
