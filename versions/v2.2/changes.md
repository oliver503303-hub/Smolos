# SmolOS v2.2 — changes vs v2.1

A two-priority release:

- **P1.** Bug fix in `smolfs.c::sfs_write` (and matching shape in
  `sfs_unlink`) so a mid-flight allocation or write failure no
  longer leaves the on-disk inode and the in-memory free-block
  bitmap inconsistent.
- **P2.** New shell built-ins: `head [-n N] <f>` and
  `tail [-n N] <f>`.

Plus a version-string bump (`2.1` → `2.2`) and a documentation
fix in `iso_root/BOOT.TXT` (stamped `v2.0` → `v2.2`).

The on-disk SmolFS layout, MBR partition table, and bootloaders
are byte-for-byte identical to v2.1. v2.1 disks mount in v2.2 and
vice versa.

## P1. SmolFS atomicity ordering bug  (`src/kernel/smolfs.c`)

### What was broken

`sfs_write` for an existing file, before v2.2:

```c
// Free old blocks.
for (uint32_t i = 0; i < in.block_count && i < SFS_BLOCKS_PER_FILE; i++)
    free_block((int)in.blocks[i]);            // (A) bitmap mutated
in.block_count = 0;

uint32_t need = (size + 511) / 512;
uint8_t  sec[512];
for (uint32_t i = 0; i < need; i++) {
    int b = alloc_block();
    if (b < 0) return -1;                     // (B) early-out
    in.blocks[i] = (uint32_t)b;
    in.block_count++;
    ...
    if (ata_write_sectors(SFS_DATA_LBA + b, 1, sec) < 0) return -1;  // (C) early-out
}

if (write_inode(slot, &in) < 0) return -1;    // (D) only commit point
```

Failure modes the old code admitted:

1. **(A) then (B):** old blocks marked free in bitmap, on-disk
   inode still references them. Next `sfs_write()` allocates
   those blocks and overwrites the still-live data behind the old
   inode's back. Reads via the old name return whatever the new
   file wrote.
2. **(A) then (C):** identical to (1) but with the new blocks
   leaked from the bitmap on top of the old-blocks corruption.
3. **(A) then (D):** old blocks freed, new blocks allocated AND
   the in-memory inode updated to point at them, but the on-disk
   inode write failed. Subsequent boots load the stale on-disk
   inode (pointing at old blocks that are now free in the bitmap).

`sfs_unlink` had a sister bug: it freed the bitmap entries
*before* clearing the on-disk inode. If `write_inode` failed, the
file was still reachable via the inode but its blocks were
already in the free pool.

These were rare in practice (today's image fits 8 MiB in 8 MiB
of data blocks, so `alloc_block` rarely fails; ATA writes rarely
fail under QEMU), but they were the kind of latent FS bug that
manifests as data corruption months later under a workload that
fills the disk or a flaky disk controller.

### The fix

`sfs_write` is now staged into local arrays and only commits
after every step has succeeded:

```c
// Step 1: allocate every new block first. On any alloc failure,
// give them all back and bail with the inode and bitmap unchanged.
uint32_t new_blocks[SFS_BLOCKS_PER_FILE];
uint32_t allocated = 0;
for (uint32_t i = 0; i < need; i++) {
    int b = alloc_block();
    if (b < 0) {
        for (uint32_t j = 0; j < allocated; j++) free_block(new_blocks[j]);
        return -1;
    }
    new_blocks[i] = (uint32_t)b;
    allocated++;
}

// Step 2: write the file contents. On any I/O failure, give the
// new blocks back; the on-disk inode and the OLD blocks are still
// untouched.
for (uint32_t i = 0; i < need; i++) {
    ...
    if (ata_write_sectors(SFS_DATA_LBA + new_blocks[i], 1, sec) < 0) {
        for (uint32_t j = 0; j < allocated; j++) free_block(new_blocks[j]);
        return -1;
    }
}

// Step 3: commit. Snapshot OLD block list, swing inode to NEW
// list, persist. Only AFTER write_inode succeeds do we free the
// OLD blocks.
uint32_t old_blocks[SFS_BLOCKS_PER_FILE];
uint32_t old_count = in.block_count;
if (old_count > SFS_BLOCKS_PER_FILE) old_count = SFS_BLOCKS_PER_FILE;
for (uint32_t i = 0; i < old_count; i++) old_blocks[i] = in.blocks[i];

in.block_count = need;
for (uint32_t i = 0; i < need; i++) in.blocks[i] = new_blocks[i];
in.size  = size;
in.mtime = (uint32_t)rtc_unix_now();
if (write_inode(slot, &in) < 0) {
    // Lose the new blocks; the on-disk inode still points at OLD
    // blocks, so the file is still readable.
    for (uint32_t i = 0; i < need; i++) free_block(new_blocks[i]);
    return -1;
}
for (uint32_t i = 0; i < old_count; i++) free_block(old_blocks[i]);
return (int)size;
```

