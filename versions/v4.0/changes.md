# SmolOS v4.0 — changes vs v3.3

Roadmap item 2: **apps as user-space processes** — ELF loader,
per-process memory, a syscall API, exit/wait, FPU state save — and the
first batch of applications moved out of the kernel.

## What a process is now

| | v3.3 | v4.0 |
| --- | --- | --- |
| where an app runs | a handler called by the window-manager task, ring 0, kernel address space | a ring-3 task in its own address space, started from an ELF64 image |
| memory | the kernel heap | image at 1 GiB (small code model), heap grown with `brk`, 256 KiB stack under `0x80000000` with an unmapped guard page, window back-buffers mapped at 2 GiB |
| drawing | straight to the framebuffer | into a screen-sized 32-bit back-buffer shared with the kernel; the WM blits it into the window's content area |
| input | handler called synchronously | events queued per process (64 deep, TIMER/MOUSE_MOVE coalesced); `SYS_EVENT_WAIT` blocks the task |
| a bug in the app | kernel fault, at best the task is killed | the process is terminated and reaped; windows closed, frames freed |
| FPU/SSE | forbidden (kernel is `-mno-sse`) | allowed; the state is saved/restored per task on context switch |

### Kernel (`src/kernel/`)

- `proc.c` (new): process table, `proc_spawn` (ELF loader + address
  space + stack + task), `proc_exit`, `proc_kill`, `proc_wait`,
  `proc_reap` (called from the WM loop for kernel-launched programs and
  orphans), `proc_fault_current` (exception path), event queue, user
  windows (`uwin_event` proxy, create/close/flush/title, "not
  responding" kill on the second X click after 2 s), prompts and
  message boxes on behalf of a process.
- `vmm.c` (rewritten): every address space is a PML4 whose only entry
  points at a per-process PDPT: `[0]` kernel identity map (shared,
  supervisor-only), `[1..2]` the process, `[3]` framebuffer/MMIO
  (shared). `vmm_map/unmap/lookup/range_present`, teardown frees data
  frames unless marked shared.
- `task.c`: `TASK_BLOCKED` + `task_block_current/task_wake`,
  `task_kill_other`, per-task `fxsave` area with CR0/CR4 SSE enabling
  in `sched_init`, user tasks start with RDI/RSI arguments.
- `syscall.c` (rewritten): 33 calls (`include/smolos/abi.h`); every
  pointer is validated against the caller's page tables before use.
- `isr.c`: a user-mode fault ends the process; a kernel-mode fault
  while serving a syscall ends the process too, never the kernel.
- `pak.c` / `atapi.c` (new): the app pack (`SMOLPAK1`, CRC-checked) is
  read from the disk (LBA in the MBR at offsets 438/442) or from the
  CD through a small ATAPI PIO reader.
- `wm.c`: recursive `wm_lock`, `wm_app_launch` (registry entries can
  name a program instead of a kernel launcher), resize/maximize
  notifications to processes.
- `setup.c`: installs the app pack and records it in the MBR; the
  disk-size check includes it.
- Task Manager: End Task on a program's window ends the process.
- Removed: the old `usertest.c` / `userblob.asm` ring-3 demo.

### User runtime (`user/lib/`)

`crt0.S`, `syscall.h`, `kernel.h` + `wm.h` (same names and signatures
as the kernel's), `libsmol.c` (strings, `ksnprintf`/`kprintf`, a
first-fit heap over `brk`, time/RTC/random/beep, files via syscalls),
`ugfx.c` (every `gfx_*` primitive on the back-buffer, clipped to the
window content), `uwm.c` (windows, dialogs, the event loop:
`wm_invalidate` → local `WM_EVT_PAINT` → `SYS_WIN_FLUSH`). Programs
link against `user/user.ld` at 1 GiB, are stripped, and are packed by
`tools/mkpak.py`.

### Programs moved (`user/apps/`, unchanged source)

breakout, calculator, charmap, clock, dosprompt, hexview, imageviewer,
life, maze, memorymatch, minesweeper, notepad, paint, pong, reversi,
snake, solitaire, tetris, tictactoe, wordpad; plus two new ones: `hello`
and `crashtest`. One latent bug surfaced: Calculator's key table had an
empty 25th slot whose NULL label the kernel build "rendered" from
address 0; in ring 3 that is a page fault, now fixed.

Still in the kernel (they use kernel internals): Explorer, Files,
Terminal, Network, PCI Inspector, System Monitor, System Information,
Task Manager, Music Box (PC speaker + task), Volume, Control Panel and
its applets, Tour, About, Help, Run.

## Verified

- QEMU: `tools/qemu_proc.txt` — Hello runs as a process (timer, keys,
  button); Crash Test: null write, divide by zero, stack overflow, jump
  into kernel memory, bad syscall pointer (rejected, program continues),
  endless loop (ended by the second click on X). Every case logged
  `[proc] ... terminated/killed` and `reaped`; the desktop, the
  Terminal and the Hello process kept running; heap `faults=0`.
- Desktop smoke script: Notepad (typing), Minesweeper and Calculator
  now start as processes; Control Panel, Turn Off dialog, Games menu
  as before.
- Installer: ISO + blank disk → Setup copies system and app pack;
  installed disk boots and runs programs from its pack.
- Both flavours build warning-free.
