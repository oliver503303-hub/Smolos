# SmolOS v4.2 — Desktop Edition (classic-XP-style)

**Any amount of memory.** The kernel now uses every byte of RAM the
BIOS reports, from 32 MiB up to 64 GiB. Same desktop, installer, file
system, process model and libc as v4.1.

Headlines (full list in `changes.md`):

- **Two memory zones.** RAM below 1 GiB stays identity-mapped in every
  address space (kernel heap, page tables). Everything above it, up to
  64 GiB, is a second allocator zone reached through a linear map of
  all RAM that every address space carries. Program images, heaps,
  stacks and window back-buffers come from the high zone first, so a
  machine with 8 GiB really has 8 GiB for programs.
- **Window back-buffers are window-sized** (screen stride, as many rows
  as the window is tall), grown on maximize/resize, instead of always
  being a full screen.
- **Fixed:** the system-call dispatcher cached the calling process in a
  static; another task's system call could overwrite it mid-call, so a
  fresh program's first `brk` returned -1 and the program wrote through
  it. The process is now looked up per call.
- Tested at 32 MiB, 64 MiB, 256 MiB, 1 GiB, 4 GiB and 8 GiB: crash
  tests, desktop smoke run, the libc self-test (447 checks) and a
  maximized console on a grown back-buffer (`screenshots/`).

## Files in this folder

| File                    | What                                                   |
| ----------------------- | ------------------------------------------------------ |
| `smolos-xp-v4.2.iso`    | Installer CD (El Torito): boot with an empty IDE disk attached |
| `smolos-xp-v4.2.img`    | 16 MiB raw disk image with SmolOS pre-installed (system + app pack) |
| `src/`, `user/`, `include/`, `scripts/`, `tools/`, `iso_root/`, `assets/`, `Makefile` | frozen source snapshot |
| `BUILD.md`              | how to rebuild exactly these binaries                  |
| `proxmox.md`            | full VM spec + QEMU command lines                      |
| `specs.md`              | minimum / recommended VM specs                         |
| `changes.md`            | everything that changed vs v4.1                        |
| `screenshots/`          | QEMU captures and serial logs from the memory-size matrix |

Note: this release was cut from the merged memory commit; the kernel
prints `v4.2` and the images carry that name.
