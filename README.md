# SmolOS — Desktop Edition v5.5 (classic-XP-style) and Server Edition v5.7

A small but real custom 64-bit x86 operating system that boots from
BIOS into a graphical desktop with a working window manager, mouse,
persistent on-disk storage, and ~30 built-in apps and games. v3.0
reskins the whole desktop in the style of an early-2000s "Luna"
desktop: a photo wallpaper of green hills under a blue sky (a **CC0
photo**, see `assets/README.md` — not Microsoft's copyrighted
"Bliss"), blue rounded title bars with a red close button, a blue
gradient taskbar with a green **start** button and a light-blue tray
clock, a two-column Start menu with a user picture, a "Welcome"
login screen, beige dialog faces and a proper blue screen on panic.
All icons are drawn procedurally by `tools/gen_icons.py`; nothing is
copied from any commercial OS. v3.0 also ships a large reliability
sweep (scheduler, syscall gate, RTC, ATA, SmolFS, window manager and
~40 app-level fixes — see `versions/v3.0/changes.md` and
`STABILITY.md`). v3.1 hardens the network path (ARP/IPv4/ICMP/UDP/
DHCP/DNS parsers fuzzed under ASan/UBSan, ARP-poisoning resistance, DNS
reply validation, DHCP lease/NAK handling — see `STABILITY.md`) ahead
of TCP, SMB and browser work. v3.2 replaces the never-freeing bump
heap with a real allocator (size-class free lists, guard zones,
poisoning, leak counters, `heap` shell command; closing Paint now
returns its 576 KiB) — the first of the "proper OS" milestones before
user-space processes and a libc. v3.3 turns the ISO into a real
installer: boot it with an empty IDE disk and Setup partitions the
disk, writes the verified boot code and kernel, formats SmolFS and
reboots into a first-start account screen (see
`versions/v3.3/changes.md`). v4.0 moves the applications out of the
kernel: twenty programs run as ring-3 processes in their own address
spaces, loaded from an ELF app pack, drawing into shared back-buffers
and talking to the kernel through 33 system calls; a crashing program
is reaped and the desktop survives (see `versions/v4.0/changes.md`).
v4.1 adds a C library (`user/libc`, `user/include`): ordinary programs
with `main(argc, argv)`, `printf`, `fgets`, `fopen`, `malloc` run as
processes with a console window; six C programs ship in the app pack,
started from the Terminal with `run <name> [args]` (see
`versions/v4.1/changes.md`). v4.2 uses any amount of RAM (32 MiB to
64 GiB). v5.0 replaces the flat file system with **FAT32** (folders,
long names, files of any size, readable by other systems) behind a VFS
with real file descriptors, and adds **TCP/IP with sockets**, a web
server for `C:\www`, an NTP client and a Control Panel page where every
network service is off until switched on (see
`versions/v5.0/changes.md`). v5.1 adds three of those services, all off
by default: **Web Hosting** (put pages in `C:\www`, whose README.txt
says what they need; settings in Control Panel), **File Sharing**
(SMB 2.1 with NTLMv2 and signing: other computers open
`\\SMOLOS-PC\C`, never `C:\system`) and **Remote Shell** (SSH to the
Terminal's commands, with OpenSSH's own curve25519/ed25519/
chacha20-poly1305 code copied unchanged from the signed 9.9p2 release).
The servers are user-space programs; the kernel gains a ChaCha20
CSPRNG, PBKDF2 account passwords and safe process kills (see
`versions/v5.1/changes.md`). v5.2 adds a **Web Browser** (http and
https, HTML with tables, forms and PNG/JPEG/GIF pictures, downloads,
cookies; no scripts) with TLS 1.2 by **BearSSL** that checks every
certificate against Mozilla's root list, and **HTTPS web hosting**
(Web Hosting > "Also serve it securely": the same `C:\www` over TLS,
with a certificate SmolOS makes itself or one you provide); the network
stack gains a loopback path so the browser can open `http://localhost/`
(see `versions/v5.2/changes.md`). v5.3 adds **file transfer over SSH**:
`sftp` and `scp` (also the classic `scp -O`) copy files to and from
SmolOS with the Remote Shell login, never reaching `C:\system` (see
`versions/v5.3/changes.md`). v5.4 adds **user accounts**: several
accounts (Administrator or Standard user) with their own folders
`C:\Users\<name>`, a Welcome screen with Log Off, Control Panel >
User Accounts, and permissions **checked by the kernel** on every file
access, for the desktop, the Terminal, programs, SSH/SFTP/scp and file
sharing alike. The same release makes hosted web pages work in today's
browsers (module scripts, fonts, many visitors at once) and fixes what a
security check of the whole system found (see
`versions/v5.4/changes.md`). v5.5 adds the **Server Edition**: a VM you
set up from a web browser, the way a new Synology is set up with DSM —
start it, open the address its screen shows (or `http://smolos.local:5000`),
create the first Administrator, and a DSM-like desktop in the browser
controls the whole machine (accounts, network, services, files, logs,
a terminal, updates, power, storage). It also answers Proxmox as a VM
should: the ACPI power button, the QEMU guest agent, a serial console,
a fallback address without DHCP, and C: growing into a disk that was
made bigger (see "Server Edition" below and `versions/server-v5.5/`;
the desktop's side of v5.5 is in `versions/v5.5/changes.md`).
**Proxmox/QEMU-only** — see `versions/v5.5/proxmox.md` (desktop) and
`versions/server-v5.7/proxmox.md` (server). **server-v5.6** (the Server
Edition only) runs on up to 8 cores and manages memory the way a server
should: a disk cache, programs that share their code and get memory
when they touch it, and an encrypted swap file (see
`versions/server-v5.6/`). **server-v5.7** starts from SATA disks too,
mounts more disks as volumes under `C:\Volumes`, uses exFAT (C: on new
servers, and new volumes), keeps a write cache in memory, and runs VM
Station's Linux virtual machines on Intel VT-x as well as AMD-V (see
`versions/server-v5.7/` and `docs/STORAGE.md`).

