#!/usr/bin/env python3
"""mkpak.py — build the SmolOS app pack (build/apps.pak).

    mkpak.py OUT.pak NAME=path/to/elf [NAME=... ]

Format (little-endian; src/kernel/pak.c reads it):
    header  "SMOLPAK1" u32 count u32 total_bytes u32 crc32(rest) u32 0
    entries count x { char name[32]; u32 offset; u32 size; u32 crc32; u32 0 }
    blobs   16-byte aligned
"""
import struct, sys, zlib

def main(argv):
    if len(argv) < 3:
        print(__doc__, file=sys.stderr); return 2
    out = argv[1]
    items = []
    for a in argv[2:]:
        name, _, path = a.partition("=")
        if not path: path = name; name = name.rsplit("/", 1)[-1].split(".")[0]
        if len(name.encode()) > 31:
            print(f"name too long: {name}", file=sys.stderr); return 1
        items.append((name, open(path, "rb").read()))
    ent_size = 48
    off = 24 + ent_size * len(items)
    off = (off + 15) & ~15
    entries = b""; blobs = b""
    for name, data in items:
        pos = off + len(blobs)
        entries += struct.pack("<32sIIII", name.encode().ljust(32, b"\0"), pos, len(data), zlib.crc32(data) & 0xFFFFFFFF, 0)
        blobs += data
        pad = (-len(blobs)) & 15
        blobs += b"\0" * pad
    body = entries.ljust(off - 24, b"\0") + blobs
    total = 24 + len(body)
    hdr = b"SMOLPAK1" + struct.pack("<IIII", len(items), total, zlib.crc32(body) & 0xFFFFFFFF, 0)
    open(out, "wb").write(hdr + body)
    print(f"mkpak: {out}: {len(items)} programs, {total} bytes")
    return 0

if __name__ == "__main__":
    sys.exit(main(sys.argv))
