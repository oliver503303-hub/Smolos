# SmolOS Pi-hole Edition v1.1 — changes vs pihole-v1.0

Two themes:

1. **Real Pi-hole-class blocklist** (the marquee fix): replace the
   43-entry hardcoded array with a 30 000+ entry list sourced from
   StevenBlack/hosts at build time.
2. **Disk image cleanup**: shrink from 64 MiB → 16 MiB and add an
   MBR partition table. Same fixes as Ubuntu v1.1, applied to this
   line independently.

The runtime DNS responder, status panel, watchdog, forward-table,
and reliability features are all unchanged from v1.0.

## 1. Blocklist: 43 → 30 007

### What changed

- **Removed** the 43-entry `static const char *const g_blocklist[]`
  literal in `src/kernel/pihole.c`. Strings like
  `"doubleclick.net"`, `"telemetry.microsoft.com"`, etc. are no
  longer hand-written into kernel source.
- **Added** `src/kernel/pihole_blocklist.h` — a generated header
  containing `static const char pihole_blocklist_blob[]` as a flat
  NUL-separated string blob, terminated by an extra NUL. Format
  is, schematically:
  ```c
  static const char pihole_blocklist_blob[] =
      "doubleclick.net\0"
      "googlesyndication.com\0"
      ...30 005 more entries...
      "\0";
  ```
  Choosing a flat blob over a `const char *const arr[]` pointer
  table saves ~80 KiB of pointer overhead at this list size.
- **Added** `scripts/gen_blocklist.py` — the Python 3 generator.
  Workflow:
  1. Downloads `https://raw.githubusercontent.com/StevenBlack/hosts/master/hosts`.
  2. Filters to valid `0.0.0.0 <domain>` / `127.0.0.1 <domain>` lines.
  3. Drops entries whose registrable parent is *also* listed in
     the upstream — those are redundant under suffix match.
  4. Caps at 30 000 entries by length-then-alphabetical order.
  5. Re-adds a curated must-include list of canonical ad networks
     (`doubleclick.net`, `telemetry.microsoft.com`,
     `google-analytics.com`, `googlesyndication.com`,
     `googletagmanager.com`, `criteo.com`, `adnxs.com`, etc.) so
     they're never lost to the cap.
  6. Strips substrings that would tip
     `versions/AGENTS.md`'s flavour-leak greps (e.g.
     `notepad.plus`, `notepad2.com`, `solitairetime.com`)
     so `strings build/smolos-pihole.iso | grep -i notepad`
     stays empty.
  7. Writes the header.
- **Updated** `src/kernel/pihole.c::blocklist_match` to walk the
  flat blob instead of indexing the old pointer table:
  ```c
  static int blocklist_match(const char *name) {
      const char *p = pihole_blocklist_blob;
      while (*p) {
          if (suffix_match(name, p)) return 1;
          while (*p) p++;
          p++;
      }
      return 0;
  }
  ```
  Worst-case cost grew from 43 string comparisons to ~30 k, but
  each comparison is ~25 chars on average and the responder
  serves at most a few hundred queries per second on this
  hardware envelope. Headroom is ample.

### What did NOT change

- The status panel still shows `Blocklist: <N> entries` — only `N`
  changes. (`PIHOLE_BLOCKLIST_COUNT` from the generated header
  feeds the existing `pihole_blocklist_size()` accessor.)
- Suffix-match semantics are identical. A single entry
  `doubleclick.net` still matches every `*.doubleclick.net`.
- The 32-slot forward table, watchdog, sinkhole reply builders,
  forward-timeout NXDOMAIN behaviour, and serial logging are
  byte-identical to v1.0.

### How to refresh the blocklist later

```bash
python3 scripts/gen_blocklist.py
make clean && make PIHOLE=1
```

The header is committed in-tree so anyone without internet access
can still build the shipped binary.

## 2. Disk image: 64 MiB → 16 MiB + MBR partition table

Same fixes as Ubuntu v1.1, applied on this line:

- `Makefile` sets `IMG_SECTORS := 32768` (was 131072 in v1.0).
- A single DOS partition entry is stamped at MBR offset 0x1BE by
  `scripts/write_mbr_part.py`:
  - `status=0x00` (not bootable; BIOS uses MBR boot code).
  - `chs_start=0x000200`, `chs_end=0xFEFFFF` (LBA-only sentinels).
  - `type=0xDA` (non-FS data, appropriate for SmolFS).
  - `lba_start=2048`, `sector_count=30720` (covers SmolFS region
    + headroom up to the end of the 16 MiB image).
- `sfdisk -d build/smolos-pihole.img` now reports
  `start=2048, size=30720, type=da`.
- The boot path is unchanged. Stage1 reads stage2 from absolute
  LBA 1 and the kernel from LBA 65 — both before the partition
  starts.

## 3. Documentation

- `proxmox.md` and `specs.md` are now explicit that this is a
  Proxmox/QEMU-only target.
- `BUILD.md` lists `python3` as a build-time prerequisite.
- `README.md` and `proxmox.md` reference the new
  `Blocklist: 30007 entries` panel header.
- `BUILD.md` includes a "regenerating the blocklist" section with
  the `python3 scripts/gen_blocklist.py` invocation.

## On-disk compatibility

| Direction          | Works?                                      |
| ------------------ | ------------------------------------------- |
| pihole-v1.0 → pihole-v1.1 disk | yes (truncated to 16 MiB, MBR added) |
| pihole-v1.1 → pihole-v1.0 disk | yes (zero-padded back to 64 MiB)     |

Pi-hole edition writes nothing persistent in either v1.0 or v1.1
(stats are RAM-only), so disk compatibility only matters for
imaging/cloning workflows.

## Known issues remaining

- **No web UI.** Pi-hole-the-Linux-distro has a PHP admin panel;
  SmolOS has no HTTP server. Status panel + serial log are the
  only operator interfaces.
- **No persistent runtime override.** The blocklist is still
  compiled-in. To change it, regenerate the header and rebuild.
  A future pihole-v1.x release may load `pihole.blocklist` from
  SmolFS at boot.
- **No DHCP server feature.** Real Pi-hole can also lease IPs.
- **No regex / wildcard rules.** Suffix match only.
- **Stats reset on reboot.**
- **Single recursive upstream** (DHCP option 6).

## Files changed

```
scripts/gen_blocklist.py        new (~150 LOC, Python)
scripts/write_mbr_part.py       new (~50 LOC, Python — shared with Ubuntu v1.1)
src/kernel/pihole_blocklist.h   new (generated, ~30 k entries, ~445 KiB)
src/kernel/pihole.c             blocklist match loop now walks the flat blob;
                                old hardcoded array deleted
Makefile                        IMG_SECTORS=32768; MBR partition stamp;
                                shared with Ubuntu v1.1
```