This started as a teal splash screen and a fake Win98 desktop. It is
now a full(ish) toy OS:

- **Bootloader** — two stages, BIOS INT 13h LBA reads from a 512-byte
  IDE disk or a 2048-byte El Torito CD (boot info table, sector-size
  aware, 2048-aligned layout), VESA linear framebuffer mode set,
  identity-mapped 4 GiB long-mode entry.
- **Processes** — `proc.c` / `vmm.c` / `syscall.c`: ELF64 programs from
  the app pack run in ring 3 with private page tables, a brk heap, a
  guarded stack, saved FPU state, an event queue and kernel-mapped
  window back-buffers; faults end the process, not the system. The user
  runtime in `user/lib/` re-implements the kernel's gfx/wm API so
  `user/apps/*.c` are the old in-kernel apps, unchanged.
- **Installer** — `setup.c`: blue text-mode Setup run from the CD;
  partition table, MBR/stage2/kernel written from the CRC-verified
  in-memory copies with read-back, SmolFS format + seed docs, repair
  mode, first-boot account (computer name, user, password checked at
  login).
- **Memory** — 4 KiB-frame bitmap PMM over **1 GiB** of RAM; kernel
  heap (`kheap.c`) with 16 size-class free lists in 64 KiB arenas,
  large blocks straight from the PMM, 32-byte headers with address-keyed
  guards, 0xDD poison on free, per-class and per-caller leak counters,
  double-free / overflow / write-after-free detection (`heap` in the
  shell, `[kwd]` heartbeat on serial).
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
- **System calls** — `INT 0x80`, 18 calls (exit, write, read, getpid,
  yield, sleep, fsread, fswrite, fslist, time, puts_gfx, beep,
  rtc_now, rand, power_off, reboot, disk_info).
- **CPU identification** — CPUID vendor + brand + feature bits
  (SSE/SSE2/AVX/RDRAND/Hypervisor).
- **CMOS RTC** — real wall-clock date and time, drives the taskbar
  clock and the Clock app.
- **PCI bus enumeration** — mechanism #1 walk of every bus/slot/fn,
  classified by class code and vendor table.
- **ATA PIO disk driver** — IDENTIFY + 28-bit LBA reads/writes against
  the primary IDE master.
- **FAT32 file system** (v5.0) — partition 1 of the disk (type 0x0C,
  from 3 MiB to the end), with folders, long names, files of any size
  and timestamps, readable by Linux and Windows (`mount -o
  loop,offset=$((6144*512))`). A VFS gives processes real file
  descriptors, a working directory and 14 file syscalls; the classic
  `fs_*` API is layered on top so the older apps keep working. Falls
  back to a RAM disk when no disk is found. Disk images ship as
  **16 MiB** with a DOS MBR partition table at sector 0.
