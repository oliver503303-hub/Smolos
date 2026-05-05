# v2.1-mv-demo — companion demo for the new `mv` shell command

A tiny script that exercises every observable case of the v2.1 `mv`
built-in, end-to-end, inside the running SmolOS shell. There is no
kernel code here — this is a transcript of commands you paste into
the windowed terminal (or type by hand) plus the output you should
see at each step. It's the "smoke test for the new feature"
companion piece described in the v2.1 release notes.

## Mode

**Mode A** — small companion demo. The kernel work shipped with v2.1
was deliberately small (one bug fix in the panic-print path + one new
shell built-in), so the edge project is small to match. A
"sandbox-with-a-prebuilt-test-script" is one afternoon's worth of
work, deliberate, and exactly proportional to the kernel change it
exercises.

## What it does

- Verifies that `mv` renames a file (the happy path).
- Verifies the same-name no-op guard.
- Verifies the missing-source error path.
- Verifies the existing-destination overwrite behaviour.
- Verifies that the renamed file's bytes round-trip via `cat` and
  `stat`.

## Kernel feature dependency

- `src/kernel/shell.c::cmd_mv` — present from SmolOS v2.1 onward.
  Earlier kernels (v1.4 and below) error with
  `unknown command: mv (try 'help')`.

## How to run

1. Boot SmolOS v2.1 (Ubuntu desktop) in QEMU/Proxmox. From the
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
