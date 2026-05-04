# SmolOS v1.3 — changes vs v1.2

A focused **9-priority release** organised one commit per priority.
On-disk SmolFS layout is unchanged (v1.2 disks mount in v1.3 and vice
versa). All changes are kernel-only — the Pi-hole flavour ships an
equivalent rollup as `pihole-v1.3` from the same source tree.

## P1. BIOS E820 memory map  (`src/boot/stage2.asm`, `src/kernel/mem.c`, `src/kernel/kernel.h`)

stage2's new `do_e820` walks INT 15h EAX=E820h before VESA setup and
writes up to 32 entries (24 bytes each, ACPI 3.0+ layout) into a
fixed buffer at 0x9100. Both `setup_vesa` and `setup_text_mode`
publish that buffer's address + entry count into the boot_info struct
at offsets +28/+32.

Kernel side: `boot_info_t` grows `mmap_addr` / `mmap_count`. New
`mmap_entry_t` mirrors the BIOS record. `pmm_init` now starts with
**every** bit in `[PMM_BASE..PMM_LIMIT)` reserved and `free_count = 0`.
`pmm_consume_e820` walks the BIOS map and frees only frames the BIOS
marked type=1 usable. PCI MMIO holes / ACPI / reserved regions stay
reserved instead of being handed out to apps.

Fallback path: if the BIOS gave no map (`mmap_count == 0`) we clear
the bitmap unconditionally and assume the entire region is usable —
exactly v1.2 behaviour.

Each entry is logged at boot so an operator can see what the BIOS
reported.

## P2. Single source of truth for version  (`include/smolos/version.h`, multiple)

New header `include/smolos/version.h`:

```c
#define SMOLOS_VERSION_MAJOR 1
#define SMOLOS_VERSION_MINOR 3
#define SMOLOS_VERSION_STR   "1.3"
#define SMOLOS_BUILD_DATE    __DATE__
#define SMOLOS_VERSION_TAG   "v" SMOLOS_VERSION_STR
```

Wired into the Makefile (`-Iinclude`, ISO/IMG names now carry the
version), the boot splash, login chrome, pi-hole splash + status
panel, serial boot banner, GUI About dialog, Help text, terminal
`ver`, shell `ver`, and the seed-file content in `fs.c`. The
remaining `v1.0` / `v1.2` references in the source tree are all
historical comments documenting which release introduced a feature.

## P3. Persistence story  (`Makefile`, `tools/`)

Two new host tools (Python; no compiler dependency):

- `tools/mkfs.smolfs` writes a clean SmolFS structure into a raw image
  and seeds inodes 0..N-1 from `NAME=PATH` or `NAME:STRING` args.
  Layout matches `src/kernel/smolfs.c` exactly (super @ LBA 2048,
  128 inodes, 16384 data blocks, 50-KiB-per-file cap).
- `tools/fsck.smolfs` is read-only; verifies superblock magic, inode
  geometry, name termination, block_count cap, and refuses
  double-claimed data blocks. Exit 0 clean / 1 corrupt / 2
  not-a-SmolFS.

Makefile changes:

- ISO (`smolos.iso`) is the bootable demo CD. With no IDE disk
  attached, the kernel's `ata_init` returns no drive and SmolFS
  falls back to ramfs — boot banner + Explorer label it `ramfs
  (volatile, no disk)`. The ISO root also carries `README.TXT` /
  `VERSION.TXT` / `BOOT.TXT` / `LICENSE.TXT` / `CHANGELOG.TXT`.
- IMG (`smolos.img`) is the writable raw image. The SmolFS partition
  is now **pre-formatted on the host** via `mkfs.smolfs` and seeded
  with the v1.3 doc set + welcome.txt + motd. First boot mounts a
  populated FS instead of having the kernel do it on the fly.
- New `make smolfs-format` wipes and re-seeds the SmolFS region of
  an existing IMG, then runs fsck.
- `VERSION.TXT` is generated from `include/smolos/version.h` so it
  can never drift.
- Canonical `smolos.iso` / `smolos.img` are produced alongside the
  versioned `smolos-1.3-ubuntu.{iso,img}` for the desktop flavour.

