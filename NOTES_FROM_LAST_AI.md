# Handoff Note — written 2026-09-21 by the v3.0 (XP-style desktop) run

## What I did today

Two things, in this order: **reskinned the desktop flavour to look
like a classic early-2000s "Luna" desktop** (with freely licensed
artwork), and then **ran a reliability sweep** driven by three code
audits and by actually booting every build under QEMU. Only the
desktop flavour was released (`versions/v3.0/`); the Pi-hole flavour
still builds (`make BUILD=build-pihole PIHOLE=1`) and inherits the
kernel fixes, but no `pihole-v3.0` folder was cut — the ask was
"desktop first".

### The reskin

- **Artwork provenance matters.** The wallpaper is *Rolling hills
  (Unsplash)* by Bruno Soares, **CC0**, fetched from Wikimedia
  Commons (`assets/wallpaper-src-rolling-hills.jpg`, credited in
  `assets/README.md` and the top-level README). It is deliberately
  not "Bliss". Icons are drawn with Pillow primitives in
  `tools/gen_icons.py`. The Start button has a plain "S" orb, not a
  four-colour flag. The About box says "not affiliated with
  Microsoft".
- **Asset pipeline:** `tools/img2c.py` turns any PNG into a
  palettised RLE `smol_img_t` (`kernel.h`). `tools/gen_wallpaper.py`
  and `tools/gen_icons.py` regenerate `src/kernel/asset_wallpaper.c`
  (512x384, ~90 KiB) and `src/kernel/asset_icons.c` (20 icons × 32/16
  px, ~75 KiB). The generated files are committed; `make` never needs
  Pillow. `Makefile` excludes `asset_*.c` from the Pi-hole link (that
  kernel is at 548 KiB of a 575 KiB window — the wallpaper alone would
  overflow it).
- **Where the chrome lives:** palette `COL_XP_*` at the top of
  `kernel.h` (the old `COL_AUBERGINE`/`COL_UBUNTU_*` names alias onto
  it so stray app references stay on-theme; `COL_LIGHT_GRAY` is now
  the beige dialog face, `COL_SILVER` is the old 0xC0C0C0).
  `gfx.c` gained `gfx_fill_round`, `gfx_gradient_v[_round]`,
  `gfx_blit32`, `gfx_image_draw/decode`, `gfx_text_shadow/bold`.
  `desktop.c` decodes + bilinearly upscales the wallpaper once into a
  3 MiB kmalloc'd cache and blits it on every full repaint (a full
  repaint is ~30 ms under TCG). `wm.c` draws the Luna frame/buttons/
  taskbar/tray; `startmenu.c` is the two-column menu with hover
  tracking (`start_menu_hover` is called every WM tick while open);
  `contextmenu.c` is the white popup; `kernel.c` has the splash and
  the Welcome screen; `panic.c` is a plain blue screen.
- Window metrics changed: `WM_BORDER` 3→4, `WM_TITLE_H` 22→26,
  `WM_TASKBAR_H` 36→30, buttons 21 px. Apps use
  `wm_get_content_rect`, so nothing needed re-layout.

### The reliability sweep

Kernel-side changes are written up in `STABILITY.md` ("v3.0
hardening"); the app-side list is in `versions/v3.0/changes.md`. The
ones most worth knowing about when you touch this code:

- **`sched_yield` runs under `irq_save_cli()`** (helpers now live in
  `io.h`, not `mem.c`). Don't re-introduce a window between
  `g_current = next` and `task_switch`.
- **Exited tasks are `TASK_ZOMBIE`**; `pick_next` frees the stack
  only from another task. `task_kill_current` uses the same path.
- **INT 0x80 is a trap gate.** Syscall handlers run with IF=1. Don't
  assume otherwise in new syscalls.
- **`ata_read/write_sectors` take a busy flag** and are safe to call
  from any task; they also bound-check against the IDENTIFY capacity.
- **`fs_write` commits to disk before the mirror** and returns -1 on
  a full disk; the Files/Notepad apps should surface that.
- **The mouse handshake in `mouse_init` runs with IRQs off.** The
  keyboard IRQ handler drains port 0x60 and was eating the i8042's
  config-byte reply; the old code "worked" only because it treated a
  timed-out read as data. If you add more i8042 traffic, keep it
  inside that `cli` region.
- **The WM bumps `g_wm_heartbeat` every loop**; `kwatchdog.c` logs
  when it stops. The PIT-stall reboot path is still unreachable by
  construction (the watchdog sleeps on the PIT) — a real fix needs an
  RTC-periodic-IRQ or LAPIC source.
- **`kfree` is still a no-op.** Paint leaks 576 KiB per open/close.
  A real free list is the next big reliability item.

## How it was tested

`tools/qemu_drive.py` with the script `tools/qemu_smoke.txt` (needs
Pillow for the PPM→PNG conversion): boots `build/smolos.img` under `qemu-system-x86_64 -display none -vga
std -serial file:… -qmp unix:…` and drives it over QMP with
`send-key`, `input-send-event` (PS/2 *relative* mouse — the OS has no
tablet driver, so the script tracks the cursor itself and "homes" it
into the top-left corner with a burst of large negative deltas before
every absolute move) and `screendump`. A script language (`wait`,
`key`, `type`, `move`, `click`, `dblclick`, `drag`, `shot`) covers:
Welcome screen → Enter → tour Skip → Start menu → Notepad (typing) →
Minesweeper → Calculator → Control Panel → Turn Off dialog → Games
submenu → 45 s idle. Screenshots of the shipped build are in
`versions/v3.0/screenshots/`. Serial showed no `[sched]`/`WARN`
lines and `[kwd] kernel alive` heartbeats throughout.

## Things I noticed but did not do

- Control Panel applet labels overlap at 80 px spacing with the 8x8
  font ("Add/Remove Programs" / "Date/Time" / "Recycle Bin").
- No hover feedback on window buttons / taskbar (XP has it).
- The 8x8 bitmap font is the biggest remaining visual gap vs. the
  real thing; a proportional 5x9 or 6x11 font would make every dialog
  look far closer.
- Wallpaper choice in Display Properties is cosmetic only.
- `wm_create` returning 0 (17th window) is now checked in the
  launchers the agents touched; a few app launchers may still ignore
  it (harmless leak of one state struct).
