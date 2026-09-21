# SmolOS v3.0 — Desktop Edition (classic-XP-style)

First release on the **XP-style desktop line** (`v3.MINOR`). The
desktop folder series so far is
`v1.0 → … → v2.3` (Ubuntu-themed) `→ v3.0` (this one). The major bump
marks a complete change of what the running system looks like; the
on-disk SmolFS layout, MBR partition table and bootloaders are
unchanged from v2.3, so v2.x disk images mount in v3.0 and vice versa.

The release has two halves:

1. **The whole desktop is reskinned in the style of an early-2000s
   "Luna" desktop.** Photo wallpaper of green hills under a blue sky
   (a **CC0-licensed photo by Bruno Soares**, cropped and colour-tuned
   by `tools/gen_wallpaper.py`; *not* Microsoft's copyrighted "Bliss"),
   blue rounded title bars with a red close button, a blue-gradient
   taskbar with a green **start** button and a light-blue tray with a
   12-hour clock, a two-column Start menu (pinned programs on the
   left, places/settings on the right, user picture in the header,
   Log Off / Turn Off Computer footer, cascading All Programs / Games /
   Recent Documents submenus with hover highlighting), a blue
   "Welcome" login screen with a user tile, beige Luna-style dialogs,
   push buttons and edit fields, a white XP-style context menu, a
   black boot splash with sliding progress blocks, and a plain blue
   screen on kernel panic. Every icon (32 px desktop, 16 px menu) is
   drawn procedurally by `tools/gen_icons.py`. No artwork is copied
   from any commercial OS; see `assets/README.md` for provenance.

2. **A large reliability sweep**, found by three independent code
   audits and by actually driving the OS under QEMU (headless, over
   QMP) for every change. Kernel side: atomic `sched_yield`, deferred
   task-stack release, 32 KiB task stacks, syscalls on a trap gate (a
   `SYS_READ` used to halt the machine), bounded/tear-free RTC reads
   with correct 12-hour handling, ATA command locking + capacity
   range check + abort-on-error + PIT-independent timeout, SmolFS
   bitmap-failure and superblock-geometry safety, `fs_write` that
   reports disk-full instead of silently losing the file, spurious
   IRQ 7/15 handling, an i8042 init that can't corrupt the keyboard
   config, volatile mouse state and virtio rings, an unbounded
   `ksnprintf`, and a watchdog that can actually see a wedged desktop.
   Window manager: context menu that is actually drawn, no stale
   drag/resize into freed windows, cursor preserved on partial
   repaints, `WM_EVT_MOUSE_MOVE` finally delivered, tenth desktop
   icon no longer under the taskbar, right-click no longer latches
   dialog buttons, prompt callbacks can't run into a closed app.
   Apps: ~40 fixes across Maze (stack-overflowing recursion), Explorer
   (deleted the wrong file), Volume (divide-by-zero panic), Notepad
   (menu click wiped the buffer; no scrolling), WordPad (drew over
   other windows), Tetris, Snake, Breakout, Calculator, Clock, Music
   Box, Paint, Solitaire, Task Manager, Network, PCI Inspector,
   Hex View, Files, Control Panel, shell and more. Full list in
   `changes.md`.

## What did NOT change vs v2.3

- Disk geometry — superblock at LBA 2048, 128 inodes, 16384 data
  blocks, 16 MiB image with a single type-0xDA MBR partition.
- Bootloaders (`boot.asm`, `stage2.asm`) — byte-for-byte identical.
- The Pi-hole flavour builds from the same tree with `make PIHOLE=1`
  and picks up the kernel fixes, but no `pihole-v3.0` folder ships
  with this release (desktop first, as requested).

## Files in this folder

| File                    | What                                                   |
| ----------------------- | ------------------------------------------------------ |
| `smolos-xp-v3.0.iso`    | El Torito BIOS-bootable CD (ramfs fallback)            |
| `smolos-xp-v3.0.img`    | 16 MiB raw disk image, SmolFS pre-seeded (the supported path) |
| `src/`, `include/`, `scripts/`, `tools/`, `iso_root/`, `assets/`, `Makefile` | frozen source snapshot |
| `BUILD.md`              | how to rebuild exactly this binary                     |
| `proxmox.md`            | full VM spec + QEMU command line                       |
| `specs.md`              | minimum / recommended VM specs                         |
| `changes.md`            | everything that changed vs v2.3                        |
| `screenshots/`          | PNG captures from QEMU of this exact build             |
