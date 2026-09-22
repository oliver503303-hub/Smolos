# SmolOS v4.2 — changes vs v4.1

Roadmap step "boot with any amount of memory".

## Kernel

- **`mem.c`** rewritten around two zones. The low zone `[4 MiB, 1 GiB)`
  keeps the static bitmap and stays identity-mapped in every address
  space (stage2's PD0 is shared), so a frame from it is usable as a
  kernel pointer whatever CR3 is loaded: kernel heap, page tables and
  everything the kernel touches by address come from here
  (`pmm_alloc_frame`, `pmm_alloc_contig`). The high zone `[1 GiB, top)`
  is a bitmap sized from the E820 map at boot (stored in the low zone)
  and holds the rest of the machine's RAM up to 64 GiB
  (`pmm_alloc_frame_user`, `pmm_alloc_contig_user`: high first, low as
  the fallback on a small machine). `pmm_p2v()` gives the kernel pointer
  for a frame of either zone.
- **Physmap.** `pmm_init_physmap()` maps all of physical RAM at
  `0xFFFF8000_00000000` with 2 MiB pages, supervisor-only, in the
  kernel's PML4; `vmm_new_address_space()` copies the PML4 entry so the
  kernel reaches high frames from any process context (ELF segment
  copies, zeroing new heap pages, blitting back-buffers).
- **`proc.c`**: ELF copy and heap pages go through the physmap; window
  back-buffers are window-height-sized (screen stride) and grow on
  maximize/resize (`uwin_grow`: new run, rows copied, mapping switched,
  old run freed).
- **`syscall.c`**: `g_p` is `proc_current()` per call instead of a
  cached static (see README).
- Boot log: `[pmm] RAM: 8191 MiB total, 1020 MiB low (identity) + 7167
  MiB high (physmap) usable`, `[pmm] physmap: 9 GiB at ...`.

## Tools

- `tools/qemu_drive.py --mem MiB` picks the VM memory size.

## Test matrix (all on this kernel; logs in `screenshots/`)

| RAM | Script | Result |
| --- | --- | --- |
| 32 MiB | crash tests | six faults handled, desktop alive |
| 64 MiB | desktop smoke | 90 s soak, `faults=0` |
| 1 GiB | libc programs | 447 checks pass |
| 4 GiB | crash tests | pass, sees 4095 MiB |
| 8 GiB | libc programs | pass, sees 8191 MiB, 7167 MiB high zone |
| 8 GiB | console maximized | grown back-buffer painted full screen |
