# SmolOS v1.0 — Ubuntu Edition

First **major** release. Three big things ship here:

1. **Capacity bump.** The PMM now manages 1 GiB of RAM (was 256 MiB),
   the bump-kheap is 8 MiB (was 1 MiB), and SmolFS doubles inode
   count to 128 plus quadruples data area to 8 MiB (was 64 / 2 MiB).
   Disk image is now 64 MiB so the bigger FS has headroom. Minimum
   spec rises to 1 GiB RAM / 32 GiB host disk.

2. **Ubuntu reskin.** Wallpaper, title bars, taskbar, Start menu,
   desktop icons, login screen, splash, panic screen, About dialog
   are all rebuilt around the canonical aubergine + orange palette.
   Default username is now `ubuntu`. The launcher reads "Apps" with
   an orange tile + three white dots instead of the multi-colour
   Win98 flag.

3. **Security / correctness fixes.** Six real bugs got hit:

   - **`entry.asm` BSS-zero clobbered the bootinfo pointer.** `_start`
     pushed RDI onto the (BSS-resident) stack, then `rep stosb`'d
     the entire BSS — silently zeroing the pushed value. `kmain`
     received bi=0 and read the IVT instead of the bootinfo struct;
     gfx_init then drove the framebuffer to a non-canonical address
     and the very first `gfx_clear` triple-faulted. Hidden by QEMU
     having a zero IVT on power-on. Fix: preserve RDI in R12 across
     the BSS clear, set RSP after, restore RDI before `call kmain`.

   - **`vmm_map` happily stored 0 as a page-table physical address.**
     `pmm_alloc_frame` can return 0 on exhaustion; the old code
     OR'd in PTE flags and walked through phys 0 (real-mode IVT)
     on the next access. Now we panic instead.

   - **`printf` width could blow the stack.** `put_uint` and
     `ksnprintf` accepted any `width` from the format string and
     filled a 32-byte buffer up to that count. `%999d` overran the
     buffer. Caps width at `sizeof(buf)-1`.

   - **`smolfs::find_inode_by_name` walked past the inode struct.**
     `strcmp` against `in.name` (a 32-byte field that may not be
     NUL-terminated on a corrupt or hostile disk) read into
     `in.blocks[]`. Replaced with a bounded compare.

   - **`kbd_pop` had no compiler barrier.** Producer side already
     had one between the byte store and the head bump; consumer
     side now has the matching barrier so a racing producer can't
     reuse the slot before the read completes.

   - **`wm` app registry was capped at 32.** SmolOS ships 37 apps;
     the tail (Maze, Tour, SystemInfo, Files, MusicBox, PCIInspector)
     silently dropped. Bumped to 64.

## What changed compared to v0.4

| Area              | v0.4                      | v1.0                       |
| ----------------- | ------------------------- | -------------------------- |
| PMM cap           | 256 MiB                   | 1 GiB                      |
| Kernel heap       | 1 MiB                     | 8 MiB                      |
| SmolFS inodes     | 64                        | 128                        |
| SmolFS data area  | 2 MiB                     | 8 MiB                      |
| Disk image        | 4 MiB                     | 64 MiB                     |
| WM app registry   | 32 (5 apps silently lost) | 64 (all 37 apps visible)   |
| Default username  | `user`                    | `ubuntu`                   |
| Chrome theme      | Win98 teal/blue           | Ubuntu aubergine/orange    |
| QEMU run RAM      | 256 MiB                   | 1024 MiB                   |
| Boot path         | bi clobbered (latent UB)  | bi preserved across BSS    |

## On-disk compat

**SmolFS layout shape changed** (inode count and data block count both
grew). v1.0 boots refuse to mount a v0.x disk image: the magic still
matches but the inode region now extends through LBA 2176 (was 2112),
so the first sector that used to be a data block is now an inode.
Format-on-mount kicks in for blank or stale images. Keep your old
`smolos-ubuntu-v1.0.img` if you want to run v0.x for comparison.

## What does NOT yet work

Everything from v0.4's "known issues remaining" still applies:

- No guard pages below kernel stacks.
- ATA PIO blocks the WM task during disk I/O.
- No FPU/SSE save on context switch (latent — no app uses SSE).
- SmolFS isn't crash-safe (no journal).
- No TCP — ICMP and UDP only.

## Files in this folder

- `README.md`   — this file.
- `BUILD.md`    — build instructions, toolchain install, `make`
                  invocation. Self-contained so a first-timer can
                  reproduce the shipped ISO without external context.
- `proxmox.md`  — full Proxmox VM spec (BIOS, CPU, RAM, disk, NIC).
- `specs.md`    — minimum + recommended hardware/VM specs.
- `changes.md`  — itemised change list vs v0.4.
- `Makefile`    — frozen build pipeline copy.
- `src/`        — full kernel + boot source snapshot.
- `smolos-ubuntu-v1.0.iso`  — BIOS-bootable El-Torito ISO.
- `smolos-ubuntu-v1.0.img`  — raw bootable disk image (64 MiB).
