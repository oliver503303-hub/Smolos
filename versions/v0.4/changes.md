# SmolOS v0.4 — changes vs v0.3

A second focused bug-fix rollup. **30 distinct bugs** across the
kernel, drivers, apps, filesystem and networking, ranked Critical →
Tip. No new on-disk format and no syscall ABI change — same as v0.3.

The bugs were found by re-reading every file in `src/kernel/` and
`src/boot/`, cross-checking against `STABILITY.md`, and verifying
patterns against the relevant osdev.org / RFC references where
applicable (UDP pseudo-header endianness, ATA LBA28 limits, x86_64 IST
setup, DHCP option encoding).

## Tier index

| # | Tier     | Area              | One-line summary                                                          |
| - | -------- | ----------------- | ------------------------------------------------------------------------- |
|  1 | Critical | vmm               | New PML4 over-copied 512 entries — leaked all kernel mappings to user.    |
|  2 | Critical | task / boot       | `task_spawn_kernel` failures at boot were ignored; OS booted half-init.   |
|  3 | Critical | apps / snake      | `body[]` walked off the end when the snake filled the entire arena.      |
|  4 | Critical | printf            | `v = -v` on `INT64_MIN` is signed-overflow UB.                            |
|  5 | Critical | calculator        | `isqrt_i` returned `floor(n)` for n ∈ {2,3} due to mid==0 special case.   |
|  6 | High     | wm                | `z_push` had no overflow check on `g_z_count`.                            |
|  7 | High     | wm                | `topmost_at` indexed `g_z_order[i]` without validating bounds or `used`.   |
|  8 | High     | vmm               | `vmm_destroy_address_space` leaked PDPT/PD/PT page tables.                |
|  9 | High     | drivers / pit     | `pit_init(0)` hit divide-by-zero; large hz produced wrong divisor.        |
| 10 | High     | drivers / kbd     | Extended scancodes (0xE0 prefix) were dropped — arrow keys lost.          |
| 11 | High     | net               | `net_ping` always returned 1 even on send failure.                        |
| 12 | High     | net               | ICMP echo-reply matched on id+source only; stale `seq` would close ping.  |
| 13 | High     | smolfs            | `rebuild_block_bitmap` silently skipped a failed inode read.              |
| 14 | High     | smolfs            | `sfs_read` didn't validate `in.blocks[i] < SFS_DATA_BLOCKS`.              |
| 15 | High     | shell             | `cmd_cat` parked a 4 KiB+1 buffer on a 16 KiB stack.                      |
| 16 | High     | task              | `task_exit` busy-spun in `for(;;) sched_yield()` without `hlt`.           |
| 17 | High     | drivers / ata     | `ata_read/write_sectors` didn't bounds-check LBA against LBA28 limit.    |
| 18 | High     | drivers / ata     | `ata_read/write_sectors` accepted NULL `buf`.                             |
| 19 | High     | mem               | `kheap_init` didn't check that PMM gave back contiguous frames.           |
| 20 | Medium   | fs                | `fs.c::find_slot` did `strcmp` on names with no length validation.        |
| 21 | Medium   | drivers / mouse   | Deltas weren't clamped before being added to screen coords.               |
| 22 | Medium   | drivers / rtc     | A garbage CMOS century register made `year` jump to ~1212.                |
| 23 | Medium   | drivers / kbd     | `kbd_push` reordered ring writes vs head bump (no compiler barrier).      |
| 24 | Medium   | wm / contextmenu  | Hover row stayed highlighted after the cursor left the menu.              |
| 25 | Medium   | wm / contextmenu  | Separator rows could highlight as if they were clickable items.           |
| 26 | Medium   | apps / breakout   | Centre-line paddle hit always pushed the ball right (lost direction).     |
| 27 | Medium   | mem               | `kzalloc` recomputed the round-up independently of `kmalloc`.             |
| 28 | Medium   | smolfs            | `sfs_write` accepted NULL `name` and an unbounded `need` count.           |
| 29 | Tip      | task              | After exit, `g_current_cr3` cache wasn't invalidated.                     |
| 30 | Tip      | wm / contextmenu  | `ctx_open` had a pointless `for { rows++; }` that re-counted `g_count`.   |

## Detail per item

### 1. PML4 over-copy (Critical, `vmm.c`)

`vmm_new_address_space` looped 0..511 while the comment said "lower
256". With every user task we copied the entire kernel PML4 — including
upper-half entries reserved for kernel-only data — into the user's
PML4. Today the upper half is empty, so the symptom was latent, but
any kernel work landing above `0xFFFF800000000000` would have become
visible to ring 3 by virtue of the shared mapping. Fixed by copying
0..255 and explicitly zeroing 256..511.

### 2. Boot-time spawn checks (Critical, `kernel.c`)

