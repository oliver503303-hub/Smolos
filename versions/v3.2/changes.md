# SmolOS v3.2 — changes vs v3.1

A kernel-heap release. Desktop chrome, apps, SmolFS layout, MBR
partition table and bootloaders are byte-for-byte the same as v3.1; the
kernel differs in `mem.c` (PMM only, plus contiguous-run allocation),
the new `kheap.c` / `kheap.h`, `dialog.c`, `shell.c`, `app_terminal.c`
(`heap` command), `kwatchdog.c`, `app_sysinfo.c` (one label) and the
version string (`3.1` → `3.2`).

Motivation: the roadmap agreed after v3.1 starts with "a real allocator
(free lists/slab, guard zones, leak counters; Paint leaks 576 KiB per
open)". User-space processes (next) and a libc build on top of it.

## The allocator (`src/kernel/kheap.c`)

| | v3.1 | v3.2 |
| --- | --- | --- |
| `kmalloc` | bump pointer over an 8 MiB primary segment + 1 MiB growth segments | 16 size classes (16 … 4096 B payload) with free lists, carved from 64 KiB PMM arenas; requests above 4 KiB get their own frame run from `pmm_alloc_contig` |
| `kfree` | `(void)p;` | validates alignment, address range, magic, front guard, trailer; recycles small blocks, returns large blocks to the PMM |
| block metadata | none | 32-byte header `{magic, class, state, size, front guard, caller, link}` + 8-byte trailer guard after the requested size; both derived from the block address |
| freed memory | never reused | poisoned 0xDD; verified by `kheap_check()` |
| new memory | zeroed (fresh frames) | zeroed (explicit memset) — unchanged contract for the 40+ callers |
| `kzalloc` | zeroing wrapper | alias of `kmalloc` |
| new API | — | `krealloc`, `ksize`, `kheap_get_stats`, `kheap_check(deep)`, `kheap_dump`, `kheap_fault_count` |
| PMM | `pmm_alloc_frame` / `pmm_free_frame` | + `pmm_alloc_contig(n)`, `pmm_free_contig(pa, n)`, `pmm_addr_in_range` |

### Detection (all counted in `kheap_stats_t`, logged with the caller address, never fatal)

- double free → ignored, first freer reported
- foreign / interior / misaligned pointer → ignored
- overflow → on free (small block quarantined, large block still returned) and by the walker on live blocks
- write after free → poison check (light walk every 30 s from the watchdog: headers + first 64 B; deep walk on `heap check`)
- free-list corruption → the class list is abandoned, a fresh arena carved
- out of memory → `0` returned, counted; requests above 256 MiB rejected

### Observability

- Shell: `heap` (summary: used/held/peak, live blocks, large blocks, call counts, faults by kind), `heap classes` (per-class live/peak/carved), `heap leaks` (top live allocation sites — resolve with `nm -n build/kernel.elf`), `heap check` (deep walk).
- Serial: `[kwd] kernel alive: uptime=…s heap=…K/…K live=N faults=F` every 30 s; `[kheap] FAULT …` and `[kheap] CHECK …` lines.
- System Information app names the allocator.

## Related fixes

- `wm_prompt` completion callbacks used `wm_find_by_user(state)` as
  their liveness test. With addresses now recycled, a closed Notepad's
  state pointer could be reused by a different app's window and the
  stale callback would write into it. The prompt now also records the
  owner window's `on_event` handler and requires both to match.
- Every app's `WM_EVT_CLOSE` path was re-checked for use after
  `kfree(s)`; none found. The Music Box player task holds no state
  pointer.

## Verified

- `tools/test_kheap.c` under ASan/UBSan, five seeds: 300 000 random
  alloc/free/realloc ops with pattern verification and periodic deep
  walks, zero leak counters after drain; 200 Paint-sized open/close
  cycles with no heap growth; every detector triggered on purpose and
  the heap still serving afterwards.
- QEMU: Paint opened and closed 30 times from the Start menu; the
  watchdog heartbeat stayed at the boot baseline (`heap=2956K/3020K
  live=2 faults=0` — the 3 MiB wallpaper cache and the desktop icon
  table) throughout, i.e. the 576 KiB canvas is returned every time.
  `heap`, `heap classes`, `heap leaks`, `heap check` run in the
  Terminal; `heap check` reports 0 faults.
- Desktop smoke script (login, Start menu, Notepad, Minesweeper,
  Calculator, Control Panel, Turn Off dialog, Games submenu, soak)
  unchanged from v3.0/v3.1; `faults=0` on every heartbeat.
- Both flavours build warning-free (Pi-hole kernel 556 KiB of the
  575 KiB window).

## Still to do (next roadmap items)

- Item 2: apps as user-space processes (ELF loader, per-process
  address spaces built on `pmm_alloc_contig`, syscall API, exit/wait,
  FPU state save).
- Item 3: a libc on top of the syscall API.
- Arenas are never returned to the PMM (only large blocks are); peak
  small-object usage is the floor. Fine for a kernel heap; revisit if
  the PMM ever runs short.