- **TCP/IP** (v5.0) — a full TCP with retransmission and sockets for
  programs, an HTTP server for `C:\www`, an NTP client; each service
  has a switch in Control Panel > Services and is off by default.
- **Network services** (v5.1) — Web Hosting (`C:\www`, `site.cfg`,
  request log), File Sharing (`smbd`: SMB 2.0.2/2.1, NTLMv2 only,
  HMAC-SHA256 signing, srvsvc share list, read-only option) and Remote
  Shell (`sshd`: curve25519-sha256, ssh-ed25519, chacha20-poly1305 with
  strict KEX, password or key logins, the Terminal's commands; since
  v5.3 also SFTP and scp file transfer). Both
  servers are ring-3 programs in `user/daemons/` sharing a small
  platform layer that also builds on Linux for testing
  (`tools/daemon_host.c`).
- **User accounts** (v5.4) — `src/kernel/users.c` (accounts in
  `C:\system\users.cfg`: PBKDF2-SHA256 passwords, a CRC line, crash-safe
  copies), `acc.c` (the path rules, pure code, fuzzed on Linux),
  `session.c` / `logon.c` (Welcome screen, Log Off), `app_users.c`
  (Control Panel > User Accounts). Every task carries a user; `vfs.c`
  checks each file operation. Homes are `C:\Users\<name>`;
  `C:\Users\Public` is shared; `C:\system` is for Administrators, and
  passwords and private keys are for the system only.
- **Web Browser** (v5.2) — `user/browser/`: HTTP/1.1 (keep-alive,
  chunked, gzip, redirects, cookies), TLS 1.2 through BearSSL
  (`lib/bearssl`, Mozilla roots in `lib/certs`, your own in
  `C:\system\certs`), an HTML parser and a layout engine for text,
  lists, tables and forms, pictures by stb_image (`lib/stb`),
  downloads to `C:\Users\<name>\Downloads`. Its network and parsing code also builds
  on Linux and was fuzzed there (`tools/test_browser.sh`).
- **HTTPS hosting** (v5.2) — `user/daemons/httpsd`: `C:\www` over TLS
  1.2 (ECDHE + AES-GCM / ChaCha20-Poly1305 only), a self-made P-256
  certificate or yours from `C:\system\https`; service `https`, off by
  default.
- **PC speaker driver** — PIT channel 2 square-wave tones for `beep`
  and the Music Box keyboard piano.
- **Random number generator** (v5.1) — OpenBSD's arc4random design:
  ChaCha20 with fast key erasure over a SHA-512 entropy pool fed by
  TSC jitter at boot, interrupt timing and RDRAND; `SYS_GETRANDOM` for
  programs.
- **Power management** — ACPI shutdown via QEMU/Bochs/VBox vendor
  ports, plus 8042 keyboard-controller reset for restart. Wired into
  the Start menu.
- **PS/2 mouse + software cursor** — 12x19 sprite, save-under blit so
  the cursor repaints over everything without a back buffer.
- **Window manager** — chrome (gradient title bars, min/max/close),
  drag-to-move, drag-bottom-right-to-resize, focus Z-order, taskbar
  pills, paint/key/mouse/timer/close events. ~30 apps.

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
    mem.c                 PMM (frame bitmap, contiguous runs)
    kheap.c / kheap.h     kernel heap (size classes, guards, leak stats)
    setup.c               installer (CD boot) + first-boot account / login check
    proc.c                processes: ELF loader, spawn/exit/wait/kill, events, user windows
    vmm.c                 per-process address spaces
    syscall.c             INT 0x80 dispatcher (include/smolos/abi.h)
    pak.c / atapi.c       app pack loader (disk or CD)
  user/lib/               user runtime: crt0, syscalls, libsmol, ugfx, uwm
  user/apps/              programs (former app_*.c): notepad, paint, games, ...
    asset_setupdocs.c     seed documents for Setup (generated from iso_root/)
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
    syscall.c             INT 0x80 dispatcher (18 calls)
    cpu.c                 CPUID vendor + brand + feature detect
    rtc.c                 CMOS RTC wall clock
    pcspk.c               PC speaker tones
    rand.c                RDRAND + xorshift RNG
    power.c               ACPI shutdown / 8042 reset
    pci.c                 PCI mech #1 enumeration
    ata.c                 ATA PIO disk driver
    fat32.c vfs.c ramfs.c FAT32 driver, virtual file system, RAM disk (v5.0)
    fs.c                  fs_* facade over the VFS
    tcp.c socket.c        TCP and sockets (v5.0)
    httpd.c ntp.c services.c  web server, NTP client, service switches (v5.0)
    shell.c               legacy text-mode shell (still on COM1)
    userblob.asm usertest.c demo ring-3 program
    stubs.c app_stubs.c   weak placeholders (replaced as apps land)

    wm.h wm.c             window manager
    desktop.c             desktop wallpaper + icon grid
    startmenu.c           XP-style two-column Start menu
    asset_wallpaper.c     generated: CC0 wallpaper + user picture (RLE)
    asset_icons.c         generated: 32/16 px icon set (RLE, alpha-keyed)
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

    app_files.c           Files (root folder listing w/ size + mtime)
    app_musicbox.c        Music Box (PC-speaker piano + tunes)
    app_pciinspect.c      PCI Inspector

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

