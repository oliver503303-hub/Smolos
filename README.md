# SmolOS

A small but real custom 64-bit x86 operating system that boots from
BIOS into a Win98-flavoured graphical desktop with a working window
manager, mouse, and ~25 built-in apps and games.

This started as a teal splash screen and a fake Win98 desktop. It is
now a full(ish) toy OS:

- **Bootloader** — two stages, BIOS INT 13h LBA reads, VESA linear
  framebuffer mode set, identity-mapped 1 GiB long-mode entry.
- **Memory** — 4 KiB-frame bitmap PMM over 256 MiB of RAM, 1 MiB bump
  kheap for kernel-internal structures.
- **GDT + TSS** — kernel/user code+data and a 64-bit TSS.
- **IDT** — all 256 vectors, named exception decoder; user-mode faults
  kill the offending task, kernel faults blue-screen.
- **8259 PIC + PIT @ 100 Hz** — drives a preemptive scheduler.
- **Preemptive scheduler** — round-robin kernel tasks with private
  16 KiB kernel stacks, callee-save context switch, sleep/yield/exit,
  CR3-aware switching.
- **Per-process page tables** — every user task gets its own PML4 with
  user mappings in `pml4[1]+` so processes are isolated.
- **Ring 3** — `iretq` trampoline drops to user CS=0x1B / SS=0x23,
  TSS rsp0 brings interrupts back to ring 0.
- **System calls** — `INT 0x80`, 12 calls (exit, write, read, getpid,
  yield, sleep, fsread, fswrite, fslist, time, puts_gfx).
- **Ramfs** — 32-slot in-memory filesystem with 4 KiB/file.
- **PS/2 mouse + software cursor** — 12x19 sprite, save-under blit so
  the cursor repaints over everything without a back buffer.
- **Window manager** — chrome (gradient title bars, min/max/close),
  drag-to-move, drag-bottom-right-to-resize, focus Z-order, taskbar
  pills, paint/key/mouse/timer/close events. ~25 apps.

## What's inside

```
src/
  boot/
    boot.asm              Stage 1 bootloader (MBR, 512 bytes)
    stage2.asm            Stage 2 — VESA mode, long-mode, kernel load
  kernel/
    entry.asm             64-bit kernel entry stub
    kernel.c              kmain — boot, splash, login, sched_start
    kernel.h              shared types and prototypes
    io.h                  port I/O + CPU helpers
    serial.c printf.c     COM1 debug + kprintf
    string.c              memset/memcpy/strlen/strcmp/strtok_r
    mem.c                 PMM + kheap
    panic.c               blue-screen kernel panic
    gfx.c font.h          framebuffer pixels / rects / text + 8x8 font
    kbd.c                 PS/2 keyboard (polled or IRQ-driven)
    mouse.c cursor.c      PS/2 mouse + software cursor
    gdt.c gdt_flush.asm   GDT + TSS
    idt.c idt_load.asm
    isr_stubs.asm isr.c   IDT + 256 ISR stubs + exception dispatcher
    pic.c pit.c irq.c     8259 PIC + PIT timer + IRQ dispatch
    task.c task_switch.asm preemptive scheduler + ctx switch
    vmm.c                 per-process page tables
    usermode.asm          ring-0 -> ring-3 trampoline
    syscall.c             INT 0x80 dispatcher
    fs.c                  ramfs
    shell.c               legacy text-mode shell (still on COM1)
    userblob.asm usertest.c demo ring-3 program
    stubs.c app_stubs.c   weak placeholders (replaced as apps land)

    wm.h wm.c             window manager
    desktop.c             desktop wallpaper + icon grid
    startmenu.c           Win98-style Start menu
    contextmenu.c         right-click context menu
    dialog.c              wm_msgbox + wm_prompt
    apps.c                app registry

    app_notepad.c         Notepad — text editor
    app_wordpad.c         WordPad — toolbar text editor
    app_calculator.c      Calculator (fixed-point arithmetic)
    app_paint.c           Paint — 10 tools, 28-color palette
    app_explorer.c        Explorer / Recycle Bin / Network / Find
    app_dialogs.c         About / Run / Help / Control Panel / Display
    app_terminal.c        Terminal — windowed shell
    app_dosprompt.c       MS-DOS Prompt — themed shell
    app_clock.c           Clock + calendar
    app_charmap.c         Character Map
    app_volume.c          Volume Control
    app_imageviewer.c     Image Viewer
    app_sysmon.c          System Monitor (CPU/memory graphs)
    app_sysinfo.c         System Information (5 tabs)
    app_taskman.c         Task Manager / Close Program
    app_tour.c            Welcome to SmolOS tour wizard

    app_minesweeper.c     Minesweeper (16x16, 40 mines)
    app_solitaire.c       Klondike Solitaire
    app_tetris.c          Tetris with 7 piece types
    app_snake.c           Snake
    app_reversi.c         Reversi vs CPU
    app_pong.c            Pong vs CPU
    app_tictactoe.c       Tic-Tac-Toe (minimax CPU)
    app_breakout.c        Breakout
    app_memorymatch.c     Memory Match (concentration)
    app_maze.c            Maze (recursive backtracker)
    app_life.c            Conway's Game of Life

    linker.ld             Kernel link script
build/                    Bootable artifacts (.bin/.img/.iso/.o/.elf)
Makefile                  Build pipeline
```

## Quick start

### 1. Install build tools

