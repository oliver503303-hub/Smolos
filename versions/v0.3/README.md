# SmolOS v0.3 — bug-fix rollup

Targeted fixes for the residual issues that survived v0.2. No new
features; this is a "make the OS feel solid" release. Everything from
v0.2 still works the same way.

## What's in this folder

- `smolos-win98-v0.3.iso` — BIOS-bootable El-Torito ISO (4.4 MiB).
- `smolos-win98-v0.3.img` — raw bootable disk image (4 MiB).
- `proxmox.md` — boot instructions for Proxmox.
- `specs.md` — minimum and recommended VM specs.
- `changes.md` — what changed vs v0.2.

## How to run

Same as v0.2 — see `proxmox.md`.

## Verifying the fixes

These are the kinds of things that should now hold. Most aren't
directly visible in the UI; the way to test them is to try to provoke
the broken behaviour from v0.2.

1. **Heap doesn't degrade with use.** Open and close 100 apps in a
   row. v0.1 would die at ~64 launches (heap leaked). v0.2 fixed that
   with stack pooling. v0.3 keeps it.
2. **App launches stay fast.** v0.2 walked the full PMM bitmap on
   every page allocation (~65k bits). v0.3's bump cursor makes the
   common case O(1). You won't notice a single allocation, but a
   busy session feels snappier.
3. **Syscalls reject bad pointers.** A user binary that passes a
   kernel address to `sys_fsread` etc. now gets `-1` back instead of
   the kernel scribbling on itself. There's no in-tree user binary
   that exercises this beyond `usertest`, but the door is closed.