Pick a flavour. The output filename carries the flavour so you can
tell which binary you've got at a glance.

```bash
make            # XP-style desktop. Output: build/smolos-5.0-xp.{iso,img} + smolos.{iso,img}
make desktop    # same; force-cleans first so flavour switches are safe
make pihole     # Pi-hole headless.  Output: build/smolos-pihole.{iso,img}
                # (auto-cleans the build dir before linking)
```

Produces (desktop shown; substitute `pihole` for the Pi-hole flavour):

| File                          | What it is                              |
| ----------------------------- | --------------------------------------- |
| `build/boot.bin`              | 512-byte MBR                            |
| `build/stage2.bin`            | 32 KiB stage-2 loader                   |
| `build/kernel.bin`            | Flat 64-bit kernel binary               |
| `build/smolos-5.0-xp.img`     | Raw bootable disk image (16 MiB, MBR-partitioned, hosts SmolFS) |
| `build/smolos-5.0-xp.iso`     | Installer CD (El Torito, ~0.8 MiB)      |
| `build/smolos.img` / `.iso`   | Canonical-name copies of the two above  |

The desktop build does NOT link Pi-hole code, and the Pi-hole build
does NOT link any desktop / WM / app code. Verify with
`strings build/smolos-pihole.iso | grep -i notepad` — empty output is
a clean separation.

### 3. Run in QEMU

```bash
make run        # boots the desktop .img as IDE HDD (the supported path)
make run-img    # same as `make run`
make run-cd     # boots the desktop .iso as a CD (currently broken — see below)
make run-disk   # boots ISO + attaches .img as a writeable IDE disk so
                # files on the FAT32 C: persist across reboots within the VM
make run-pihole # builds + boots the Pi-hole flavour, with hostfwd udp::5353-:53
```

**Why `make run` uses the .img and not the .iso:** under QEMU/SeaBIOS's
no-emulation El Torito CD path, the BIOS exposes the boot drive with
2048-byte sectors and our boot file lives at CD-LBA 34, not LBA 0. Stage1
can't reliably re-read stage2/kernel from that layout, so CD boot lands
in BIOS-area garbage. The IDE path uses 512-byte sectors and matches the
on-disk layout exactly. See `src/boot/boot.asm` for details.

You should see:

1. `SmolOS booting...` from the BIOS console (real mode).
2. Black boot splash: the SmolOS name plus sliding blue progress blocks.
3. The blue "Welcome" screen. Until you make accounts there is one,
   `user` (an Administrator without a password): press **Enter**. With
   several accounts, click yours (or use Up/Down), type its password and
   press **Enter**.
4. The Welcome / Tour wizard auto-opens — flip through the pages or
   click Skip to dismiss.
5. The desktop: hills wallpaper, icon column, green **start** button
   at the bottom-left, taskbar with running-window buttons and a live
   12-hour clock in the tray.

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
- **Host a web site** (v5.1) — Control Panel > Web Hosting: tick "Host
  this web site", put your pages in `C:\www` (its README.txt says what
  a site needs), browse to `http://<SmolOS address>/`.
