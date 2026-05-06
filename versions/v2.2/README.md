# SmolOS v2.2 — Desktop Edition

Seventh release on the **Ubuntu line** (Ubuntu desktop, `v1.MINOR`+).
v2.2 follows v2.1. The desktop folder series so far is
`v1.0 → v1.1 → v1.2 → v1.3 → v1.4 → v2.1 → v2.2`.

The release ships **one bug fix** and **one small new shell command
pair**:

1. **Bug fix — SmolFS write/unlink atomicity.**
   `src/kernel/smolfs.c::sfs_write` used to free the inode's old
   blocks (in the in-memory bitmap) BEFORE allocating the new ones,
   and bumped `block_count` incrementally as it went. If
   `alloc_block()` ran out of free blocks partway, or if
   `ata_write_sectors()` failed mid-flight, the function returned -1
   and left the bitmap in a state where the OLD blocks were marked
   free even though the on-disk inode still pointed at them — and
   the partially-allocated NEW blocks were marked used but
   referenced by no inode. The next `sfs_write()` could then hand
   the just-freed-but-still-live old blocks to a different file and
   silently corrupt its data. `sfs_unlink()` had the same shape of
   bug: it freed the bitmap entries before clearing the on-disk
   inode, so a `write_inode()` failure left the inode pointing at
   sectors the allocator considered free. Both functions now stage
   into local arrays and only flip the bitmap once the on-disk
   inode is committed.

2. **Feature — `head` and `tail` shell built-ins.**
   New paired POSIX commands in `src/kernel/shell.c`. Defaults to
   10 lines like POSIX; supports `-n N` to override. `head` walks
   forward from byte 0 until it has printed N lines; `tail` walks
   the in-memory file mirror backwards counting newlines until it
   has found N+1 of them, then forwards-prints the suffix. Lines
   longer than `MAX_COLS` (120 chars) flow through the same
   `shell_print()` path as `cat`, so wrap behaviour is consistent.

Apart from those two changes the binary behaves identically to v2.1:
same chrome, same apps, same SmolFS layout, same bootloaders, same
Pi-hole-only code path gated off, and the `mv` command from v2.1
carries over unchanged.

## Headline changes

1. **Version bump.** `SMOLOS_VERSION_MAJOR/MINOR/STR` go from
   `2/1/"2.1"` to `2/2/"2.2"`. Boot splash, login chrome, About
   dialog, Help text, terminal `ver`, shell `ver`, the seed-file
   content in `fs.c`, and the generated `VERSION.TXT` all read
   `v2.2` on the next build.

2. **`sfs_write` is now atomic w.r.t. mid-flight failure.** The
   inode's block list and the in-memory free-block bitmap stay
   consistent at every observable point. A failed allocation or
   ATA write rolls back cleanly and leaves the previous file
   contents intact.

3. **`sfs_unlink` is now atomic.** The on-disk inode is cleared
   first; only on a successful `write_inode()` are the file's
   blocks returned to the free pool. A `write_inode()` failure
   keeps the file readable.

4. **Shell `head` / `tail`.** Two new built-ins:
   - `head [-n N] <file>` — first N lines (default 10).
   - `tail [-n N] <file>` — last N lines (default 10).
   Help text and the parser learn the new words; the text-mode
   recovery shell (`tshell.c`) intentionally stays minimal and
   does not gain them.

5. **Doc bump.** `iso_root/BOOT.TXT` recovery section was still
   stamped with the old `v2.0` literal — bumped to `v2.2`.

## What did NOT change vs v2.1

- Disk geometry — superblock at LBA 2048, 128 inodes, 16384 data
  blocks, MBR partition entry at 446..461. **v2.1 disks mount in
  v2.2 and vice versa** (the SmolFS bug fix changes runtime
  ordering, not the on-disk schema).
- All kernel modules other than `smolfs.c` (the atomicity fix) and
  `shell.c` (the new commands + help lines).
- App set, chrome, palette, syscall numbers, scheduler, VMM,
  watchdog.
- Default GUI username `ubuntu`. Text-mode auto-login still uses
  `user`.
- Build entry points — `make`, `make run`, `make run-img`,
  `make run-disk`, `make pihole`, `make smolfs-format`.
- `Makefile`, `scripts/`, `tools/` (host-side `mkfs.smolfs` /
  `fsck.smolfs`).

## On-disk compat

Strict superset of v2.1. A v2.1 image mounts under v2.2 cleanly
(same SmolFS format, same MBR partition entry, same superblock at
LBA 2048). A v2.2 image mounts under v2.1 the same way — the bug
fix only changes the order in which the in-memory bitmap and the
on-disk inode are mutated; the disk schema is byte-identical.

## What does NOT yet work

- BIOS-only (no UEFI / OVMF).
- Single CPU core (8259 PIC + PIT, no LAPIC).
- Requires `virtio-net-pci` for networking.
- ATA PIO still synchronous.
- No TCP. ICMP + UDP only.
- SMAP detected but not enforced.
- Real hardware unsupported (Proxmox / QEMU only).

## Files in this folder

- `README.md`   — this file.
- `BUILD.md`    — toolchain install + exact `make` invocation.
- `proxmox.md`  — full Proxmox VM spec (BIOS / CPU / RAM / disk / NIC).
- `specs.md`    — minimum + recommended VM specs.
- `changes.md`  — itemised differences vs v2.1.
- `Makefile`    — frozen build pipeline copy.
- `include/`    — `smolos/version.h` (now stamps 2.2).
- `iso_root/`   — README/BOOT/LICENSE/CHANGELOG (BOOT.TXT bumped from v2.0 → v2.2).
- `scripts/`    — frozen helper scripts (MBR partition stamp,
                  blocklist generator).
- `src/`        — full kernel + boot source snapshot at the v2.2
                  commit (touches `smolfs.c` and `shell.c`).
- `tools/`      — `mkfs.smolfs`, `fsck.smolfs`.
- `smolos-ubuntu-v2.2.iso`  — BIOS-bootable El-Torito ISO.
- `smolos-ubuntu-v2.2.img`  — raw bootable disk image (16 MiB,
                              MBR-partitioned, SmolFS pre-seeded with
                              the v2.2 doc set).

The shipped `.iso` / `.img` were produced from this snapshot by the
exact `make` invocation in `BUILD.md`.