## P4. SmolFS shell + GUI commands  (`src/kernel/shell.c`, `src/kernel/app_terminal.c`, `src/kernel/app_explorer.c`, `src/kernel/app_hexview.c` (new), `src/kernel/fs.c`)

Both the kernel terminal pane and the windowed Terminal app now
support: `dir`/`ls`, `type`/`cat`, `copy`/`cp`, `mkdir`, `rm`/`del`,
`touch`, `cd`, `pwd`, `stat`, `hexdump`. SmolFS stays flat on disk;
"directories" are a path-prefix illusion the shell tracks per session
(name suffix `/`, plus session-local `g_cwd`). Schema-compatible
with v1.2 disks.

New `app_hexview.c`: read-only window with PgUp/PgDn/Home/End
navigation through a hex+ASCII dump. Used by Explorer when a file
isn't text.

`app_explorer.c`: double-click or Enter dispatches via
`file_looks_like_text` (90% printable-ASCII-or-whitespace heuristic
over the first 256 bytes) — text files open in Notepad, binary in
HexView. Status bar shows `SmolFS on IDE disk` vs `ramfs (volatile,
no disk)`.

`fs.c` boot serial banner now uses those same labels.

## P5. Stage2 disk-failure diagnostic  (`src/boot/stage2.asm`)

When a kernel-load chunk exhausts its 3 INT 13h ext retries we now
print:

```
stage2: disk read failed
  drive  = 0xNN
  lba    = NNNNNNNN
  count  = NN
  ah     = 0xNN
  retry  = N/3
```

before halting, instead of just the AH status byte. The retry count
is tracked in a new memory variable so the diag shows which attempt
was the last to fail. New helpers: `print_char` (single char via
teletype + dbg port) and `print_dec32` (32-bit unsigned decimal via
pushed-digit replay; uses NASM's auto-prefixed `div ecx` in 16-bit
mode).

## P6. Text-mode VGA fallback  (`src/boot/stage2.asm`, `src/kernel/tcon.c` (new), `src/kernel/tshell.c` (new), `src/kernel/gfx.c`, `src/kernel/kernel.c`)

stage2: when every candidate VBE mode fails, instead of halting we
fall through to `setup_text_mode` — INT 10h AX=0x0003 sets 80x25
16-colour text mode and the boot info gets `fb_addr = 0xB8000`,
`width = 80`, `height = 25`, `pitch = 160`, `bpp = 0`,
`flags = BOOT_FLAG_TEXT_ONLY (1)`.

Kernel: `boot_info_t` grows a `flags` field (replaces the unused
`reserved` slot at the same offset). `gfx_init` notices
`BOOT_FLAG_TEXT_ONLY` and records the state without touching the
framebuffer; `gfx_w` / `gfx_h` return 0 so every existing `if (W &&
H)` guard in the codebase already skips the graphics path.

New module `tcon.c` speaks to 0xB8000 directly (putc, puts, clear,
hardware cursor). New module `tshell.c` is a polled-keyboard
recovery shell with `help / clear / ls / cat / rm / touch / ver /
free / ps / date / reboot / shutdown`.

`kmain` branches on `boot_text_only()` to skip splash + login
(auto-login as `user`), to skip `pmm_reserve_range` of the FB, and —
before `sched_init` — to run `text_shell_run` on the boot stack
instead of bringing up the scheduler. WM is never spawned in text
mode.

## P7. Kernel panic with register dump  (`src/kernel/panic.c`, `src/kernel/isr.c`, `src/kernel/kernel.h`, `Makefile`)

`panic` is now a macro that stamps `__FILE__`/`__LINE__` at every
call site. The actual function `panic_at` captures live regs via
inline asm; `isr.c` calls a new `panic_from_exception` that uses the
saved `isr_frame_t` instead, so an exception dump shows the values
at the fault rather than `panic_at`'s own frame.

The dump (rendered to serial + kprintf + screen) covers:

