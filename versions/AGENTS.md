# Notes for AI agents (and humans) working in this repo

If you're reading this you've been asked to make a change to SmolOS.
Before you touch anything, read this file. It describes the conventions
this project uses so you don't accidentally break them.

## What this project is

SmolOS is a small custom 64-bit x86 OS. It boots from BIOS, sets a
VESA framebuffer mode, drops into long mode, and depending on the
flavour runs either a windowed desktop (Win98 on the v0.x line,
Ubuntu on the v1.x/v2.x lines, classic-XP-style on the v3.x line —
~30 apps in each) or a headless Pi-hole DNS sinkhole (the
`pihole-vX.Y` line). All flavours come out of the same unified kernel
tree under `src/`. The desktop artwork (wallpaper + icons) lives in
`assets/` + `tools/gen_*.py` and is compiled into
`src/kernel/asset_*.c`; it is excluded from the Pi-hole link. There is no libc; the kernel
is freestanding C compiled with `-ffreestanding -mno-sse`. Source
layout, boot path, and a tour of the architecture are in the
top-level `README.md`. The `STABILITY.md` file documents the known
reliability footguns and which ones have been fixed.

## How releases work

Every shipped image lives under `versions/vX.Y/` or
`versions/pihole-vX.Y/`. **Never delete or edit an older version
directory.** Older versions are immutable — the user boots them to
compare against new ones. If you need to change something, ship a new
version.

The `versions/VERSIONS.md` tables are append-only. Add a row for the
new version on the matching flavour-line table; do not rewrite the
older rows.

The full procedure for cutting a release is in `versions/VERSIONS.md`.
TL;DR: pick a flavour line, build, copy artifacts, write five short
docs, append one table row, commit.

## The three flavours — unified kernel, separate systems

SmolOS ships in **three distinct flavour lines** and you must keep
them separate. There is **one unified kernel source tree** at the top
level (`src/`); a build flag picks which flavour comes out of it. The
three flavours are:

| Line             | Folder prefix          | What it boots into                  | Build command       | Output filename                      |
| ---------------- | ---------------------- | ----------------------------------- | ------------------- | ------------------------------------ |
| Win98 desktop    | `versions/v0.MINOR`    | Win98-flavoured WM, ~30 apps        | (legacy snapshots)  | `smolos-win98-v0.X.{iso,img}`        |
| Ubuntu desktop   | `versions/v1.MINOR`, `v2.MINOR` | Ubuntu-flavoured WM, ~30 apps | (legacy snapshots)  | `smolos-ubuntu-vX.Y.{iso,img}`      |
| XP-style desktop | `versions/v3.MINOR`    | Luna-inspired WM, ~30 apps          | `make` or `make desktop` | `smolos-xp-v3.X.{iso,img}`     |
| Pi-hole headless | `versions/pihole-vX.Y` | DNS sinkhole status panel only      | `make pihole`       | `smolos-pihole-vX.Y.{iso,img}`       |
| Server (v5.5 on) | `versions/server-vX.Y` | Status page on the VM screen; set up and run from a web browser (the XP desktop code inside, off by default) | `make BUILD=build-server SERVER=1` | `smolos-server-vX.Y.{iso,img,sup}` |

The build artefacts under `build/` are also flavour-named
(`build/smolos-ubuntu.iso`, `build/smolos-pihole.iso`) so you can
tell at a glance which one you're holding.

**Rules — read before touching the build, the kernel, or a release
folder:**

1. **One unified kernel tree.** All three flavours are produced from
   the same `src/` and the same `Makefile`. Don't fork the source
   tree into per-flavour copies at the top level. The per-version
   `versions/<dir>/src/` snapshots are frozen archives, not active
   forks — never edit them.
2. **The system is completely different per flavour.** "Unified
   kernel" applies to the source tree only. The running system the
   user sees is *fully* one flavour: a Win98 build must not show
   Ubuntu chrome, an Ubuntu build must not show Win98 chrome, and a
   Pi-hole build must not bring up the WM, login, or any desktop app.
   No mixed-flavour builds, no debug toggles that swap chrome at
   runtime, no leftover assets from another flavour shipped in the
   ISO. The Makefile enforces this by *excluding* the inactive
   flavour's source files from the link — a Pi-hole binary's
   `strings` output must not mention Notepad/Paint/Solitaire/Ubuntu
   chrome, and an Ubuntu binary's `strings` output must not mention
   the DNS sinkhole or blocklist. Verify with:
   `strings build/smolos-<ver>-pihole.iso | grep -i notepad` (must be empty)
   and
   `strings build/smolos-<ver>-xp.iso | grep -i sinkhole` (must be empty).
