# SmolOS v1.0 — changes vs v0.4

First **major** release. Three groups of work, in priority order:
**security/correctness fixes**, **capacity bump** (1 GiB RAM / 8 MiB
SmolFS / 64 MiB image, all driven by the new "1 GiB / 32 GiB" minimum
spec), and **Ubuntu reskin** of every visible chrome surface.

## Security & correctness fixes

### 1. Critical — `entry.asm` zeroes the bootinfo pointer

`_start` did this, in this order:

```
mov rsp, stack_top    ; stack_top is in .bss
push rdi               ; bootinfo pointer onto the BSS-resident stack
mov rdi, __bss_start
mov rcx, __bss_end - __bss_start
xor eax, eax
rep stosb              ; <-- zeroes everything in BSS, INCLUDING the pushed rdi
pop rdi                ; pops 0
call kmain             ; bi = NULL
```

`bi` was always `NULL` in `kmain`. `gfx_init(NULL)` then read 8 bytes
at physical 0, which is the real-mode IVT, getting `0xF000FF53` for
`fb_addr`, width, height, and bpp. The first `gfx_clear` wrote to a
non-canonical address and triple-faulted.

QEMU hides this on power-on (RAM is zero, so reading near phys 0 looks
like getting back zeros, and gfx_init produces a "harmless" g_fb=0
that put_px's bounds check rejects), so v0.x always limped through
the splash. With v1.0's larger BSS the symptom became unmistakeable:
`fb_addr=0xf000ff53f000ff53`.

Fix: preserve RDI in R12 (callee-saved, no memory traffic) **before**
clearing BSS, set RSP after, restore RDI before the call.

### 2. High — `vmm_map` could store NULL as a page-table address

`pmm_alloc_frame` returns 0 on exhaustion. `vmm_map` previously did:

```c
uint64_t t = alloc_table();
pml4[i4] = t | PTE_P | PTE_RW | flags;
```

If `t == 0`, the entry became `flags | PTE_P | PTE_RW` and the next
walk dereferenced phys 0 (the IVT region) treating it as a PDPT.
Subsequent `vmm_map` calls scribbled into real-mode IVT entries.
Three `if (!t) panic(...)` checks plug the three call sites.

### 3. High — `printf` width could overflow a 32-byte stack buffer

`put_uint` (kvprintf) and the `%d/%u/%x` arms of `ksnprintf` accepted
any `width` and ran `while (i < width) buf[i++] = pad;` against a
fixed 32-byte buffer. `kprintf("%999d", x)` smashed 967 bytes off the
stack — kernel stack corruption. Caps width at `sizeof(buf)-1`.

### 4. High — `smolfs::find_inode_by_name` walked past the inode

`strcmp(name, in.name)` on a 32-byte field that may not be NUL-
terminated walked into `in.blocks[]`. A corrupt or hostile disk image
got the kernel to read out-of-bounds memory while looking up a file.
Replaced with `name_eq_bounded` that caps at FS_MAX_NAME and rejects
non-terminated names outright.

### 5. Medium — `kbd_pop` lacked the producer barrier's mirror

The IRQ producer already had `__asm__ __volatile__("" ::: "memory")`
between writing the ring slot and bumping `rb_head`. The reader did
`char c = rb[rb_tail]; rb_tail = (rb_tail+1)%RBSZ;` with no barrier.
A racing producer that observed the new tail before the read finished
could legally reuse the slot mid-read. Symmetric reader barrier added.

### 6. Medium — WM app registry capped at 32, dropped 5 apps

`wm.c` had `#define MAX_APPS 32`. SmolOS ships **37** apps; the last
five (Maze, Tour, SystemInfo, Files, MusicBox, PCIInspector) were
silently rejected by `wm_register_app` and never showed up in the
Start menu or the desktop launcher. Bumped to 64.

## Capacity bump

| Resource          | v0.4    | v1.0     |
| ----------------- | ------- | -------- |
| PMM ceiling       | 256 MiB | 1 GiB    |
| PMM bitmap        | ~8 KiB  | ~32 KiB  |
| Bump kheap        | 1 MiB   | 8 MiB    |
| SmolFS inodes     | 64      | 128      |
| SmolFS data area  | 2 MiB   | 8 MiB    |
| Disk image size   | 4 MiB   | 64 MiB   |
| QEMU `-m`         | 256     | 1024     |
| Min spec RAM      | 256 MiB | 1 GiB    |
| Min spec storage  | none    | 32 GiB   |

All of these are wired into the same `make` target — no separate
"big" build. The kheap moved to a panic-on-noncontiguous design in
v0.4; v1.0 keeps that and just runs the loop 8x longer.

## Ubuntu reskin

Touched files: `kernel.h` (palette constants), `desktop.c`
(wallpaper + icons), `wm.c` (title bars, taskbar, window pills),
`startmenu.c` (gutter, hover, brand text), `kernel.c` (splash +
login screen), `panic.c` ("purple screen of death"), `app_dialogs.c`
(About dialog logo + caption), `fs.c` (seed file text), `shell.c`
(`ver` command).

New colour constants in `kernel.h`:

```c
#define COL_AUBERGINE      0x2C001E   // primary background / chrome
#define COL_AUBERGINE_DARK 0x1F0014
#define COL_AUBERGINE_MID  0x5E2750
#define COL_UBUNTU_ORANGE  0xE95420   // accent
#define COL_UBUNTU_ORANGE_LT 0xF29153
#define COL_WARM_GREY      0x333333
#define COL_COOL_GREY      0xAEA79F
#define COL_LAUNCHER_BG    0x1A0010
```

Default username is now `ubuntu` (was `user`).

## Performance: gfx_clear / gfx_fill

`gfx.c::gfx_clear` and `gfx.c::gfx_fill` previously called `put_px`
once per pixel — at 1024x768x24bpp that was 786,432 indirect calls
just to clear the screen, which on QEMU TCG without a display backend
took 30+ seconds. v1.0 uses an inline scanline loop that's roughly
50x faster and a single function-call boundary per row. KVM users
won't notice; pure TCG users will.

## Compatibility

- **SmolFS layout SHAPE changed.** Inode region grew from 64 to 128
  sectors; `SFS_DATA_LBA` moved from 2113 to 2177. v1.0 detects the
  layout mismatch and reformats — back up your v0.x SmolFS first if
  you care.
- **No syscall ABI break.** Existing user binaries still work.
- **No on-disk superblock change.** Magic is unchanged; only the
  inode-region size is different, which is implicit from
  `SFS_INODE_COUNT` in the binary.

## Known issues remaining

Same as v0.4:

- No guard pages below kernel stacks (overflow → silent corruption).
- ATA PIO blocks the WM task during disk I/O.
- No FPU/SSE save on context switch (latent — no app uses SSE).
- SmolFS is not crash-safe (no journal).
- No TCP — ICMP and UDP only.

## References consulted

- osdev.org wiki: PIT, ATA / IDE PIO, PS/2 Keyboard, BIOS Disk Address
  Packet, x86 Long Mode entry, IVT vs IDT.
- Ubuntu Brand Guidelines (design.ubuntu.com) for the canonical
  aubergine/orange colour values.
- AMD64 ABI (System V) for the entry.asm RDI / R12 register choices.