- **Make accounts** (v5.4) — Control Panel > User Accounts: Add user
  (Administrator or Standard user), Remove, Change type, Set password,
  Sharing password. Each account gets `C:\Users\<name>`; Start > Log
  Off returns to the Welcome screen.
- **Share your files** (v5.1) — Control Panel > File Sharing: tick
  "Share drive C:", give your account a sharing password (Control Panel
  > User Accounts > Sharing password), then on another computer open
  `\\SMOLOS-PC\C` (Windows) or `smb://<address>/C` (macOS, Linux) and
  log on with your user name and that password. Each person sees what
  their account may see.
- **Log in remotely** (v5.1) — Control Panel > Remote Shell: set the
  account password, tick "Allow remote logins", then `ssh
  <user>@<address>` from another computer; compare the host key
  fingerprint shown on the page the first time.
- **Copy files over SSH** (v5.3) — with Remote Shell on: `sftp
  <user>@<address>` (put, get, ls, mkdir, rename, rm, reput/reget) or
  `scp file <user>@<address>:/Users/<user>/Documents/`; `/` is `C:\`
  and sftp starts in your own folder (v5.4). Keys go into
  `C:\Users\<user>\.ssh\authorized_keys`.
- **Browse the web** (v5.2) — Start > Web Browser (or the desktop
  icon): type an address, a file such as `C:\www\index.html`, or words
  to search for. The padlock is green on a verified https site; click
  it for the certificate. Right-click a link to save it.
- **Host it securely** (v5.2) — Control Panel > Web Hosting: tick "Also
  serve it securely", then open `https://<SmolOS address>/`. Browsers
  warn the first time (the certificate is made by SmolOS): compare the
  SHA-256 fingerprint they show with the one on the page.

## Apps & games

| Productivity        | Games           | System            |
| ------------------- | --------------- | ----------------- |
| Notepad             | Minesweeper     | Explorer          |
| WordPad             | Solitaire       | Files (FAT32)     |
| Paint               | Tetris          | Recycle Bin       |
| Calculator          | Snake           | Network           |
| Charmap             | Reversi         | Find              |
| Image Viewer        | Pong            | Control Panel     |
| Volume Control      | Tic-Tac-Toe     | Display Properties|
| Clock + Calendar    | Breakout        | About SmolOS      |
| Music Box           | Memory Match    | Run...            |
| Terminal            | Maze            | Help              |
| MS-DOS Prompt       | Game of Life    | Task Manager      |
| System Monitor      |                 | System Info       |
|                     |                 | PCI Inspector     |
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
   - INT 13h LBA reads kernel sectors to 0x10000 (low buffer; 8 chunks
     of 64 KiB) — BIOS calls can only reach <1 MiB
   - verifies the SMOLKERN boot-header magic + version (panics if bad)
   - INT 10h AX=4F02h sets a VESA linear-framebuffer mode
   - writes a boot_info_t struct to 0x9000
   - enters 32-bit protected mode, verifies CRC32 of the kernel image,
     copies it from the low buffer to its real load address (0x100000),
     builds a 4-level page table at 0x1000..0x6FFF (identity-mapped
     4 GiB, 2 MiB huge pages)
   - loads a long-mode GDT, enables PAE+LME+PG, far-jumps into 64-bit
   - mov rdi, 0x9000 ; jmp <header.entry_addr> (kernel at >= 1 MiB)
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

- **Accounts**: Control Panel > User Accounts (v5.4); the Welcome
  screen is `src/kernel/logon.c`.
- **Wallpaper**: drop a new photo in `assets/`, point
  `tools/gen_wallpaper.py` at it and rerun it (needs Pillow); it
  regenerates `src/kernel/asset_wallpaper.c`. `desktop.c` upscales the
  512x384 asset to the framebuffer at boot.
- **Icons**: edit the drawing functions in `tools/gen_icons.py` and rerun
  it to regenerate `src/kernel/asset_icons.c`.
- **Theme colours**: the `COL_XP_*` palette at the top of
  `src/kernel/kernel.h`.
- **Add an app**: write `app_foo.c` exposing `foo_launch()`, register
  it in `apps.c`, add an entry in `startmenu.c`.
- **Add a syscall**: extend the enum + switch in `syscall.c`.
- **Add a kernel driver**: drop a `foo.c` in `src/kernel/`, expose
  `foo_init()` in `kernel.h`, call it from `kmain()` in `kernel.c`.

## Persistent storage

