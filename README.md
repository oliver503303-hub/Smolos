# SmolOS

A tiny custom 64-bit x86 operating system. Boots from BIOS into a VESA
linear framebuffer, shows a Windows 98-flavoured boot splash, asks for a
username/password, and drops you into a fake Win98 desktop.

This is a hobby/demo OS — there is no filesystem, no userspace, no apps.
The whole point is to be a fun, pretty, end-to-end "I wrote my own OS"
project that you can boot in QEMU or in a Proxmox VM.

## What's inside

```
src/
  boot/
    boot.asm       Stage 1 bootloader (MBR, 512 bytes)
    stage2.asm     Stage 2 — sets VESA mode, enters 64-bit long mode
  kernel/
    entry.asm      64-bit kernel entry stub
    kernel.c       Splash, login, desktop
    gfx.c          Framebuffer pixels / rects / text
    kbd.c          PS/2 keyboard polling
    font.h         8x8 bitmap font (ASCII 0x20-0x7E)
    kernel.h       Shared types (boot_info_t, colors)
    linker.ld      Kernel link script
Makefile           Build pipeline (.bin -> .img -> .iso)
```

## Quick start (Linux)

### 1. Install build tools

You need `nasm`, a `x86_64-elf` cross-compiler, `xorriso`, and (for
testing) `qemu-system-x86_64`.

#### Debian / Ubuntu

```bash
sudo apt update
sudo apt install -y nasm xorriso qemu-system-x86 build-essential
```

The `x86_64-elf-gcc` cross-compiler is **not** packaged on Debian/Ubuntu.
You can either build it from source (binutils + gcc, see
[osdev wiki](https://wiki.osdev.org/GCC_Cross-Compiler)) or install the
prebuilt one from the `cross` package on some derivatives. As a quick
shortcut, you can also override the compiler in the Makefile to use the
host `gcc`, since we don't actually link against libc:

```bash
make CC=gcc LD=ld OBJCOPY=objcopy
```

This works as long as your host gcc is x86_64.

#### macOS (Homebrew)

```bash
brew install nasm xorriso qemu
brew install x86_64-elf-gcc x86_64-elf-binutils
```

### 2. Build

```bash
make
```

This produces:

| File                  | What it is                              |
| --------------------- | --------------------------------------- |
| `build/boot.bin`      | 512-byte MBR                            |
| `build/stage2.bin`    | 32 KiB stage-2 loader                   |
| `build/kernel.bin`    | Flat 64-bit kernel binary               |
| `build/smolos.img`    | Raw bootable disk image                 |
| `build/smolos.iso`    | El Torito BIOS-bootable CD image        |

### 3. Run in QEMU

```bash
make run        # boots smolos.iso from CD
make run-img    # boots smolos.img as IDE HDD
```

You should see:

1. `SmolOS booting...` from the BIOS console (real mode).
2. The screen switches to graphics mode.
3. A teal screen with the **SMOLOS** ASCII logo and a progress bar.
4. A Win98-style login dialog with `user` pre-filled. Type any password
   and press **Enter**.
5. A teal desktop with four icons, a "Welcome - SmolOS" window in the
   centre, and a Start-bar at the bottom showing your username and a clock.

## Running in Proxmox

`smolos.iso` is a standard BIOS-bootable ISO and works fine on Proxmox
VE. Steps:

### 1. Upload the ISO

In the Proxmox web UI:

- Pick your storage (e.g. `local`).
- Open the **ISO Images** tab.
- Click **Upload** and select `build/smolos.iso`.

Or upload over SSH:

```bash
scp build/smolos.iso root@PROXMOX_HOST:/var/lib/vz/template/iso/
```

### 2. Create a VM

Click **Create VM** with these settings:

| Tab         | Setting                                       |
| ----------- | --------------------------------------------- |
| General     | Any name, e.g. `smolos`                       |
| OS          | **Use CD/DVD disc image** -> `smolos.iso`. Guest OS: `Other`. |
| System      | BIOS: **SeaBIOS** (default). Machine: `i440fx` (default). Do **not** pick UEFI/OVMF. |
| Disks       | Delete the default disk (we don't need one) — or leave a tiny one, SmolOS just won't touch it. |
| CPU         | 1 socket, 1 core. Type `kvm64` is fine.       |
| Memory      | 256 MiB is plenty (SmolOS uses well under 1 MiB). |
| Network     | None / default — SmolOS has no network stack. |

### 3. Boot

Start the VM and open the **Console**. You should see the same flow as
QEMU: stage 1/2 messages, then graphics mode with the splash, login, and
Win98 desktop.

### Troubleshooting Proxmox

- **Black screen after stage 2 messages**: the BIOS rejected our VESA
  modes. Edit `src/boot/stage2.asm` and add lower-resolution modes
  (e.g. `0x111` 640x480x16) earlier in the `mode_list`, then rebuild.
- **"Stage1 disk err!"**: the BIOS doesn't support INT 13h LBA reads
  on this device. Switch the VM's CD controller to IDE.
- **VM hangs at the SeaBIOS splash**: confirm BIOS is **SeaBIOS** (not
  OVMF/UEFI) — SmolOS is BIOS-only.

## Architecture

```
[BIOS] -> sector 0 (boot.bin, MBR)
            |
            +- INT 13h LBA reads sectors 1..64 to 0x8000 (stage 2)
            +- jmp 0x0000:0x8000
                       |
                       v
[stage 2, real mode]
   - INT 13h LBA reads kernel sectors to 0x10000
   - INT 10h AX=4F02h sets a VESA linear-framebuffer mode
       (tries 1024x768x24, 800x600x24, 640x480x24/16 in order)
   - writes a boot_info_t struct to 0x9000
       { fb_addr, pitch, width, height, bpp }
   - builds a 4-level page table at 0x70000 (identity-mapped first 1 GiB
     using 2 MiB huge pages)
   - loads a 64-bit GDT, enables PAE + LME + PG, far-jumps into 64-bit
   - mov rdi, 0x9000  ;  jmp 0x10000
                       |
                       v
[kernel, 64-bit long mode]
   _start  (entry.asm) -> kmain(boot_info_t *)
       gfx_init      framebuffer setup
       draw_splash   ASCII logo + animated progress bar
       do_login      reads username/password from PS/2
       draw_desktop  taskbar, Start, icons, "Welcome" window
       hlt-loop      idle
```

## Customising

- **Username default**: edit `do_login()` in `src/kernel/kernel.c`
  (`char user[64] = "user";`).
- **Accent / colour scheme**: edit the `COL_*` defines in
  `src/kernel/kernel.h` and the `gfx_clear(COL_TEAL)` calls.
- **Splash logo**: edit the `logo[]` array in `src/kernel/kernel.c`.
- **More built-in apps**: implement them as `draw_*` functions called
  from `draw_desktop`. There's currently no event/window system — every
  redraw is a full repaint.

## Licence

MIT — do whatever you want with it.

## Credits

Built by Oliver, with bootloader help from
[wiki.osdev.org](https://wiki.osdev.org). VBE info-block layout is
defined in the VESA BIOS Extensions 3.0 spec.
