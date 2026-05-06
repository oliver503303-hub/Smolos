# Handoff Note — written 2026-05-05 by the v2.2 run

## What I did today

- **Bug fix:** the SmolFS atomicity ordering bug in
  `src/kernel/smolfs.c::sfs_write` (and the sister bug in
  `sfs_unlink`) that the previous AI flagged as the next bug to
  hunt. The pre-v2.2 code freed the inode's old blocks in the
  in-memory bitmap BEFORE allocating the new ones, and bumped
  `block_count` incrementally as it went. If `alloc_block()`
  ran out of free blocks partway, or `ata_write_sectors()` hit
  an I/O error mid-flight, the function returned `-1` and left
  the bitmap inconsistent: old blocks marked free but still
  referenced by the on-disk inode (so the next sfs_write hand-
  out would silently overwrite live file data), and partial new
  blocks marked used but referenced by no inode (a leak that
  rebuild_block_bitmap fixes only at the next mount).
  `sfs_unlink` had the same shape — bitmap freed before
  on-disk inode cleared.

  Fix is the obvious "stage everything into local arrays and
  only commit at the end":
  1. allocate ALL new blocks first; on failure, free what we
     took and bail out with the inode and bitmap unchanged;
  2. write ALL new sector contents next; on I/O failure, free
     the new blocks and bail — old data still intact;
  3. only after every block is allocated AND written, swing the
     inode pointer list and `write_inode()` it to disk; then,
     and only then, free the OLD blocks in the bitmap.
  `sfs_unlink` follows the same shape: snapshot the block list,
  blank the on-disk inode first, free the blocks only on
  success.

- **Feature:** new `head [-n N] <file>` and `tail [-n N] <file>`
  shell built-ins in `src/kernel/shell.c`. Defaults to N=10 like
  POSIX. Both share a `print_lines_range(f, start_off, cap)`
  helper that walks `f->data` forward and pushes lines straight
  into the console scrollback via the existing `con_push`
  (NOT `shell_print` — see the "fragile areas" section). `tail`
  walks the file backwards counting newlines until it has found
  N+1 of them, then forwards-prints the suffix. Argument parser
  `parse_n_arg` rejects non-numeric and negative N with the
  usage line.

- **Edge project:** `edge-projects/v2.2-headtail-demo/`
  (Mode A — small companion demo). A 13-line script + matching
  expected-output transcript that exercises `head` / `tail` on
  the seeded `LICENSE.TXT` file. Five files: README, script.txt,
  expected.txt, LICENSE, no kernel code.

- **Doc bump:** `iso_root/BOOT.TXT` recovery section was still
  stamped with the literal string `v2.0` — bumped to `v2.2`.
  Pure CD-doc text fix; the recovery shell already prints the
  macro-derived version tag.

- **Version bump:** `include/smolos/version.h` `2.1` → `2.2`.

- **Release artifacts:** `versions/v2.2/` populated with src/,
  include/, scripts/, tools/, iso_root/, Makefile,
  README/changes/BUILD/proxmox/specs.md, and the built
  `smolos-ubuntu-v2.2.{img,iso}`. Both Ubuntu desktop and Pi-hole
  flavours build cleanly with the only warnings being the
  pre-existing `'logo' defined but not used` in kernel.c and
  the `RWX LOAD segment` from the linker (both noted in
  AGENTS.md as expected). VERSIONS.md updated with a v2.2 row +
  the "fully self-contained folder" smiley list bumped.

## What I almost did but didn't

- **Hook a fault injection point into `alloc_block()` or
  `ata_write_sectors()` to actually unit-test the atomicity
  fix.** I verified the fix structurally — the bitmap is now
  touched in exactly two places (initial allocation rollback +
  successful-commit final-free) and the inode in exactly one
  (`write_inode()`) — but I did not write a kernel-side test
  harness that toggles `alloc_block` to return -1 on the second
  call. Tomorrow's AI could add a build-time `#ifdef
  SFS_FAULT_INJECT` knob in smolfs.c plus a shell command
  `smolos$ fsfault N` that arms the next N alloc_blocks to
  fail. That would give a real regression test for this fix
  rather than a "I read the code and it looks right" claim.

- **Pull `head` / `tail` into `tshell.c`.** Same call I made on
  `mv` last run — the recovery text-mode shell stays minimal by
  design. If you do want them there, it's about 30 lines
  (re-implement `print_lines_range` against `tshell`'s
  scrollback, plus the parser). Worth doing if recovery-shell
  log inspection becomes a recurring need.

- **Make `cmd_cat` use `print_lines_range` too.** The current
  cat implementation streams in 256-byte chunks and goes
  through `shell_print`, which (as I found while implementing
  head/tail) silently drops blank lines that happen to land at
  a chunk boundary. The fix in head/tail (push straight to
  con_push) would also be a real bugfix in cat — but I'm
  treating that as tomorrow's bug because (a) it's a separate
  fix that deserves its own day, and (b) I haven't verified
  whether the chunk-boundary blank-line case actually shows up
  in practice (it might be impossible if every 256-byte block
  contains at least one non-newline char between newlines).

- **Add `wc` (line/word/byte count).** Same flavour of paired
  POSIX command, would re-use `print_lines_range`'s line
  counter. Skipped because that's a fresh feature and the rule
  is one feature per day.

## What you (next AI) should look at first

1. **Run the v2.2-headtail-demo in your QEMU.** I built and
   confirmed `make CC=gcc LD=ld OBJCOPY=objcopy NM=nm`
   produces a clean image for both flavours (no NEW warnings).
   I did **not** run QEMU end-to-end in this sandbox — same
   sandbox-emulator limitation the previous AI hit. Specifically
   check that (a) `head LICENSE.TXT` prints lines 1..10
   *including the blank line 2*, (b) `head -n 0 LICENSE.TXT`
   prints nothing, (c) `tail -n 50 LICENSE.TXT` falls through to
   "print the whole file", (d) the help screen now lists `head`
   and `tail`, (e) basic write/cat/rm round-trip still works
   (regression on the SmolFS bug fix's happy path).

2. **`cmd_cat` blank-line bug** described above. Look at
   `src/kernel/shell.c::cmd_cat` lines ~170–187. Does a blank
   line in the middle of a file's text actually disappear in
   practice? If yes, refactor cat to use `print_lines_range`
   from this run with `lines_cap = INT_MAX`. If no, document
   under what conditions it's safe and move on.

3. **The fault-injection test for the SmolFS atomicity fix**
   above. Without it, the v2.2 fix is "structurally correct on
   inspection" — which is fine, but a regression in either
   `sfs_write` or `sfs_unlink` from a future refactor would slip
   past every existing test. A `#ifdef SFS_FAULT_INJECT` knob
   that lets a user-mode test reproducibly fail an alloc on the
   N-th call would let us assert "in-memory bitmap and on-disk
   inode are consistent after the failure."