When SmolOS is booted with a writeable IDE disk attached (e.g.
`make run-disk` or any QEMU command that wraps the flavour's `.img`
in an `if=ide` drive), it mounts the FAT32 partition as `C:`:

- the MBR's first partition entry (type 0x0C) says where it is; the
  shipped image and Setup put it at LBA 6144 (3 MiB) and let it run to
  the end of the disk,
- the app pack lives before it at LBA 2048 (location in the MBR at
  offsets 438/442),
- the starter tree is `Documents\`, `Docs\` (the .TXT docs), `www\`
  (`index.html` for the web server), `system\` (`setup.cfg`,
  `services.cfg`), `VERSION.TXT`, `welcome.txt`, `motd.txt`.

Anything you write through Notepad, Explorer, the Terminal or a C
program's `fopen` survives reboots, and the image can be mounted on the
host: `sudo mount -o loop,offset=$((6144*512)) build/smolos.img /mnt`
or inspected with `python3 tools/fatls.py build/smolos.img 6144`.
Without a disk, `C:` is a 16 MiB RAM disk.

## Running in Proxmox

Both `smolos-ubuntu-v1.1.iso` (desktop) and `smolos-pihole-v1.1.iso`
(headless DNS) are standard BIOS-bootable ISOs. SeaBIOS, no UEFI,
IDE CD. **v1.1 minimum spec**: 1 GiB RAM, **16 MiB** host disk
(was 32 GiB on v1.0 — the shipped image is now exactly 16 MiB and
the MBR partition table reflects that). The `.img` carries a real
DOS partition entry (type 0xDA covering sectors 2048..32767) so
`fdisk -l` and `parted` recognise it instead of complaining about
"unpartitioned" raw bytes. **Both flavours are Proxmox/QEMU only**
— the bootloader assumes 512-byte IDE sectors and the kernel only
knows the QEMU `virtio-net-pci` NIC. There is no real-hardware
build path; v0.x is the closest substitute (no networking) at your
own risk.

## Running in Oracle VirtualBox

SmolOS also boots in **Oracle VirtualBox** — it just needs the same
legacy-PC devices any BIOS hypervisor exposes. VirtualBox can't attach
a raw `.img` directly, so convert the shipped image to a VDI once and
attach it to an **IDE** controller:

```bash
# Convert the raw disk image (any version works; v2.3 shown).
VBoxManage convertfromraw versions/v2.3/smolos-ubuntu-v2.3.img \
    "$HOME/SmolOS-v2.3.vdi" --format VDI

# Create a 64-bit, BIOS VM with 1 GiB RAM and PS/2 input.
VBoxManage createvm --name SmolOS-v2.3 --ostype Other_64 --register
VBoxManage modifyvm SmolOS-v2.3 --firmware bios --memory 1024 \
    --longmode on --graphicscontroller vboxvga --vram 16 \
    --mouse ps2 --keyboard ps2 --boot1 disk
VBoxManage modifyvm SmolOS-v2.3 --nic1 nat --nictype1 virtio   # optional: Network app

# Attach the VDI as the IDE primary master and boot.
VBoxManage storagectl SmolOS-v2.3 --name IDE --add ide --controller PIIX4 --bootable on
VBoxManage storageattach SmolOS-v2.3 --storagectl IDE \
    --port 0 --device 0 --type hdd --medium "$HOME/SmolOS-v2.3.vdi"