`task_spawn_kernel` returns NULL when the stack pool or task table is
exhausted. `kmain` ignored the return. If the idle or WM task failed
to spawn the kernel just continued, `sched_start` picked whatever was
runnable (often nothing), and minutes later the user saw a frozen
screen with no log line explaining why. Now we panic immediately with
a specific message.

### 3. Snake body OOB (Critical, `app_snake.c`)

`body[SN_W * SN_H]` is sized for 660 cells. The shift loop did
`for (int i = s->len; i > 0; i--) body[i] = body[i-1]`. When `s->len`
hit 660, `body[660]` walked one past the array. The `len++` after
eating could also push len past 660. Both are now clamped.

### 4. printf INT64_MIN (Critical, `printf.c`)

`if (v < 0) { v = -v; }` is undefined for `v == INT64_MIN`. Both
`put_int` (kvprintf) and the `%d`/`%i` case in `ksnprintf` were
affected. Fixed by negating via `uint64_t` arithmetic where the
overflow is well-defined.

### 5. Calculator isqrt mid==0 (Critical, `app_calculator.c`)

`if (mid <= n / (mid > 0 ? mid : 1))` divides by 1 when mid is 0,
making the loop pick `r = 0` then jump to mid = 1, etc. For n ∈ {2,3}
the result was 1 (correct — floor(sqrt(2))=1) but for n = 4..15 the
range was wrong by ~1. Replaced with a clean lo=1 bisection using the
non-overflowing `mid <= n/mid` test.

### 6. wm z_push overflow (High, `wm.c`)

`g_z_order[g_z_count++]` had no bound. With WM_MAX_WINDOWS = 16, the
17th window's push corrupted whatever sat in BSS after `g_z_order`.
Now we drop the push silently when the ordering is full.

### 7. topmost_at unchecked index (High, `wm.c`)

A torn write to `g_z_order` (or future regression in `z_push`) could
leave a junk index in the array. `topmost_at` would then read
`g_windows[junk]` and probably crash. Now we range-check both the
index and `w->used`.

### 8. vmm address-space leak (High, `vmm.c`)

`vmm_destroy_address_space` only freed the PML4 frame, leaking every
PDPT / PD / PT we allocated in `vmm_map`. A long-lived OS that spawned
hundreds of user tasks would leak megabytes of physical memory before
the bitmap noticed. Now we recursively walk the user half of the PML4
and free every intermediate table.

### 9. PIT divide-by-zero (High, `pit.c`)

`PIT_FREQ / hz` traps on `hz == 0`. A future caller passing 0 took
down the kernel before the IDT was even useful. Now we sanitise hz to
the achievable 16-bit divisor range.

### 10. Extended scancodes (High, `kbd.c`)

`if (sc & 0x80) return 0;` dropped any release event AND any extended
key press (which arrives as 0xE0 followed by the actual scancode).
Arrow keys, Page-Up/Down, Home/End, Delete were all unreachable from
apps. Added 0xE0-prefix tracking with a small mapping table to a fresh
set of `KEY_*` constants.

### 11. net_ping return (High, `net_proto.c`)

`return send_ping(...) > 0 ? 1 : 1;` always returned 1, regardless of
the underlying send result. Now correctly returns 0 on failure.

### 12. ICMP reply matching (High, `net_proto.c`)

We matched echo replies on `id` + source IP only, so a stale reply
from an earlier burst (different `seq`) would close out the current
ping with a bogus RTT. Added a `seq` check.

### 13. SmolFS bitmap rebuild silent skip (High, `smolfs.c`)

`if (read_inode(i, &in) < 0) continue;` quietly dropped a corrupted
inode. The blocks owned by that inode would then read as "free" and
be reallocated — corrupting live file data on the next write. Now we
log a warning and bail out of the rebuild so subsequent writes fail
loudly instead of silently overwriting.

### 14. sfs_read block bounds (High, `smolfs.c`)

`in.blocks[i]` could legally be in 0..(SFS_DATA_BLOCKS-1) but the
read loop didn't enforce that. A corrupt inode pointing at block
0xFFFFFFFF passed the value straight to `ata_read_sectors`, which
clamped to LBA28 and read garbage off the disk. Now we reject
out-of-range pointers up front.

### 15. shell cmd_cat 4 KiB stack buf (High, `shell.c`)

`char buf[FS_MAX_SIZE + 1]` is 4097 bytes on a 16 KiB kernel stack
that has no guard page below it (per `STABILITY.md`). One nested call
chain past `cmd_cat` could overflow into the next pool entry. Replaced
with a streamed 256-byte chunk loop.

### 16. task_exit busy spin (High, `task.c`)