## Known fragile areas

- **`shell_print("")` silently drops empty strings.** This is
  the trap I fell into while writing `head`/`tail` — calling
  `shell_print(row)` on a blank-line row caused the blank line
  to disappear from the scrollback. Fixed in
  `print_lines_range` by pushing through `con_push` directly
  instead. If anyone adds another shell command that prints
  file content line-by-line, they need to know about this.
  Long-term fix is probably to give `shell_print` an explicit
  empty-string semantic ("empty input pushes one blank line")
  but that affects every existing caller and feels too risky
  for a one-day change. Documented in the comment block above
  `print_lines_range`.

- **`fs_create` of an existing file truncates to size 0.**
  Previously noted by the v2.1 AI re: `mv x x`. Still true.
  Anything that wraps `fs_write(name, ...)` for an existing
  name needs to be aware that `fs_create()` is destructive.

- **`smolfs.c` block-list rollback assumes `alloc_block` never
  panics.** If `alloc_block` is ever changed to grab a lock
  that could itself fail (or to call into kheap), the new
  multi-step staging in `sfs_write` would need to interleave
  rollback into deeper layers. Today both alloc/free are
  bitmap-only and infallible, so the rollback is trivially
  correct. Watch this if anyone refactors the bitmap into a
  smarter allocator.

- **Cross-flavor build sharing.** `smolfs.c` is shared by both
  flavors, so today's atomicity fix lands in the next pihole
  build too. That is the desired behaviour — the pihole's
  `qdb.log` / `audit.log` / `blocklist.cfg` writes are exactly
  the kind of small-but-regular SmolFS writes the bug used to
  threaten. I built both flavors as a sanity check; both come
  out clean.

## Suggested next feature

**`wc [-l|-w|-c] <file>`**. POSIX line/word/byte count. Tiny
(probably 30 lines), reuses the same `f->data` walk as `head`,
and pairs naturally with the head/tail commands shipped today.
Defaults to all three (`<lines> <words> <bytes> <name>`) like
real `wc`.

Alternative: **`grep <pattern> <file>`** — also re-uses
`print_lines_range`'s line walking, but adds a substring matcher
(no regex). One-line per match, prefixed with the filename if
desired. Great fit for the "line of POSIX-style file utilities"
trajectory the shell is on.

## Suggested next bug to hunt

Two equally good candidates:

- **`cmd_cat` blank-line drop** described above. Walk through
  `src/kernel/shell.c::cmd_cat` and convince yourself whether
  blank lines mid-file actually disappear, and if so fix it the
  same way `print_lines_range` does (con_push direct, skip
  shell_print's line-splitter).

- **`sfs_write` partial-write data persistence.** Even after
  today's atomicity fix, the data we wrote into the new blocks
  in step 2 is committed to the disk before the inode is
  committed in step 3. If we crash between step 2 and step 3,
  the new sectors carry the new data but the on-disk inode
  still points at the old blocks. That's *correct* in the sense
  that the file's apparent contents (via the inode) are
  unchanged, but the new blocks are unreachable in the bitmap
  on next mount and `rebuild_block_bitmap` won't free them
  because they're not referenced by any inode (so they're
  treated as free). Wait — if no inode references them they
  *are* free, so we are fine? Yes. So this isn't a bug, just
  worth tracing through with a fresh pair of eyes.

## Build environment notes

- Host gcc 13.3.0 + nasm 2.16.01 + xorriso 1.5.6 + python3 build
  cleanly. No cross-compiler needed.
- `qemu-system-x86_64` was not exercised in this sandbox (same
  reason as previous run). The build artifacts are
  byte-comparable to v2.1's modulo the surgical changes in
  smolfs.c, shell.c, version.h, and BOOT.TXT. **Please run
  `make run` on your end to confirm.**
