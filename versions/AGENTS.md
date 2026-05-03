# Notes for AI agents (and humans) working in this repo

If you're reading this you've been asked to make a change to SmolOS.
Before you touch anything, read this file. It describes the conventions
this project uses so you don't accidentally break them.

## What this project is

SmolOS is a small custom 64-bit x86 OS. It boots from BIOS, sets a
VESA framebuffer mode, drops into long mode, and runs a Win98-flavoured
windowed desktop with ~30 apps. There is no libc; the kernel is freestanding
C compiled with `-ffreestanding -mno-sse`. Source layout, boot path, and
a tour of the architecture are in the top-level `README.md`. The
`STABILITY.md` file documents the known reliability footguns and which
ones have been fixed.

## How releases work

Every shipped image lives under `versions/vX.Y/`. **Never delete or edit
an older `versions/vX.Y/` directory.** Older versions are immutable — the
user boots them to compare against new ones. If you need to change
something, ship a new version.

The `versions/VERSIONS.md` table is append-only. Add a row for the new
version; do not rewrite the older rows.

The full procedure for cutting a release is in `versions/VERSIONS.md`.
TL;DR: build, copy artifacts, write four short docs, append one table
row, commit.

## What you are allowed to change

- Source under `src/` — yes, freely. The Makefile rebuilds.
- `Makefile` — yes, but keep the existing `make`, `make run`,
  `make run-img`, `make run-disk` targets working. They are documented
  in the README and per-version proxmox.md files.
- `README.md`, `STABILITY.md` — yes when adding new features or new
  caveats. Keep them honest: describe what's actually shipped.
- `versions/VERSIONS.md` — append rows only.
- New `versions/vX.Y/` folders for new releases — yes.

## What you are NOT allowed to change

- Existing `versions/vX.Y/` folders — never. They are frozen.
- The on-disk SmolFS layout (sector positions in the Makefile and
  superblock format in `smolfs.c`) without bumping the major version
  and writing a clear migration note.
- The two-stage boot's sector layout in `boot/boot.asm` and
  `boot/stage2.asm` without testing both `make run` and `make run-disk`.

## When in doubt

- If you're adding a kernel feature, ask: does it cost reliability?
  STABILITY.md has the failure modes catalogued. Don't undo a fix.
- If you're adding an app, drop a new `app_foo.c`, expose
  `foo_launch()`, register it in `apps.c`, add an entry to the start
  menu in `startmenu.c`. The pattern is consistent across the existing
  ~30 apps — copy the simplest one (`app_about` / `app_clock`) and go.
- If you're adding a driver, drop `foo.c` + `foo.h`, expose `foo_init()`
  in `kernel.h` (or its own header), call from `kmain()`. Wire any IRQ
  through `irq.c`'s dispatcher.

## Build expectations

- The kernel builds with the host gcc (`make CC=gcc LD=ld OBJCOPY=objcopy`)
  on Ubuntu/Debian. nasm is required.
- A clean build is `make clean && make`.
- The link step prints one harmless warning about a RWX LOAD segment.
  Anything else is a regression — fix it before shipping a new version.

## Test before shipping

For a release you should at minimum:

- `make clean && make` succeeds without new warnings.
- `make run` reaches the desktop.
- The Network app shows a sensible state (either "no NIC" if you didn't
  pass `-nic`, or "online" with an IP after a few seconds).
- Open a couple of apps from Start menu, close them, watch for any
  panics on the serial console.

If something is broken, do not cut a release. Roll back or fix it.