`sfs_unlink` follows the same shape: snapshot the block list,
write the blanked inode first, free the blocks only on success.

### Verifying

- The data path is the same on the success case (which is the
  overwhelmingly common one), so the read/write smoke tests in
  v2.1's test plan still pass byte-for-byte.
- The fix is a no-op on a clean / non-failing disk: every step in
  the new code that frees the new blocks is gated on a returning
  `-1` from `alloc_block` or `ata_write_sectors` or `write_inode`,
  none of which fire on a healthy 8 MiB SmolFS with QEMU IDE.
- Failure-injection isn't wired up in this run (no `alloc_block`
  hook), but the failure paths are now structurally simple — the
  bitmap is touched in exactly two places and the inode in exactly
  one, both at well-defined commit points.

## P2. `head` / `tail` shell built-ins  (`src/kernel/shell.c`)

Two new commands in the windowed terminal:

```
smolos$ head readme.txt
Welcome to SmolOS Desktop Edition v2.2!
This is SmolFS, a persistent on-disk filesystem with
128 inodes / 8 MiB of file data.
Files survive reboots when you keep the same disk image.
Try: ls / cat readme.txt / write hello.txt hi there

smolos$ tail -n 2 readme.txt
Files survive reboots when you keep the same disk image.
Try: ls / cat readme.txt / write hello.txt hi there

smolos$ head -n 1 readme.txt
Welcome to SmolOS Desktop Edition v2.2!
```

Implementation. Both share a `print_lines_range(f, start_off,
lines_cap)` helper that walks `f->data` forward from a byte
offset, splitting on `'\n'` and forwarding each row to
`shell_print()` (so MAX_COLS wrap and console scrolling go through
the existing path). `head` calls it with `start_off=0`. `tail`
walks the file backwards counting newlines until it has found
N+1 of them (the +1 because the closing `'\n'` of line N+1 is the
boundary just before the first byte of line N from the end), and
calls the same helper with that offset. A trailing `'\n'` at the
last byte of the file is treated as the boundary of the last line,
not as the start of an empty line N+1.

Argument parser, `parse_n_arg(argc, argv, *file_idx_out)`, returns
the line cap and writes the index of the file argument. `head -n
5 foo.txt`, `head foo.txt`, `tail foo.txt`, and `tail -n 5
foo.txt` all parse. Out-of-bound and malformed `-n` values
(`head -n abc foo.txt`, `head -n -3 foo.txt`) print the usage
line. Missing file argument prints the usage line too.

Wired up:

- `cmd_help()` — adds two help lines.
- `run_command()` — dispatches `head` and `tail` to `cmd_head`
  and `cmd_tail`.

The text-mode recovery shell (`tshell.c`) deliberately does NOT
gain `head` / `tail` — it stays minimal (cat / rm / touch only).

## P0. Documentation bump

- `iso_root/BOOT.TXT` recovery section: `v2.0` → `v2.2`. Pure
  doc text on the CD root. The recovery shell itself already
  prints the macro-derived `v2.2` tag.
- `include/smolos/version.h` `2.1` → `2.2`.

## What does NOT change

- `src/boot/boot.asm` (stage1) — byte-for-byte identical to v2.1.
- `src/boot/stage2.asm` — identical to v2.1.
- All kernel modules other than `smolfs.c` and `shell.c`.
- App set, chrome, palette, syscall numbers, scheduler.
- Disk image size (16 MiB), partition table, SmolFS layout, SmolFS
  block / inode geometry.
- Build toolchain (host gcc + nasm + xorriso + python3).
- Default username `ubuntu` for the GUI login.
- `Makefile`, `scripts/`, `tools/`, the rest of `iso_root/`.

## On-disk compat

Strict superset of v2.1. v2.1 ↔ v2.2 disks mount cleanly in either
direction.

## Edge project shipped alongside

- `edge-projects/v2.2-headtail-demo/` — a tiny shell-script-style
  demo that exercises `head` and `tail` end-to-end. **Mode A**
  small companion demo (the kernel work today was minor — one
  bug fix + one paired feature).

## Known issues remaining

- BIOS-only.
- Single CPU.
- ATA PIO still synchronous.
- No TCP. ICMP + UDP only.
- For the Desktop edition only: networking still requires
  `virtio-net-pci`.
- SMAP detected but not enforced.
- VBE 1.x BIOSes drop into the text-mode fallback (no GUI).
- Real hardware unsupported.
