# SmolOS v0.4 — bug-fix sweep

A second large bug-fix rollup on top of v0.3. No new user-facing
features; this release closes 30+ residual bugs ranging from a
PML4-sharing leak that exposed kernel mappings to user processes,
through a dozen mid-tier validation gaps in apps, drivers and
filesystem code, down to small "tip"-level cleanups (redundant rounding,
missing extended-key handling, etc.). Everything from v0.3 still works
the same way.

## What's in this folder

- `smolos.iso` — BIOS-bootable El-Torito ISO (4.4 MiB).
- `smolos.img` — raw bootable disk image (4 MiB).
- `proxmox.md` — boot instructions for Proxmox.
- `specs.md` — minimum and recommended VM specs.
- `changes.md` — full bug list, tier-ranked, with the fix applied.

## How to run

Same as v0.3 — see `proxmox.md`.

## Verifying the fixes

The fixes in this release are mostly invisible during normal use; the
way to test them is to try to provoke a previously-broken behaviour:

1. **User PML4s no longer carry kernel-only upper-half mappings.** A
   ring-3 task that walked the upper half via `cpuid`-based probing in
   v0.3 saw the kernel's higher-half page tables. v0.4 explicitly
   zeroes entries 256..511.
2. **Boot fails loudly if a critical task can't spawn.** Previously the
   kernel would silently continue with no idle/wm task and lock up
   minutes later in some unrelated code path.
3. **Snake at full board no longer corrupts the heap.** Filling the
   entire arena (660 cells) used to walk one slot past the body[]
   array. v0.4 caps the shift and the length growth.
4. **PIT init can't divide-by-zero.** `pit_init(0)` now defaults to
   100 Hz instead of trapping the CPU.
5. **`net_ping` returns 0 when ARP hasn't resolved yet.** Previously
   the result was always "1" regardless of the underlying send.
6. **Calculator sqrt(2), sqrt(3), sqrt(8) etc. are correct.** The
   binary search's `mid > 0 ? mid : 1` fallback produced floor(n)
   for inputs in 2..3.
7. **Arrow keys / Page-Up / Page-Down work in apps.** The PS/2 0xE0
   prefix is now tracked across consecutive scancode bytes.

See `changes.md` for the full list.
