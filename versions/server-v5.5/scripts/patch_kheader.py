#!/usr/bin/env python3
"""Post-link patcher for the SmolOS kernel boot header.

Stage2 verifies the magic bytes and CRC32 of the kernel image before
jumping. The header lives at offset 0 of kernel.bin (see entry.asm
section .kheader). This script reads symbol values out of the linked
ELF using `nm`, patches them into the header, then computes CRC32 over
the entire image with the checksum field zeroed and writes the CRC
into the checksum field.

Usage:
  patch_kheader.py <kernel.elf> <kernel.bin> <load_addr_hex> [nm-tool]

Example invocation from the Makefile:
  python3 scripts/patch_kheader.py build/kernel.elf build/kernel.bin \
          0x100000 x86_64-elf-nm
"""

import struct
import subprocess
import sys
import zlib

MAGIC = b"SMOLKERN"
HEADER_FMT = "<8sIIIIIII"   # magic, version, load, entry, size, bss_s, bss_e, crc
HEADER_SIZE = struct.calcsize(HEADER_FMT)
CHECKSUM_OFFSET = HEADER_SIZE - 4   # last u32 in the header


def read_symbols(elf_path, nm_tool):
    out = subprocess.check_output([nm_tool, elf_path]).decode("ascii", "replace")
    syms = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) < 3:
            continue
        # nm format: "<addr> <type> <name>"; absolute/undef syms come without addr.
        try:
            addr = int(parts[0], 16)
        except ValueError:
            continue
        syms[parts[-1]] = addr
    return syms


def main(argv):
    if len(argv) < 4:
        print(__doc__, file=sys.stderr)
        return 2

    elf_path = argv[1]
    bin_path = argv[2]
    load_addr = int(argv[3], 0)
    nm_tool = argv[4] if len(argv) > 4 else "nm"

    syms = read_symbols(elf_path, nm_tool)
    for needed in ("_start", "__bss_start", "__bss_end"):
        if needed not in syms:
            print(f"patch_kheader: symbol {needed} missing from {elf_path}",
                  file=sys.stderr)
            return 1

    entry_addr = syms["_start"]
    bss_start = syms["__bss_start"]
    bss_end = syms["__bss_end"]

    with open(bin_path, "rb") as f:
        data = bytearray(f.read())

    if len(data) < HEADER_SIZE:
        print(f"patch_kheader: {bin_path} smaller than header ({len(data)} < {HEADER_SIZE})",
              file=sys.stderr)
        return 1
    if bytes(data[:8]) != MAGIC:
        print(f"patch_kheader: bad magic in {bin_path}: {bytes(data[:8])!r}",
              file=sys.stderr)
        return 1

    image_size = len(data)
    version, = struct.unpack_from("<I", data, 8)

    # Patch the value fields, leaving magic + version untouched.
    struct.pack_into("<I", data, 12, load_addr)
    struct.pack_into("<I", data, 16, entry_addr)
    struct.pack_into("<I", data, 20, image_size)
    struct.pack_into("<I", data, 24, bss_start)
    struct.pack_into("<I", data, 28, bss_end)
    struct.pack_into("<I", data, CHECKSUM_OFFSET, 0)

    crc = zlib.crc32(bytes(data)) & 0xFFFFFFFF
    struct.pack_into("<I", data, CHECKSUM_OFFSET, crc)

    with open(bin_path, "wb") as f:
        f.write(data)

    print(f"[kheader] v{version} load=0x{load_addr:08x} entry=0x{entry_addr:08x} "
          f"size={image_size} bss=[0x{bss_start:08x},0x{bss_end:08x}) "
          f"crc=0x{crc:08x}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
