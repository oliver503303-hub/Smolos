# v2.3-wc-demo — companion demo for the new `wc` shell command

A tiny script that exercises every observable case of the v2.3 `wc`
built-in, end-to-end, inside the running SmolOS shell, plus a couple
of `cat` cases that exercise the v2.3 `cmd_cat` chunk-boundary fix.
There is no kernel code here — this is a transcript of commands you
paste into the windowed terminal (or type by hand) plus the output
you should see at each step. It's the "smoke test for the new
features" companion piece described in the v2.3 release notes.

## Mode

**Mode A** — small companion demo. The kernel work shipped with v2.3
was deliberately small (one bug fix in `cmd_cat` + one new POSIX
shell command), so the edge project is small to match. A
"sandbox-with-a-prebuilt-test-script" is one afternoon's worth of
work, deliberate, and exactly proportional to the kernel change it
exercises.

## What it does

- Verifies that `wc <file>` (no flag) prints all three counts and
  the filename: `<lines> <words> <bytes> <name>`.
- Verifies that `wc -l <file>` prints just the line count.
- Verifies that `wc -w <file>` prints just the word count.
- Verifies that `wc -c <file>` prints just the byte count.
- Verifies the missing-file error path.
- Verifies the unknown-flag error path.
- Verifies that `cat LICENSE.TXT` no longer tears lines at byte 256
  / 512 / 768 / 1024 — every console row corresponds to one source
  line in the file.
- Verifies that `wc` agrees with what `head` / `tail` / a host `wc`
  on the same file would say.

## Kernel feature dependency

- `src/kernel/shell.c::cmd_wc` and `cmd_cat` (refactored to use
  `print_lines_range`) — present from SmolOS v2.3 onward. Earlier
  kernels (v2.2 and below) error with
  `unknown command: wc (try 'help')` and render `cat` with
  chunk-boundary tears.
- The demo uses files that are pre-seeded onto the SmolFS partition
  by the host-side `mkfs.smolfs` (see `Makefile`), so it doesn't
  rely on `write` and so doesn't itself depend on the v2.2 SmolFS
  atomicity fix. (That fix carries over unchanged in v2.3.)

## How to run

1. Boot SmolOS v2.3 (Ubuntu desktop) in QEMU/Proxmox. From the
   repo root:
   ```
   make CC=gcc LD=ld OBJCOPY=objcopy NM=nm
   make run
   ```
2. After login, double-click the desktop **Terminal** icon (or
   `Start → Programs → Terminal`).
3. Paste / type the script in `script.txt` line by line. Each line
   is a single shell command; after each Enter, compare the
   output to the corresponding line in `expected.txt`.

The whole demo runs in under a minute and writes nothing
permanent — every file it touches is read-only.

## Files

- `README.md`   — this file.
- `script.txt`  — the commands, one per line, in order.
- `expected.txt`— the expected output per command. Lines starting
                  with `#` are commentary, not output.
- `LICENSE`     — MIT.

## Status

`demo` (Mode A — never grows past one afternoon's work).