- panic message + `file:line`
- RAX..R15, RBP, RSP, RIP, RFLAGS, CR0/CR2/CR3/CR4, CS/SS
- exception vector + error code (when applicable)
- 16 bytes at RIP if mapped (sub-4-GiB heuristic; stage2 identity-
  maps the first 4 GiB)
- backtrace via RBP unwind (`-fno-omit-frame-pointer` added so the
  walk is meaningful), with a top-16-qwords-of-RSP fallback marking
  code-looking entries (>= 0x100000 < 0x40000000)
- `system halted - press Ctrl+Alt+Del to reboot`

Both the VESA framebuffer renderer and the v1.3 text-mode tcon are
supported, dispatched by `boot_text_only()`.

Ctrl+Alt+Del actually works: panic spin-polls the PS/2 data port
directly (bypassing the IRQ infra, which may itself be the casualty)
and calls `power_reboot()` on Ctrl+Alt+Del or Ctrl+Alt+NumDel.

`isr_frame_t` moved from `isr.c` to `kernel.h` so panic.c can render
it; `irq.c` / `stubs.c` / `syscall.c` lost their duplicate copies.

## P8. Drop misleading branding  (`src/kernel/app_dosprompt.c`, `src/kernel/startmenu.c`, `src/kernel/kernel.c`, `src/kernel/app_tour.c`, `src/kernel/smolfs.c`, `src/kernel/app_dialogs.c`, `src/kernel/app_sysinfo.c`)

- DOSPrompt: rename window title `MS-DOS Prompt` → `Command Prompt`;
  drop `Microsoft(R) SmolDOS` header and `(C)Copyright Oliver
  1985-2026.` tagline. Banner now reads `SmolOS Command Prompt
  [Version <X>]` / `(C) 2026 Oliver`. `ver` command updated to match.
- Start menu: `MS-DOS Prompt` → `Command Prompt` (registry id stays
  `DOSPrompt`).
- Login: explicit `(demo build - any password accepted)` so nobody
  mistakes the unauthenticated greeter for an authentication
  boundary.
- `smolfs.c`: drop the `32 GiB host disk minimum spec` historical
  note.
- `app_tour.c`: drop `Tour Ubuntu Edition` / `Ubuntu-style operating
  system` wording; rename to `Welcome Tour`. Update games-page text
  to say `Command Prompt`.
- About dialog body now mentions `Ubuntu-inspired theme; not
  affiliated with Canonical`.
- `app_sysinfo.c`: `Operating System: SmolOS - Persistent Edition`
  → version-macro driven `Operating System: SmolOS Desktop Edition v1.3`.

## P9. Docs in the ISO root  (`iso_root/`, `Makefile`)

`iso_root/` is now copied into the El Torito ISO and seeded into the
SmolFS area of `smolos.img`:

- `README.TXT`     orientation, ISO vs IMG distinction
- `VERSION.TXT`    generated at build time from `version.h` + `date -u`
- `BOOT.TXT`       QEMU + VirtualBox commands for both artefacts,
                   plus VESA-fallback recovery and the stage2 disk
                   diag format
- `LICENSE.TXT`    MIT
- `CHANGELOG.TXT`  per-priority summary for v1.3 + earlier history

Also: added `tshell.c` to `DESKTOP_C` so the pihole binary doesn't
link the text-mode recovery shell. Pihole has its own headless boot
path and doesn't need the recovery console.

## What does NOT change

- `src/boot/boot.asm` (stage1) is byte-for-byte identical to v1.2.
- App set, chrome, palette, syscall numbers.
- Disk image size (16 MiB), partition table, SmolFS layout, SFS
  block / inode geometry.
- Build toolchain (host gcc + nasm + xorriso + python3).
- Default username `ubuntu` for the GUI login. (Text-mode auto-login
  uses `user`.)

## Known issues remaining

- BIOS-only.
- Single CPU.
- ATA PIO is still synchronous (v1.2's wall-clock timeout still
  applies; moving to a worker / virtio-blk is a follow-up).
- No TCP.
- Requires `virtio-net-pci`.
- SMAP detected but not enforced.
- VBE 1.x BIOSes drop into the text-mode fallback (no GUI). This is
  the intended design but worth noting if you expected the desktop.
