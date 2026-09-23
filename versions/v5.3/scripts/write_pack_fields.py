#!/usr/bin/env python3
"""write_pack_fields.py IMAGE OFFSET BYTES — record the app pack location in
an image's MBR (offsets 438/442) without touching the partition table.
Used for build/setup.img, which has no partition table."""
import struct, sys
img, off, n = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
with open(img, "r+b") as f:
    f.seek(438); f.write(struct.pack("<II", off, n))
