# SmolOS v0.1 — changes

This is the baseline image; the "changes" here describe the feature set
SmolOS shipped with at this point in development. Compare with later
versions in the corresponding `vX.Y/changes.md`.

## Features

- **Boot:** two-stage BIOS bootloader (MBR + 32 KiB stage 2), VESA
  linear-framebuffer mode, identity-mapped 1 GiB long-mode entry.
- **Kernel:** 256 MiB PMM (4 KiB-frame bitmap), 1 MiB bump kheap,
  GDT+TSS, 256-vector IDT, 8259 PIC, PIT @ 100 Hz preemptive scheduler,
  per-process page tables, ring-3 entry via `iretq`, `INT 0x80`
  syscall dispatcher (18 calls).
- **Drivers:** PS/2 keyboard + mouse, ATA PIO disk driver, PCI bus
  enumeration, PC speaker, RTC, RDRAND/xorshift RNG, ACPI shutdown.
- **Filesystem:** SmolFS — persistent on-disk filesystem with
  superblock + 64 inodes + ~2 MiB of data blocks. Falls back to ramfs
  when no disk is attached.
- **Window manager:** chrome (gradient title bars, min/max/close),
  drag-to-move, drag-bottom-right-to-resize, focus Z-order, taskbar
  pills, paint/key/mouse/timer/close events.
- **~30 apps:** Notepad, WordPad, Calculator, Paint, Explorer, Files,
  Terminal, MS-DOS Prompt, Clock, Charmap, Volume, Image Viewer,
  System Monitor, System Info, Task Manager, Tour, PCI Inspector,
  Music Box, plus games: Minesweeper, Solitaire, Tetris, Snake,
  Reversi, Pong, Tic-Tac-Toe, Breakout, Memory Match, Maze, Life.

## Known issues

These are the failure modes documented in the repo's `STABILITY.md` at
the time v0.1 was cut. Most are fixed in v0.2.

- `task_exit` leaks the 16 KiB kernel stack permanently. After ~64 app
  launches the kheap is exhausted and `task_spawn_kernel` returns NULL.
  Apps stop launching with no error.
- PMM and kheap mutations are not interrupt-safe. A PIT tick mid-alloc
  can race the bitmap update.
- The linear framebuffer is not reserved in the PMM. On configurations
  where the FB lands inside `[2 MiB .. 256 MiB)` it can be handed out
  to a process and the desktop turns to garbage.
- A kernel stack overflow triple-faults silently because `#DF` isn't on
  an IST stack.
- `kmalloc` returning NULL is silent; failures look like other bugs.
- No network stack of any kind.
