# SmolOS v4.0 — Desktop Edition (classic-XP-style)

First release on the **v4 line**: the applications are user-space
processes. Same desktop, same installer, same file system as v3.3; what
changed is where programs run.

Headlines (full list in `changes.md`):

- **Twenty programs run in ring 3** — Notepad, WordPad, Paint,
  Calculator, Clock, Charmap, Hex View, Image Viewer, Command Prompt,
  Minesweeper, Solitaire, Tetris, Snake, Reversi, Pong, Tic-Tac-Toe,
  Breakout, Maze, Memory Match, Life — each in its own address space,
  loaded from an ELF64 image in the app pack. Their source moved to
  `user/apps/` and compiled **unchanged** against the new user runtime.
- **A crashing program no longer takes the desktop down.** The kernel
  ends the process, reaps it, closes its windows; everything else keeps
  running. `All Programs → Crash Test` demonstrates six classic bugs.
- **Kernel**: process manager (spawn / exit / wait / kill / reaper),
  ELF loader, per-process page tables, FPU state per task, 33 system
  calls with page-table-checked pointers, per-process event queues, a
  kernel-side window proxy that blits each program's back-buffer.
- **User runtime** (`user/lib/`): crt0, syscall stubs, strings, printf,
  a heap, and the gfx / wm APIs of the kernel re-implemented on a shared
  back-buffer — the seed of the libc (roadmap item 3).
- The app pack ships on the disk after SmolFS and on the installer CD
  after the kernel (read through a new ATAPI driver); Setup installs it.
- The kernel shrinks from 352 KiB to 316 KiB.

## Files in this folder

| File                    | What                                                   |
| ----------------------- | ------------------------------------------------------ |
| `smolos-xp-v4.0.iso`    | Installer CD (El Torito, ~1.4 MiB): boot with an empty IDE disk attached |
| `smolos-xp-v4.0.img`    | 16 MiB raw disk image with SmolOS pre-installed (system + app pack) |
| `src/`, `user/`, `include/`, `scripts/`, `tools/`, `iso_root/`, `assets/`, `Makefile` | frozen source snapshot |
| `BUILD.md`              | how to rebuild exactly these binaries                  |
| `proxmox.md`            | full VM spec + QEMU command lines                      |
| `specs.md`              | minimum / recommended VM specs                         |
| `changes.md`            | everything that changed vs v3.3                        |
| `screenshots/`          | QEMU captures: processes, Crash Test, desktop smoke, Setup |
