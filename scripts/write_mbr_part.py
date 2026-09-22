#!/usr/bin/env python3
# Patch a 16-byte MBR partition entry into an existing disk image at
# offset 0x1BE (446). Used by the Makefile after laying down boot.bin /
# stage2.bin / kernel.bin so tools like fdisk / parted see SmolFS as
# a real partitioned disk instead of "unpartitioned".
#
# Usage:
#     write_mbr_part.py <image> <lba_start> <sector_count> [type_hex]
#
# The default partition type is 0xDA "Non-FS data" — appropriate for
# SmolFS, which is not a Linux/FAT/exFAT filesystem.
#
# We do *not* set the bootable flag: BIOS reaches stage1 via the MBR
# boot code at offset 0, not via the partition entry's bootable bit.

import struct
import sys


def main(argv: list[str]) -> int:
    # v4.0: --pack <byte_offset> <bytes> also records where the app pack
    # sits (MBR offsets 438/442; src/kernel/pak.c reads them).
    pack = None
    if "--pack" in argv:
        i = argv.index("--pack")
        pack = (int(argv[i + 1]), int(argv[i + 2]))
        argv = argv[:i] + argv[i + 3:]
    if len(argv) < 4 or len(argv) > 5:
        print("usage: write_mbr_part.py <image> <lba_start> <sector_count> [type_hex] [--pack off bytes]",
              file=sys.stderr)
        return 2
    img = argv[1]
    lba = int(argv[2])
    cnt = int(argv[3])
    ptype = int(argv[4], 16) if len(argv) == 5 else 0xDA

    # status, CHS-start (3), type, CHS-end (3), LBA (4), count (4).
    # CHS values are nominal — every modern OS uses LBA. We pick
    # 0x00/0x02/0x00 = cyl 0 / head 0 / sec 1 for the start, and
    # 0xFE/0xFF/0xFF for the end (the universal "LBA only" sentinel).
    entry = struct.pack(
        "<B3sB3sII",
        0x00,
        b"\x00\x02\x00",
        ptype & 0xFF,
        b"\xFE\xFF\xFF",
        lba & 0xFFFFFFFF,
        cnt & 0xFFFFFFFF,
    )
    assert len(entry) == 16

    with open(img, "r+b") as f:
        f.seek(0x1BE)
        f.write(entry)
        # Three empty entries so a hex-dump of the table looks tidy and
        # nothing stale lands in slots 2..4.
        f.write(b"\x00" * 48)
        if pack is not None:
            f.seek(438)
            f.write(struct.pack("<II", pack[0], pack[1]))

    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
