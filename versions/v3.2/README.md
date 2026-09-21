# SmolOS v3.2 — Desktop Edition (classic-XP-style)

Third release on the **XP-style desktop line** (`v3.MINOR`), following
v3.1. Same desktop, same apps, same disk layout; **the kernel heap is
new**. This is item 1 of the "make it a proper OS" roadmap (real
allocator → user-space processes → libc → filesystem → TCP/HTTP →
observability).

Headlines (full list in `changes.md`):

- **`kfree` frees.** The old bump allocator never released anything;
  every closed app leaked its state and Paint leaked 576 KiB per open.
  `src/kernel/kheap.c` is a size-class allocator with free lists,
  arenas from the PMM, and large blocks returned to the PMM on free.
- **Guard zones and poison.** 32-byte headers with address-keyed front
  guards, an 8-byte trailer after the requested size, 0xDD poison on
  free, zero-fill on allocation.
- **Misuse is detected, counted, logged and survived**: double free,
  foreign pointer, overflow, write after free, free-list corruption.
- **Leak counters** per size class and per allocation site;
  `heap [classes|leaks|check]` in the shell; the watchdog heartbeat
  reports `heap=used/total live=N faults=F` every 30 s.
- New host test `tools/test_kheap.c` (ASan/UBSan) — run it after any
  allocator change.

## Files in this folder

| File                    | What                                                   |
| ----------------------- | ------------------------------------------------------ |
| `smolos-xp-v3.2.iso`    | El Torito BIOS-bootable CD (ramfs fallback)            |
| `smolos-xp-v3.2.img`    | 16 MiB raw disk image, SmolFS pre-seeded (the supported path) |
| `src/`, `include/`, `scripts/`, `tools/`, `iso_root/`, `assets/`, `Makefile` | frozen source snapshot |
| `BUILD.md`              | how to rebuild exactly this binary                     |
| `proxmox.md`            | full VM spec + QEMU command line                       |
| `specs.md`              | minimum / recommended VM specs                         |
| `changes.md`            | everything that changed vs v3.1                        |
| `screenshots/`          | QEMU captures of this build (Paint churn, `heap` in the Terminal, smoke) |
