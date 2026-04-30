# SmolOS

A small but real custom 64-bit x86 operating system. Boots from BIOS into a
VESA linear framebuffer, runs a Win98-flavoured splash + login, then drops
into a Win98-styled desktop with a built-in terminal that talks to a real
preemptive kernel underneath.

What it actually has:

- **Bootloader** — two stages, BIOS INT 13h LBA disk reads, VESA linear
  framebuffer mode set, identity-mapped 1 GiB long-mode entry.
- **Physical memory manager** — 4 KiB-frame bitmap allocator over 256 MiB
  of RAM, plus a 1 MiB bump kheap for kernel-internal structures.
- **GDT + TSS** — kernel/user code+data and a 64-bit TSS for ring-0
  stack switching.
- **IDT** — all 256 vectors with named exception decoder; user-mode
  faults kill the offending task, kernel faults blue-screen.
- **8259 PIC remap + PIT @ 100 Hz** — drives a preemptive scheduler tick.
- **Preemptive scheduler** — round-robin kernel tasks with private 16 KiB
  kernel stacks, callee-save context switch, sleep/yield/exit, CR3-aware
  switching for ring-3 tasks.
- **Per-process page tables** — every user task gets its own PML4 that
  shares the kernel's identity-mapped lower half but gets private
  upper-half mappings (pml4 entry 1+) for code and stack.
- **Ring 3 user mode** — `iretq` trampoline drops to user CS=0x1B /
  SS=0x23, TSS rsp0 brings interrupts back to ring 0 cleanly.
- **System calls** — `INT 0x80` with rax=nr, rdi/rsi/rdx args. Currently
  exposes exit, write, read, getpid, yield, sleep, fsread, fswrite,
  fslist, time, puts_gfx.
- **Ramfs** — 32-slot in-memory filesystem with 4 KiB/file. Seeded with
  `readme.txt`, `motd`, `license`.
- **Interactive shell** — runs as a kernel task on top of an in-window
  terminal. Built-ins: `help`, `clear`, `ps`, `uptime`, `ver`, `echo`,
  `free`, `ls`, `cat`, `write`, `rm`, `touch`, `date`, `usertest`,
  `reboot`, `panic`.
- **Ring-3 demo** — `usertest` maps and launches an embedded
  position-independent user program that exercises the full syscall
  path back into the kernel.

## What's inside

```
src/
  boot/
    boot.asm       Stage 1 bootloader (MBR, 512 bytes)
    stage2.asm     Stage 2 — sets VESA mode, enters 64-bit long mode
  kernel/
    entry.asm           64-bit kernel entry stub
    kernel.c            kmain — boot, splash, login, desktop, sched_start
    gfx.c               framebuffer pixels / rects / text
    kbd.c               PS/2 keyboard (polled or IRQ-driven)
    font.h              8x8 bitmap font
    kernel.h            Shared types and prototypes
    io.h                Port I/O + CPU helpers (inb/outb/cli/sti/CR3/MSR)

    serial.c            COM1 38400-8N1 debug output
    printf.c            kprintf + ksnprintf
    panic.c             Blue-screen kernel panic
    string.c            memset / memcpy / strlen / strcmp / strtok_r
    mem.c               PMM + kheap

    gdt.c gdt_flush.asm                GDT + TSS
    idt.c idt_load.asm isr_stubs.asm   IDT + 256 ISR stubs
    isr.c                              Exception dispatcher
    pic.c                              8259 remap + EOI
    pit.c                              PIT timer
    irq.c                              IRQ dispatch table

    task.c task_switch.asm             Preemptive scheduler + ctx switch
    vmm.c                              Per-process page tables
    usermode.asm                       Ring-0 -> Ring-3 trampoline
    syscall.c                          INT 0x80 dispatcher
    fs.c                               Ramfs
    shell.c                            In-window terminal + builtins
    usertest.c userblob.asm            Demo ring-3 program

    stubs.c                            Weak stubs (legacy, replaced)

    linker.ld                          Kernel link script
Makefile           Build pipeline (.bin -> .img -> .iso)
```

## Quick start (Linux)

### 1. Install build tools

You need `nasm`, a `x86_64-elf` cross-compiler, `xorriso`, and (for
testing) `qemu-system-x86_64`.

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
2. The screen switches to graphics mode.
3. A teal screen with the **SMOLOS** ASCII logo and a progress bar.
4. A Win98-style login dialog with `user` pre-filled. Type any password
   and press **Enter**.
5. A teal desktop with four icons, a slim welcome banner, a black
   terminal pane, and a Start-bar at the bottom showing your username
   and a live clock.
6. The terminal accepts commands. Try `help`, `ls`, `cat readme.txt`,
   `ps`, `usertest`. Boot/debug logs stream over COM1 (visible in your
   terminal because of `-serial stdio`).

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
       syscall_init / fs_init
       draw_desktop
       sched_init -> spawn idle/clock/shell -> sched_start
                       |
                       v
[scheduler]
   PIT @ 100 Hz -> sched_tick -> sched_yield -> task_switch
   - kernel tasks share the kernel PML4
   - user tasks have their own PML4; switch_to swaps CR3
   - tss.rsp0 = current task's kernel stack on every switch
                       |
                       v
[ring 3 (when usertest is run)]
   user_iretq_trampoline iretqs to USER_CS:USER_RIP with USER_DS / RSP
   user code issues INT 0x80 with rax=nr, rdi/rsi/rdx=args
   isr_common saves regs -> isr_dispatch -> syscall_dispatch
   return value patched into the saved rax, iretq back to ring 3
```

## Customising

- **Default username**: edit `do_login()` in `src/kernel/kernel.c`
  (`char user[64] = "user";`).
- **Colour scheme**: edit the `COL_*` defines in `src/kernel/kernel.h`
  and the `gfx_clear(COL_TEAL)` calls.
- **Splash logo**: edit the `logo[]` array in `src/kernel/kernel.c`.
- **More syscalls**: add a number to the enum in
  `src/kernel/syscall.c` and a case in `syscall_dispatch`.
- **More shell commands**: add a `cmd_*` in `src/kernel/shell.c` and
  wire it up in `run_command`.
- **More seeded files**: extend `fs_init` in `src/kernel/fs.c`.

## Running in Proxmox

`smolos.iso` is a standard BIOS-bootable ISO and works fine on Proxmox
VE. Same setup as the original SmolOS — SeaBIOS, no UEFI, IDE CD,
256 MiB RAM, no network needed.

## Licence

MIT — do whatever you want with it.

## Credits

Built by Oliver, with bootloader help from
[wiki.osdev.org](https://wiki.osdev.org). VBE info-block layout is
defined in the VESA BIOS Extensions 3.0 spec.