```bash
sudo apt update
sudo apt install -y nasm xorriso qemu-system-x86 build-essential
```

The host gcc works fine since we don't link libc:

```bash
make CC=gcc LD=ld OBJCOPY=objcopy
```

### 2. Build

```bash
make
```

Produces:

| File                  | What it is                              |
| --------------------- | --------------------------------------- |
| `build/boot.bin`      | 512-byte MBR                            |
| `build/stage2.bin`    | 32 KiB stage-2 loader                   |
| `build/kernel.bin`    | Flat 64-bit kernel binary               |
| `build/smolos.img`    | Raw bootable disk image (2 MiB)         |
| `build/smolos.iso`    | El Torito BIOS-bootable CD image        |

### 3. Run in QEMU

```bash
make run        # boots smolos.iso from CD with COM1 -> stdio
make run-img    # boots smolos.img as IDE HDD with COM1 -> stdio
```

You should see:

1. `SmolOS booting...` from the BIOS console (real mode).
2. Graphics mode + the SMOLOS ASCII splash + progress bar.
3. Win98-style login dialog with `user` pre-filled. Press **Enter**.
4. The Welcome / Tour wizard auto-opens — flip through the pages or
   click Skip to dismiss.
5. The Win98 desktop: wallpaper, icon grid, Start menu in the bottom
   left, taskbar with running-app pills and a live clock.

## What you can do

- **Click Start** — Programs / Games / Documents / Settings + Find,
  Help, Run, Log Off, Shut Down.
- **Double-click desktop icons** — My Computer, Documents, Recycle
  Bin, Network, Notepad, Calculator, Paint, Minesweeper, Solitaire,
  Terminal — to launch the app.
- **Right-click the desktop** — context menu with Open Explorer / New
  Paint document / Refresh / Display Properties / About SmolOS.
- **Drag a window's title bar** — to move it.
- **Drag the bottom-right corner** — to resize.
- **Click the X** — closes; **[]** — maximize/restore; **_** — minimize.
- **Click a taskbar pill** — focus + restore the window.

## Apps & games

| Productivity        | Games           | System            |
| ------------------- | --------------- | ----------------- |
| Notepad             | Minesweeper     | Explorer          |
| WordPad             | Solitaire       | Recycle Bin       |
| Paint               | Tetris          | Network           |
| Calculator          | Snake           | Find              |
| Charmap             | Reversi         | Control Panel     |
| Image Viewer        | Pong            | Display Properties|
| Volume Control      | Tic-Tac-Toe     | About SmolOS      |
| Clock + Calendar    | Breakout        | Run...            |
| Terminal            | Memory Match    | Help              |
| MS-DOS Prompt       | Maze            | Task Manager      |
| System Monitor      | Game of Life    | System Info       |
|                     |                 | Tour              |

## Architecture

```
[BIOS] -> sector 0 (boot.bin, MBR)
            |
            +- INT 13h LBA reads sectors 1..64 to 0x8000 (stage 2)
            +- jmp 0x0000:0x8000
                       |
                       v
[stage 2, real mode]
   - INT 13h LBA reads kernel sectors to 0x10000 (8 chunks of 64 KiB)
   - INT 10h AX=4F02h sets a VESA linear-framebuffer mode
   - writes a boot_info_t struct to 0x9000
   - builds a 4-level page table at 0x70000 (identity-mapped 1 GiB,
     2 MiB huge pages)
   - loads a long-mode GDT, enables PAE+LME+PG, far-jumps into 64-bit
   - mov rdi, 0x9000 ; jmp 0x10000
                       |
                       v
[kernel, 64-bit long mode]
   _start (entry.asm) -> kmain(boot_info_t *)
       serial_init / pmm_init / kheap_init
       gdt_init / idt_init / pic_remap                    (interrupts off)
       draw_splash / do_login                             (polled keyboard)
       kbd_irq_install / pit_init(100) / pic_unmask(0)    (sti)
       syscall_init / fs_init / mouse_init
       sched_init -> spawn idle + wm -> sched_start
                       |
                       v
[scheduler]
   PIT @ 100 Hz -> sched_tick -> sched_yield -> task_switch
   - kernel tasks share the kernel PML4
   - user tasks have their own PML4; switch_to swaps CR3
   - tss.rsp0 = current task's kernel stack on every switch
                       |
                       v
[wm task]
   60 Hz event loop: sample mouse + keyboard, hit-test windows, drag
   chrome, dispatch wm_evt_paint / mouse_down / mouse_up / key /
   timer / close to the focused window's handler. The taskbar +
   Start menu + context menu live here.
```

## Customising

- **Default username**: edit `do_login()` in `src/kernel/kernel.c`.
- **Wallpaper**: edit `draw_wallpaper()` in `src/kernel/desktop.c`.
- **Add an app**: write `app_foo.c` exposing `foo_launch()`, register
  it in `apps.c`, add an entry in `startmenu.c`.
- **Add a syscall**: extend the enum + switch in `syscall.c`.

## Running in Proxmox

`smolos.iso` is a standard BIOS-bootable ISO. SeaBIOS, no UEFI, IDE
CD, 256 MiB RAM, no network needed.

## Licence

MIT — do whatever you want with it.

## Credits

Built by Oliver, with bootloader help from
[wiki.osdev.org](https://wiki.osdev.org). VBE info-block layout is
defined in the VESA BIOS Extensions 3.0 spec.
