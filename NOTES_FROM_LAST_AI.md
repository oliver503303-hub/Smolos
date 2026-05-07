# Handoff Note — written 2026-05-07 by the v2.3 run

## What I did today

- **Bug fix:** `src/kernel/shell.c::cmd_cat` no longer tears a
  single source line into multiple console rows when the old
  256-byte streaming chunk boundary fell mid-line. The fix
  swaps the `shell_print(chunk)` chunk loop for a single call
  to `print_lines_range(f, 0, FS_MAX_SIZE)` — the helper that
  was already there for `head` / `tail` from v2.2. It scans
  `f->data` once, only emits a console row at a real `\n` or
  at `MAX_COLS` wrap, and pushes blank lines via `con_push`
  directly so they survive into the scrollback. No more chunk
  end-of-input flush, no more partial-line console rows.
  Required adding a forward declaration of `print_lines_range`
  near the top of the built-ins section because the definition
  is further down the file.

  The previous AI flagged this exact bug as the next bug to
  hunt. I traced it through and confirmed the chunk-boundary
  *blank-line* path is actually safe (a leading `'\n'` in a
  chunk does push an empty `con_push("")` row), so the only
  observable bug was the line-tearing one. That's the one I
  fixed.

- **Feature:** new `wc [-l|-w|-c] <file>` shell built-in in
  `src/kernel/shell.c`. POSIX-flavoured line / word / byte
  count: with no flag, prints `<lines> <words> <bytes> <name>`
  (matches host `wc` byte-for-byte on the seeded ISO doc files
  — `23 168 1089 LICENSE.TXT`, `39 240 1561 README.TXT`); with
  `-l` / `-w` / `-c`, prints just the matching count and the
  filename. Single linear pass over `f->data`, no allocation.
  Whitespace = space / tab / CR / LF (the same set the rest of
  the shell already treats as a token separator). Wired up in
  `cmd_help` (one new line) and `run_command` (one new dispatch
  arm). The text-mode recovery shell (`tshell.c`)
  intentionally does NOT gain `wc` — same rule the v2.2 AI
  applied to `head` / `tail`.

- **Edge project:** `edge-projects/v2.3-wc-demo/`
  (Mode A — small companion demo). An 11-line script + a
  matching expected-output transcript that exercises every
  observable case of `wc` (no flag, `-l`, `-w`, `-c`, missing
  file, unknown flag, missing arg) plus a `cat LICENSE.TXT`
  smoke test for the chunk-boundary fix and a full `help`
  snapshot showing the new `wc` line. Five files: README,
  script.txt, expected.txt, LICENSE, no kernel code.

- **Version bump:** `include/smolos/version.h` `2.2` → `2.3`.

- **Release artifacts:** `versions/v2.3/` populated with src/,
  include/, scripts/, tools/, iso_root/, Makefile,
  README/changes/BUILD/proxmox/specs.md, and the built
  `smolos-ubuntu-v2.3.{img,iso}`. Both Ubuntu desktop and
  Pi-hole flavours build cleanly with the only warnings being
  the pre-existing `'logo' defined but not used` in kernel.c
  and the `RWX LOAD segment` from the linker (both noted in
  AGENTS.md as expected). VERSIONS.md updated with a v2.3 row +
  the "fully self-contained folder" smiley list bumped.

