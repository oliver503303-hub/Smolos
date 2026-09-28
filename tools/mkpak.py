#!/usr/bin/env python3
"""mkpak.py — build the SmolOS app pack (build/apps.pak).

    mkpak.py [--lz4] OUT.pak NAME=path/to/elf [NAME=... ]

Format (little-endian; src/kernel/pak.c reads it):
    header  "SMOLPAK1" u32 count u32 total_bytes u32 crc32(rest) u32 0
    entries count x { char name[32]; u32 offset; u32 size; u32 crc32; u32 pad }
    blobs   16-byte aligned

pad is 0 and a blob is the program itself, except with --lz4 (the Server
Edition's build): a program is then stored compressed when that makes it
smaller. Its pad is the program's size, and its blob is a u32 CRC-32 of
the program followed by the program as one LZ4 block (scripts/lz4k.py;
the kernel unpacks it, src/kernel/srv_lz4.c). crc32 in an entry is always
over the blob as stored, so older kernels' checks of an update's pack
(update_fmt.c) still pass.
"""
import os, struct, sys, zlib

def main(argv):
    lz4 = len(argv) > 1 and argv[1] == "--lz4"
    if lz4:
        argv = argv[:1] + argv[2:]
        sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "scripts"))
        import lz4k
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
    packed = plain = 0
    for name, data in items:
        pos = off + len(blobs)
        blob, unpacked = data, 0                    # (unpacked goes into pad)
        if lz4 and data:
            block = lz4k.compress(data)
            if lz4k.decompress(block) != data:
                print(f"mkpak: {name}: the LZ4 round trip failed", file=sys.stderr); return 1
            if 4 + len(block) < len(data):
                blob, unpacked = struct.pack("<I", zlib.crc32(data) & 0xFFFFFFFF) + block, len(data)
                packed += 1
        plain += len(data)
        entries += struct.pack("<32sIIII", name.encode().ljust(32, b"\0"), pos, len(blob), zlib.crc32(blob) & 0xFFFFFFFF, unpacked)
        blobs += blob
        pad = (-len(blobs)) & 15
        blobs += b"\0" * pad
    body = entries.ljust(off - 24, b"\0") + blobs
    total = 24 + len(body)
    hdr = b"SMOLPAK1" + struct.pack("<IIII", len(items), total, zlib.crc32(body) & 0xFFFFFFFF, 0)
    open(out, "wb").write(hdr + body)
    if lz4:
        print(f"mkpak: {out}: {len(items)} programs ({packed} LZ4-compressed; {plain} bytes unpacked), {total} bytes")
    else:
        print(f"mkpak: {out}: {len(items)} programs, {total} bytes")
    return 0

if __name__ == "__main__":
    sys.exit(main(sys.argv))