3. **One folder = one flavour.** A `versions/v0.x/` folder ships
   Win98 and only Win98. A `versions/v1.x/` folder ships Ubuntu and
   only Ubuntu. A `versions/pihole-vX.Y/` folder ships Pi-hole and
   only Pi-hole. Never put a binary into a folder whose name implies
   a different flavour, and never combine two flavours' artifacts in
   one folder.
4. **The build flag picks the flavour.** When you cut a release,
   pick the flavour first, then build with the matching flag, then
   drop the artifacts into the folder for that line. `BUILD.md` in
   the version folder must state the exact build flag used.
5. **Pick the right line for a fix.** A kernel bug fix that affects
   all three flavours usually triggers a release on every active
   line; pick the next version on each line independently. A
   flavour-specific change (e.g. a new desktop app, a new
   blocklist entry) only releases on the affected line.

## What you are allowed to change

- Source under `src/` — yes, freely. The Makefile rebuilds. This is
  the unified kernel tree — changes here flow into all three
  flavours' next builds.
- `Makefile` — yes, but keep the existing `make`, `make run`,
  `make run-img`, `make run-disk`, and `make PIHOLE=1` targets
  working. (2026-09-24: the owner said never to work on the Pi-hole
  edition again; it is frozen at `pihole-v2.0`: don't build, test,
  fix or change it. The same day the Desktop Edition was frozen at
  `v5.5`: only the Server line (`server-vX.Y`) is worked on.) They are documented in the README and per-version
  proxmox.md / BUILD.md files.
- `README.md`, `STABILITY.md` — yes when adding new features or new
  caveats. Keep them honest: describe what's actually shipped.
- `versions/VERSIONS.md` — append rows only, on the right
  flavour-line table.
- New `versions/v0.X/`, `versions/v1.X/`, `versions/pihole-vX.Y/` or
  `versions/server-vX.Y/` folders for new releases — yes, one folder
  per release, single flavour per folder. (The Server line, from
  v5.5, takes the tree's version number: `server-v5.5` is built from
  the same source as the desktop's `v5.5`.)

## What you are NOT allowed to change

- Existing `versions/v*/` and `versions/pihole-*/` folders — never.
  They are frozen.
- The on-disk SmolFS layout (sector positions in the Makefile and
  superblock format in `smolfs.c`) without bumping the major version
  and writing a clear migration note.
- The two-stage boot's sector layout in `boot/boot.asm` and
  `boot/stage2.asm` without testing both `make run` and `make run-disk`.
- The flavour separation rules above — never mix flavours in one
  folder, one binary, or one running system.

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
  on Ubuntu/Debian. nasm and python3 are required (python3 stamps the
  MBR partition table from `scripts/write_mbr_part.py`; on Pi-hole
  builds it also generates the blocklist via
  `scripts/gen_blocklist.py`).
- A clean build is `make clean && make`.
- The link step prints one harmless warning about a RWX LOAD segment.
  Anything else is a regression — fix it before shipping a new version.
- The image is now 16 MiB with a real DOS MBR partition table —
  `sfdisk -d build/smolos-*.img` should report a single `type=c`
  (FAT32) partition starting at LBA 6144 (since v5.0; before that
  `type=da` at LBA 2048). If yours doesn't, the partition stamp step
  in the Makefile failed silently — check that python3 is installed.
- The kernel embeds its build date (`__DATE__`): build releases with
  `make clean` first, or objects from different days leave two dates
  (and shifted string addresses) in one kernel.

## Test before shipping

For a release you should at minimum:

- `make clean && make` succeeds without new warnings.
- `make run` reaches the desktop. (v3.0 added a headless QMP-driven
  QEMU harness — see `NOTES_FROM_LAST_AI.md` — that takes screenshots
  and clicks through the Start menu; use it, don't just build.)
- The Network app shows a sensible state (either "no NIC" if you didn't
  pass `-nic`, or "online" with an IP after a few seconds).
- Open a couple of apps from Start menu, close them, watch for any
  panics on the serial console.

If something is broken, do not cut a release. Roll back or fix it.
