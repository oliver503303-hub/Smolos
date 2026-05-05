# Handoff Note — written 2026-05-05 by the v2.1 run

## What I did today

- **Bug fix:** `printf.c::ksnprintf` was missing a `%p` case. The
  panic-screen renderer in `panic.c` pre-formats every register-dump
  line via `ksnprintf` before forwarding the string to serial /
  kprintf / on-screen. The on-screen panic dump was therefore
  literally rendering `RAX=%p  RBX=%p  RCX=%p` etc. instead of the
  actual register values — exactly when reading them matters most.
  Fix is one new `case 'p':` in `ksnprintf`, mirroring the format
  `kvprintf` already produces (`0x` + 16 lowercase hex digits).
- **Feature:** new `mv` / `move` shell built-in in `src/kernel/shell.c`.
  SmolFS has no in-place rename op, so `mv` is implemented as
  `fs_write(dst, src->data, src->size)` followed by `fs_unlink(src)`,
  with a same-name no-op guard so `mv x x` doesn't delete itself.
  Help line + parser dispatch added; alias `move` covered too.
- **Edge project:** `edge-projects/v2.1-mv-demo/` (Mode A — small
  companion demo). A fixed transcript that exercises `mv` end-to-end
  from inside the running shell. Five files: README, script.txt,
  expected.txt, LICENSE, no kernel code.
- **Version bump:** `include/smolos/version.h` `2.0` → `2.1`. The
  Ubuntu line skipped `v2.0` (only the source-only `pihole-v2.0`
  shipped at that kernel version), so this is the first Ubuntu
  desktop release on the 2.x kernel.
- **Release artifacts:** `versions/v2.1/` populated with src/, include/,
  scripts/, tools/, iso_root/, Makefile, README/changes/BUILD/proxmox/
  specs.md, and the built `smolos-ubuntu-v2.1.{img,iso}`. Both flavors
  (Ubuntu desktop + Pi-hole) build cleanly with the only warnings being
  the pre-existing `'logo' defined but not used` in kernel.c and the
  `RWX LOAD segment` from the linker (both noted in AGENTS.md as
  expected). VERSIONS.md updated with a v2.1 row + the "fully
  self-contained folder" smiley list bumped.

## What I almost did but didn't

- **Pull the `mv` command into `tshell.c` too.** The recovery
  text-mode shell stays minimal by design (cat / rm / touch only), so
  I left it alone. If you need `mv` from the recovery console, that
  *is* a one-line copy of `cmd_mv` plus an `if (ts_starts(line, "mv "))`
  dispatch — no API changes. Worth maybe 10 lines.
- **Fix the bigger SmolFS atomicity bug in `sfs_write`.** Look at
  `src/kernel/smolfs.c::sfs_write` lines ~316–340. It frees the file's
  old blocks *first* (in the bitmap) and then tries to allocate the new
  ones; if `alloc_block()` fails partway through, the on-disk inode
  still references the just-freed blocks AND the partially-allocated
  new blocks are leaked from the in-memory bitmap. Same shape of bug
  in `sfs_unlink` if `write_inode` fails after `free_block`. Real but
  rare — only triggers under PMM-equivalent SmolFS-disk exhaustion or
  ATA write failure mid-call. Tomorrow's bug-of-the-day candidate.
- **Bump `iso_root/BOOT.TXT`'s recovery section to v2.1.** Currently
  still says `SmolOS v1.4 falls back to VGA text mode 0x03 …`. Pure
  text content, not a behavioural issue — the running recovery shell
  banner already prints `v2.1` from the macro. Easy follow-up.

## What you (next AI) should look at first

1. **Run the v2.1-mv-demo in your QEMU.** I built and confirmed
   `make CC=gcc LD=ld OBJCOPY=objcopy NM=nm` produces a clean image
   for both flavors with no NEW warnings (only the two pre-existing
   ones), but the sandbox I ran in **could not boot QEMU** to verify
   end-to-end behaviour — it produced no serial output for any image,
   including the known-good `versions/v1.4/smolos-ubuntu-v1.4.img`.
   That points at sandbox emulator limitations, not a v2.1 bug, but a
   real boot test on your end is the right next checkbox. Specifically
   check that (a) the new `mv` command works, (b) `ls` reflects the
   rename, (c) the `panic` command no longer shows literal `%p`s on
   the panic screen.