VBoxManage startvm SmolOS-v2.3
```

Key settings: **BIOS (not EFI)**, disk on **IDE** (not SATA — the ATA
driver only talks to the primary IDE master), **PS/2 Mouse** (not USB
Tablet), **VBoxVGA** for VESA modes, and **1 GiB RAM** minimum. Boot
the `.img`/VDI as a hard disk, **not** the `.iso` as a CD (the El Torito
2048-byte-sector CD path is unreliable). Full GUI walkthrough,
per-setting rationale, and troubleshooting are in **[`VIRTUALBOX.md`](VIRTUALBOX.md)**.

## Three flavours, one unified kernel

SmolOS ships in **three distinct flavour lines**, all built from the
single unified kernel tree under `src/`. A build flag picks which
flavour comes out; the resulting system is *completely* that flavour
(no mixed chrome, no leftover code paths from another flavour
reachable at runtime).

| Line             | Folder prefix          | What it boots into             | Build command  |
| ---------------- | ---------------------- | ------------------------------ | -------------- |
| Win98 desktop    | `versions/v0.MINOR/`   | Win98-flavoured WM, ~30 apps   | (legacy, see v0.x snapshots) |
| Ubuntu desktop   | `versions/v1.MINOR/`, `v2.MINOR/` | Ubuntu-flavoured WM, ~30 apps | (legacy, see v1.x/v2.x snapshots) |
| XP-style desktop | `versions/v3.MINOR/`   | Luna-inspired WM, ~30 apps     | `make` / `make desktop` |
| Server (v5.5 on) | `versions/server-vX.Y/`| Status page; set up and run from a web browser | `make BUILD=build-server SERVER=1` |
| Pi-hole headless | `versions/pihole-vX.Y/`| DNS sinkhole status panel      | `make PIHOLE=1`|

Each version folder contains exactly one flavour — never a mix.
`versions/AGENTS.md` and `versions/VERSIONS.md` cover the rules and
the release workflow.

## Server Edition (v5.5, v5.6, v5.7)

The same kernel and programs as the desktop, built as a server that is
set up and run from a web browser (`make BUILD=build-server SERVER=1`
makes `build-server/smolos-5.7-server.img` and the update file
`smolos-5.7-server.sup`).

**v5.6: several cores and memory.** Up to 8 cores: core 0 runs the
kernel, core 1 the network, and the programs and services run on the
other cores, each at home on a core by its role; an idle core helps a
busy one. Control Panel > Hardware & Power > Processor (or `cpu` in the
Terminal) shows the cores and changes them (fewer cores, cores kept free
for virtual machines, a program pinned to a core); with one core it
works as v5.5. Memory nobody uses holds a disk cache; programs share
their code and get memory when they touch it; `free()` gives memory
back; on a disk with room an encrypted swap file takes the least used
pages when memory is short. Info Center shows Processor and Memory.
Details and measurements: `versions/server-v5.6/changes.md`.

**v5.7: disks, exFAT, a write cache, Intel.** The server starts from an
IDE or a SATA disk (Proxmox's SATA bus, or the q35 machine) of up to
2 TiB. Every other disk added to the VM can hold a volume, shown as
`C:\Volumes\<name>`: Storage Manager creates (exFAT or FAT32), ejects,
mounts, renames, checks and erases them. C: of a new server is exFAT
(files over 4 GiB; Windows, macOS and Linux read it); Convert C: to
exFAT changes an existing server's at the next restart. Writes to exFAT
volumes wait in memory for at most 5 seconds and go to the disk
together, in order; a volume cut off by a power failure is checked and
repaired at the next start. VM Station runs Linux VMs on Intel VT-x
too (tested in the Bochs emulator; not yet on a real Intel processor).
Details: `docs/STORAGE.md`, `docs/VM_STATION.md` and
`versions/server-v5.7/changes.md`.

**In Proxmox:** create a VM with SeaBIOS, 1 GiB RAM, the image as an
**IDE** or **SATA** disk (import it, then resize the disk to what you
want: C: grows to fill it at the first start), a **VirtIO** network
card, more disks if you want volumes on them, and
optionally a serial port and Options > QEMU Guest Agent. Start it. The
VM screen shows where to go:

    Set up this server in a web browser:
    http://192.168.1.57:5000
    http://smolos.local:5000

No DHCP server on the network? After a minute the server takes
`192.168.1.250/24` and says so on the screen. The first visitor sets it
up (a DSM-like wizard: welcome, the Administrator account, updates,
recommended packages); afterwards the web admin is HTTPS only on port
5001, for Administrators, with a certificate the server makes for
itself (compare the fingerprint in Control Panel > Security).

**In the browser:** a desktop with a top bar, a main menu, windows and
widgets, and the apps

- **Control Panel** — User & Group, File Services (SMB), Terminal & SSH
  (and the serial console), Network (DHCP / fixed address, fallback,
  mDNS), Security (certificate, ping), Login Portal (ports, redirect,
  session time, sign-in attempts), Regional Options (time zone, NTP,
  the clock), Hardware & Power (the desktop on the VM screen, the guest
  agent, restart, shut down), Update & Restore (upload an update file;
  export / import the settings), Web Station, Info Center;
- **File Station** (upload with progress, download, copy, move, rename,
  delete, as the signed-in account), **Terminal** (the SmolOS
  Terminal's commands), **Resource Monitor** (live CPU, memory,
  network and disk), **Log Center**, **Package Center** (the built-in
  services, all off until you run them), **Storage Manager** (C:,
  Expand C: after the disk was made bigger, Convert C: to exFAT, the
  volumes and disks, the memory cache), **VM Station** and **Container
  Manager** (Linux VMs and Docker containers on cores kept free for
  them, AMD-V or Intel VT-x: `docs/VM_STATION.md`), **Help**.

**As a VM:** Proxmox's Shutdown presses the ACPI power button (a clean
shutdown); with the guest agent on, Proxmox shows the server's address,
shuts it down through the agent and freezes the disk around backups;
the serial console (Proxmox: add a serial port, then Console >
xterm.js) signs Administrators in to the Terminal's commands.

**Updates** come as a file you upload in Update & Restore: the server
checks it (SHA-256 of every part, the edition, the kernel's and the
programs' own checksums), asks, writes it with read-back, and restarts.
Update files are not signed; take a VM snapshot first.

**Security check:** before release the new code was read again for
security problems (the owner asked). What it found and fixed (forged
log lines, a guest-agent freeze that could leave C: frozen, mDNS name
take-over, a time client that took any packet, one big copy holding
up every shell, the sign-in cookie) is in `STABILITY.md` and
`versions/server-v5.5/changes.md`.

What is not there yet: SCSI and VirtIO Block disks (use IDE or SATA),
disks bigger than 2 TiB, scheduled backups, your own packages. Tested in
Chromium.

## Pi-hole Edition

The headless DNS-sinkhole flavour. Same kernel, same boot loader,
same Proxmox VM spec as the desktop editions, but the framebuffer
boots straight into a status panel and a UDP/53 responder — no
login, no WM, no apps.

```bash
make PIHOLE=1            # build the Pi-hole edition ISO + IMG
make run-pihole          # boot it under QEMU with hostfwd udp::5353-:53
```

The shipped binary lives in `versions/pihole-v1.1/` and has its own
`README.md`, `proxmox.md`, `specs.md`, `BUILD.md`, and `changes.md`
— exactly like the desktop releases.

The Pi-hole edition:

- Listens on UDP/53, suffix-matches every A/AAAA query against an
  in-memory blocklist of **30 007 ad-tech / telemetry domains**
  (sourced from
  [StevenBlack/hosts](https://github.com/StevenBlack/hosts) at build
  time by `scripts/gen_blocklist.py`, suffix-deduped, baked into the
  kernel binary as a flat NUL-separated `.rodata` blob). v1.0 had
  a 43-entry hardcoded list; v1.1 raises that ~700×.
- Synthesises `0.0.0.0` / `::` (TTL 60) for blocked queries; forwards
  everything else to the upstream resolver learned via DHCP and
  relays the reply verbatim back to the client.
- Falls back to NXDOMAIN on a 3 s upstream timeout.
- Is hardened for unattended operation: bounded forward table, no
  allocator on the hot path, strict DNS-parser bounds checks,
  passive ARP learning so first replies don't drop, and a watchdog
  task that auto-reboots the VM if the main loop stalls > 30 s.

See `versions/pihole-v1.1/README.md` for the full description and
`versions/VERSIONS.md` for the parallel-versioning scheme.

## Licence

MIT — do whatever you want with it.

## Credits

Built by Oliver, with bootloader help from
[wiki.osdev.org](https://wiki.osdev.org). VBE info-block layout is
defined in the VESA BIOS Extensions 3.0 spec.

Wallpaper: *Rolling hills (Unsplash)* by Bruno Soares, CC0 1.0, via
[Wikimedia Commons](https://commons.wikimedia.org/wiki/File:Rolling_hills_(Unsplash).jpg).
The look is an homage to the classic early-2000s desktop; SmolOS is
not affiliated with Microsoft and ships none of its artwork.

Third-party code, copied unchanged: OpenSSH 9.9p2 cryptography
(`lib/crypto/openssh`, ISC/BSD/public domain), BearSSL by Thomas Pornin
(`lib/bearssl`, MIT), stb_image by Sean Barrett (`lib/stb`, public
domain / MIT), Mozilla's CA certificate list as published by the curl
project (`lib/certs/cacert.pem`, MPL 2.0 data).
