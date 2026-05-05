# v2.2-headtail-demo — companion demo for the new `head` and `tail` shell commands

A tiny script that exercises every observable case of the v2.2 `head`
and `tail` built-ins, end-to-end, inside the running SmolOS shell.
There is no kernel code here — this is a transcript of commands you
paste into the windowed terminal (or type by hand) plus the output
you should see at each step. It's the "smoke test for the new
features" companion piece described in the v2.2 release notes.

## Mode

**Mode A** — small companion demo. The kernel work shipped with v2.2
was deliberately small (one SmolFS atomicity fix + one paired POSIX
shell command), so the edge project is small to match. A
"sandbox-with-a-prebuilt-test-script" is one afternoon's worth of
work, deliberate, and exactly proportional to the kernel change it
exercises.

## What it does

- Verifies that `head` (no -n) prints exactly the first 10 lines.
- Verifies that `head -n 1` prints exactly the first line.
- Verifies that `head -n 0` prints nothing.
- Verifies that `tail` (no -n) prints exactly the last 10 lines.
- Verifies that `tail -n 2` prints exactly the last 2 lines.
- Verifies that asking for more lines than the file has falls
  through to "print the whole file".
- Verifies the missing-file error path on both commands.
- Verifies the malformed-`-n` error path on both commands.
- Verifies that a file with no trailing newline still reports its
  last line.

## Kernel feature dependency

- `src/kernel/shell.c::cmd_head`, `cmd_tail`, `print_lines_range`,
  and `parse_n_arg` — present from SmolOS v2.2 onward. Earlier
  kernels (v2.1 and below) error with
  `unknown command: head (try 'help')`.
- The new commands also indirectly depend on the v2.2 SmolFS
  atomicity fix in `sfs_write` / `sfs_unlink`. The demo uses
  `write` to seed a multi-line file, so any in-flight allocation
  failure during the seed step would have been the kind of bug
  the v2.2 fix prevents. The demo doesn't intentionally trigger
  that path — `alloc_block()` won't fail on a fresh image — but
  it's worth noting that a "happy path" demo on top of a buggy FS
  could still tickle the corruption.

## How to run

1. Boot SmolOS v2.2 (Ubuntu desktop) in QEMU/Proxmox. From the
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
permanent — every file it creates is also removed by the end.

## Files

- `README.md`   — this file.
- `script.txt`  — the commands, one per line, in order.
- `expected.txt`— the expected output per command. Lines starting
                  with `#` are commentary, not output.
- `LICENSE`     — MIT.

## Status

`demo` (Mode A — never grows past one afternoon's work).