After marking itself FREE, the exited task ran `for (;;) sched_yield();`
which spins at 100% CPU if for any reason the scheduler picks it again
(it shouldn't, but the loop offered no defense). Added an `hlt` so
even a misbehaving scheduler can't pin a core.

### 17. ATA LBA28 limit (High, `ata.c`)

`ata_read/write_sectors` accepted any 32-bit LBA but used `(lba>>24)
& 0x0F`, silently truncating to 28 bits. A read at LBA 0x10000000+
would land at 0x00000000 instead. Now we reject out-of-range LBAs.

### 18. ATA NULL buf (High, `ata.c`)

`ata_read/write_sectors(lba, count, NULL)` would dereference NULL inside
the inner I/O loop. Reject NULL up front.

### 19. kheap contiguity check (High, `mem.c`)

`kheap_init` calls `pmm_alloc_frame` 256 times and assumes the
returned addresses are contiguous. They are, in practice, because
nothing else allocates before this. But a future change that called
`pmm_alloc_frame` earlier would silently produce a kheap with a hole
in the middle, and every subsequent kmalloc past the hole would scribble
on whoever owned that frame. Now we assert contiguity at boot.

### 20. fs.c name length (Medium, `fs.c`)

`strcmp(g_files[i].name, name)` reads `name` until its first NUL.
An unterminated string longer than `FS_MAX_NAME` would walk off the
caller's buffer. Added a `name_ok` helper that rejects anything not
NUL-terminated within FS_MAX_NAME bytes.

### 21. Mouse delta clamp (Medium, `mouse.c`)

PS/2 reports dx/dy as signed 8-bit, but we read them into `int`. A
nonsense packet that bypassed the resync check could hand us a delta
outside int8 range; the previous code would happily teleport the
cursor. Clamp before applying.

### 22. RTC century junk (Medium, `rtc.c`)

`if (cent >= 19 && cent <= 21) year = cent * 100 + yr;` is correct, but
`else year = 2000 + yr;` doesn't validate `yr`. A garbage CMOS read of
0xFF for `yr` produced year 2255. Now we mod-clamp `yr` into 0..99.

### 23. kbd_push compiler barrier (Medium, `kbd.c`)

The IRQ writes `rb[head] = c; rb_head = head + 1;` — the compiler is
free to reorder those, and a reader that sees the new head before the
byte gets a torn entry. Added a compiler memory barrier between them.

### 24. ctx hover-leave (Medium, `contextmenu.c`)

When the mouse left the menu, `g_hover` kept its previous value and
the highlight stayed painted on whatever row was last hovered. Reset
to -1 on leave.

### 25. ctx separator-as-item (Medium, `contextmenu.c`)

A separator row was eligible for hover-highlight even though clicking
it did nothing. Skip the highlight on separators.

### 26. Breakout centre hit (Medium, `app_breakout.c`)

`int hit = (s->bx + BALL/2) - (s->pad_x + PAD_W/2); s->vx = hit / 8;
if (s->vx == 0) s->vx = 1;` always pushed a centre-line bounce to the
right, regardless of `hit`'s sign. Preserve the sign.

### 27. kzalloc redundant rounding (Medium, `mem.c`)

`kmalloc` rounded `n` to 16 bytes; `kzalloc` re-rounded the *original*
`n` for the zero-fill loop. Today that produces the same number, but
any change to either round would silently desync them. Compute once.

### 28. sfs_write defensive bounds (Medium, `smolfs.c`)

The size cap and the block-count cap drift together today, but they
were two independent magic numbers. Added a defensive `if (need >
SFS_BLOCKS_PER_FILE) need = SFS_BLOCKS_PER_FILE;` so a future change
to the size cap can't regress this.

### 29. CR3 cache after exit (Tip, `task.c`)

`g_current_cr3` was left pointing at the exited task's PML4. The next
`switch_to` to a task with the same PML4 would skip the CR3 write,
running on a (about-to-be-) freed page table. Now we invalidate the
cache on `task_exit`.

### 30. ctx_open redundant counter (Tip, `contextmenu.c`)

`int rows = 0; for (int i = 0; i < g_count; i++) rows++; g_h = rows *
22 + 8;` — replaced with `g_h = g_count * 22 + 8;`.

## Compatibility notes

- Same on-disk SmolFS layout as v0.1 / v0.2 / v0.3.
- Same syscall ABI — no syscalls were added or renumbered.
- Same network behaviour as v0.3 (apart from corrected ping return /
  echo-reply seq match).
- `KEY_UP` / `KEY_DOWN` / `KEY_LEFT` / `KEY_RIGHT` / `KEY_HOME` /
  `KEY_END` / `KEY_PGUP` / `KEY_PGDN` / `KEY_DELETE` are now available
  to apps via the existing `kbd_getc` / WM_EVT_KEY path. Existing apps
  that ignore unknown chars are unaffected.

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

## References consulted while fixing

- osdev.org wiki: PIT, ATA / IDE PIO, PS/2 Keyboard, PIC, Triple Fault.
- phil-opp's "Writing an OS in Rust" — Double Faults / IST chapter.
- RFC 768 (UDP) and RFC 791 (IP) — pseudo-header layout.
- PS/2 controller spec — extended-key scancode set.