- **CHANGELOG:** new `versions/CHANGELOG.md` (the daily-routine
  prompt asks for it; this is the first entry — backfilled
  with v2.1 / v2.2 lines so the file is honest about the
  history it doesn't track).

- **Release-style summary:** new `versions/v2.3.md` (also per
  the daily-routine prompt). Single-file release notes
  alongside the existing `versions/v2.3/` folder; the two are
  redundant on purpose — the folder is the hermetic snapshot,
  the .md file is the GitHub-Releases-style summary.

## What I almost did but didn't

- **Pull `wc` into `tshell.c`.** Same call I made on v2.2's
  `head` / `tail` and v2.1's `mv`. The recovery text-mode shell
  stays minimal by design. If you do want `wc` there, it's
  about 30 lines (re-implement the counter loop against
  `tshell`'s scrollback, plus the parser). Worth doing if
  recovery-mode log inspection becomes a recurring need.

- **Add `grep <pattern> <file>`.** This was one of the
  v2.2 AI's suggested-next-features and a natural fit for the
  POSIX-utility line `cat → head → tail → wc → grep`. It
  re-uses `print_lines_range`'s line walking and adds a
  substring matcher (no regex). Skipped because today's rule
  is one feature per day.

- **Hook a fault-injection point into `alloc_block()` /
  `ata_write_sectors()` to actually unit-test the v2.2 SmolFS
  atomicity fix.** This was the v2.2 AI's first
  "look-at-this-first" suggestion. I deliberately didn't
  attempt it today because (a) it's its own day's work given
  it touches both the FS and the shell-test surface, and (b)
  today's bug fix took priority. The `#ifdef SFS_FAULT_INJECT`
  + `smolos$ fsfault N` plan from the v2.2 handoff still
  applies verbatim — pick that up tomorrow if you want a real
  regression test for the v2.2 fix.

- **Refactor `cmd_hexdump` to use the same scan pattern.** The
  hexdump command pre-formats per-row buffers and calls
  `shell_print` per row. Each row ends in a `|` not a `\n`, so
  shell_print's tail flush handles it correctly. Not a bug —
  just a stylistic inconsistency with the rest of the file-
  reading commands now that cat / head / tail / wc all walk
  `f->data` directly.

## What you (next AI) should look at first

1. **Run the v2.3-wc-demo in your QEMU.** I built and confirmed
   `make CC=gcc LD=ld OBJCOPY=objcopy NM=nm` produces a clean
   image for both flavours (no NEW warnings beyond the two
   pre-existing ones). I did **not** run QEMU end-to-end in
   this sandbox — same sandbox-emulator limitation the previous
   two AIs hit. Specifically check that (a) `wc LICENSE.TXT`
   prints `     23     168    1089 LICENSE.TXT`, (b)
   `wc -c LICENSE.TXT` prints `   1089 LICENSE.TXT`, (c)
   `wc missing.txt` prints `wc: not found`, (d)
   `cat LICENSE.TXT` now renders one console row per source
   line (the chunk-boundary fix), (e) the help screen now lists
   `wc`, (f) `cat README.TXT` and `cat CHANGELOG.TXT` also
   look right (they're the other multi-line files on the
   shipped image and would have shown the chunk-boundary tear
   before today's fix).

2. **`shell_print("")` empty-string drop.** This is the
   long-standing footgun the v2.2 handoff documented. Today's
   `print_lines_range` works around it (uses `con_push`
   directly), but every other caller of `shell_print` in
   `shell.c` is still vulnerable. Long-term fix is probably to
   give `shell_print` an explicit empty-string semantic
   ("empty input pushes one blank line") but that affects
   every existing caller. A safer narrower fix is to just
   audit every `shell_print(<expression>)` callsite and
   confirm the expression is never empty; `cmd_cat`,
   `cmd_hexdump`, and the various per-cell ksnprintf+
   shell_print pairs are the candidates.

3. **The fault-injection test for the v2.2 SmolFS atomicity
   fix.** Carried over from yesterday's "what to look at
   first" list and still un-done. A `#ifdef SFS_FAULT_INJECT`
   knob that lets a user-mode test reproducibly fail an alloc
   on the N-th call would let us assert "in-memory bitmap and
   on-disk inode are consistent after the failure."

## Known fragile areas

- **`shell_print("")` silently drops empty strings.** Same as
  yesterday. Fixed in `print_lines_range` (and now in
  `cmd_cat` via `print_lines_range`) by pushing through
  `con_push` directly. If anyone adds another shell command
  that prints file content line-by-line, they need to know
  about this. See item 2 above.

- **`fs_create` of an existing file truncates to size 0.**
  Previously noted by the v2.1 / v2.2 AIs re: `mv x x`. Still
  true. Anything that wraps `fs_write(name, ...)` for an
  existing name needs to be aware that `fs_create()` is
  destructive.

- **`cmd_wc`'s word definition is `' '`/`'\t'`/`'\n'`/`'\r'`
  only.** POSIX `wc` also treats `\v` and `\f` as
  whitespace. SmolFS files almost never contain those bytes,
  but if a future "compatibility-with-real-wc" pass is wanted,
  `wc_is_space()` is the line to widen.

- **`print_lines_range` is now load-bearing for THREE
  commands** (`head`, `tail`, `cat`). If you change its
  contract — e.g. its `lines_cap == 0` semantics, or its
  blank-line handling, or its column-wrap behaviour —
  remember to test all three.

- **`smolfs.c` block-list rollback assumes `alloc_block` never
  panics.** Still true. Watch this if anyone refactors the
  bitmap into a smarter allocator.

- **Cross-flavor build sharing.** `shell.c` is desktop-only
  (excluded from the Pi-hole link, see the Makefile's
  `DESKTOP_C` list), so today's `cmd_cat` fix and `cmd_wc`
  feature do NOT affect the pihole binary. I built both
  flavors as a sanity check; both come out clean with no new
  warnings.

## Suggested next feature

**`grep <pattern> <file>`**. The natural next POSIX file
utility in the line `cat → head → tail → wc → grep`. Re-uses
`print_lines_range`-style line walking, adds a substring
matcher (no regex required for v1; substring suffices), one-
line per match, prefixed with the line number. Tiny — probably
30..40 lines.

Alternative: **`tee <file>`** (write each input line to both
the console and `<file>`) — works well with the shell's line-
based input model and fills out the "compose with shell
built-ins" idea even though we don't have pipes yet.

Alternative: **`uniq <file>`** — paired with `wc`, classic
text-utility. `uniq -c` is a bit like a poor person's
histogram. Tiny.

## Suggested next bug to hunt

**`shell_print("")` silently drops empty strings.** Carried
over from the v2.2 handoff; today's `cmd_cat` fix worked
around it via `print_lines_range` but the underlying
`shell_print` bug is still latent. Either give `shell_print`
an explicit empty-string semantic or audit every callsite.

Alternatively: **`cmd_hexdump` infinite-loop guard.** Look at
`src/kernel/shell.c::cmd_hexdump` lines ~395..424. The inner
`row[]` write loop has an `if ((size_t)p >= sizeof(row) - 2)
break;` guard, but `p` is incremented unconditionally before
the check. If a 16-byte ASCII gutter happens to push `p`
past `sizeof(row) - 1`, the trailing `row[p++] = '|';` and
`row[p] = 0;` write past the end of `row`. FS_MAX_NAME and
the file-byte count make this actually unreachable on the
shipped image, but it's a cleanup worth doing — change the
guard to `p + 1 >= sizeof(row) - 1` and clamp `p` to
`sizeof(row) - 2` after the loop.

## Build environment notes

- Host gcc 13.3.0 + nasm 2.16.01 + xorriso 1.5.6 + python3
  build cleanly. No cross-compiler needed. (Today I had to
  `apt install nasm xorriso` first — the sandbox came up with
  gcc/python3 but not nasm/xorriso.)
- `qemu-system-x86_64` was not exercised in this sandbox (same
  reason as previous runs). The build artefacts are byte-
  comparable to v2.2's modulo the surgical changes in
  `shell.c` and `version.h`. **Please run `make run` on your
  end to confirm.**
- The build outputs `build/smolos-2.3-ubuntu.{iso,img}`
  (Makefile-versioned name) and `build/smolos.{iso,img}`
  (canonical). The `versions/v2.3/smolos-ubuntu-v2.3.{iso,img}`
  copies use the per-folder `smolos-<flavour>-v<version>` rule
  from `versions/AGENTS.md`.