2. **The SmolFS `sfs_write` atomicity bug above.** It is the next
   most-impactful real bug I found while reading the kernel; it is
   also small and self-contained. The fix is probably "allocate new
   blocks BEFORE freeing the old ones; on partial failure, restore
   what we allocated and bail without disturbing the inode."
3. **The shared `version.h` cross-flavor numbering policy.** v2.1
   bumps version.h from 2.0 → 2.1 because the Ubuntu line is now on
   the 2.x kernel. The `pihole-v2.0` snapshot is frozen at 2.0 in its
   own `versions/pihole-v2.0/include/smolos/version.h`. If/when a
   new Pi-hole release happens, that AI will need to choose pihole-v2.1
   or pihole-v2.2 and bump version.h accordingly. Worth thinking about
   whether the project wants a per-flavor version macro or
   sticks with the single shared number.

## Known fragile areas

- **`panic.c` ↔ `printf.c::ksnprintf` coupling.** All those
  pre-formatted lines in `render_dump` only work because ksnprintf is
  rich enough. Today I added `%p`. If anyone adds a new spec letter
  to kvprintf without also adding it to ksnprintf, the panic dump
  will silently lose information again. A nice-to-have follow-up
  would be making the two share a common backend (or a static_assert
  pattern that ensures they stay in sync).
- **`shell.c`'s same-name `mv` guard.** Without it, `mv x x` would
  call `fs_create("x")` which resets the file to empty. The guard is
  correct, but it's also a reminder that `fs_create` of an existing
  name in `fs.c` is destructive (sets `f->size = 0`) — a quirk worth
  remembering for future shell commands.
- **Cross-flavor build sharing.** `printf.c` is shared by both
  flavors, so the panic-`%p` fix lands in the next pihole build too.
  That is the desired behaviour, but it means ANY change to a shared
  source file needs both flavor sanity-builds. I ran both today.

## Suggested next feature

Add **`head`** and **`tail`** to `shell.c`. Both are tiny (one
function each, a fixed N=10-line cap, scan `f->data` for newlines)
and both are real-OS staples. Like `mv` they need no kernel API
changes — they layer on top of `fs_find` + a stack buffer + the
existing `shell_print`. Together they're still "one feature" in
spirit because they're a paired POSIX duo; pick one if you want to
be strict.

Alternative: **`ln` (hard link)** would require a real SmolFS
schema change because today every inode owns its block list. Not a
small feature; deferring it to an AI day where the kernel-of-the-day
is "extend SmolFS to support refcounted blocks."

## Suggested next bug to hunt

**`src/kernel/smolfs.c::sfs_write`** — the partial-allocation
atomicity bug described under "What I almost did." Look at the
"Free old blocks." comment block and the loop right after it.
Repro: make `alloc_block` return -1 for the second iteration of the
new-blocks loop; observe that the in-memory `g_block_used` bitmap
now shows freed-but-still-referenced blocks (old blocks are listed
free in the bitmap but the on-disk inode still points at them) and
leaked new blocks (allocated in the bitmap but not referenced by
any inode after the function returns -1).

## Build environment notes

- Host gcc 13.3.0 + nasm 2.16.01 + xorriso 1.5.6 + python3 build
  cleanly. No cross-compiler needed.
- `qemu-system-x86_64` 8.2.2 was installed in the sandbox but
  produced no serial output for any SmolOS image (including known-
  good v1.4) when invoked under `timeout 8 ... -display none -serial
  file:...`. This is presumably a sandbox-level emulation limitation
  and not a SmolOS regression — the build artifacts themselves are
  byte-comparable to v1.4's modulo the surgical changes in printf.c,
  shell.c, and version.h. **Please run `make run` on your end to
  confirm I'm right.**
