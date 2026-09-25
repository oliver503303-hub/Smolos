#!/usr/bin/env python3
"""The compressed SmolOS kernel image (v5.6).

stage2 reads at most 575 KiB of kernel from the disk (its real-mode load
window below 640 KiB). From v5.6 kernel.bin holds the kernel compressed
with LZ4 (the block format, as lz4 writes it) behind a boot header of the
same layout, so a bigger kernel still fits the window, and everything
that checks kernel.bin (stage2, Setup, the update file) keeps working:

    0   "SMOLKERN"
    8   u32 version 2 (1 = the plain image, as before)
    12  u32 load address        16  u32 entry address
    20  u32 file size           24  u32 bss start      28  u32 bss end
    32  u32 CRC-32 of the file with this field zero
    36  u32 size of the plain image
    40  the plain image (with its own version-1 header), LZ4 compressed

stage2 checks the CRC, unpacks the image to its load address, checks the
unpacked image's own CRC, and starts it.

    lz4k.py pack KERNEL.RAW KERNEL.BIN      (also checks the round trip)
    lz4k.py unpack KERNEL.BIN KERNEL.RAW
"""
import struct
import sys
import zlib

MAGIC = b'SMOLKERN'
HDR = 40
MIN_MATCH = 4
LAST_LITERALS = 5          # the block format: the last 5 bytes are literals
MFLIMIT = 12               # and the last match starts 12 bytes before the end


def compress(src, depth=64):
    """LZ4 block compression (hash chains, greedy); returns bytes"""
    n = len(src)
    out = bytearray()
    head = {}                               # 4-byte string -> last position
    prev = [0] * n                          # position -> previous position with the same 4 bytes (+1; 0 = none)
    anchor = 0
    i = 0
    limit = n - MFLIMIT

    def put_len(v):
        while v >= 255:
            out.append(255)
            v -= 255
        out.append(v)

    def insert(p):
        k = src[p:p + 4]
        prev[p] = head.get(k, -1) + 1
        head[k] = p

    while i < limit:
        k = src[i:i + 4]
        cand = head.get(k, -1)
        best_len, best_pos = 0, 0
        tries = depth
        while cand >= 0 and i - cand <= 65535 and tries:
            if src[cand:cand + 4] == k:
                ln = 4
                mx = n - LAST_LITERALS - i
                while ln < mx and src[cand + ln] == src[i + ln]:
                    ln += 1
                if ln > best_len:
                    best_len, best_pos = ln, cand
                    if ln >= 256:
                        break
            cand = prev[cand] - 1
            tries -= 1
        insert(i)
        if best_len < MIN_MATCH:
            i += 1
            continue
        lit = i - anchor
        ml = best_len - MIN_MATCH
        out.append((min(lit, 15) << 4) | min(ml, 15))
        if lit >= 15:
            put_len(lit - 15)
        out += src[anchor:i]
        out += struct.pack('<H', i - best_pos)
        if ml >= 15:
            put_len(ml - 15)
        for p in range(i + 1, min(i + best_len, limit)):
            insert(p)
        i += best_len
        anchor = i
    lit = n - anchor
    out.append(min(lit, 15) << 4)
    if lit >= 15:
        put_len(lit - 15)
    out += src[anchor:]
    return bytes(out)


def decompress(src, max_out=1 << 24):
    out = bytearray()
    i, n = 0, len(src)
    while i < n:
        t = src[i]
        i += 1
        lit = t >> 4
        if lit == 15:
            while True:
                b = src[i]
                i += 1
                lit += b
                if b != 255:
                    break
        out += src[i:i + lit]
        i += lit
        if i >= n:
            break
        off = src[i] | (src[i + 1] << 8)
        i += 2
        ml = t & 15
        if ml == 15:
            while True:
                b = src[i]
                i += 1
                ml += b
                if b != 255:
                    break
        ml += MIN_MATCH
        if off == 0 or off > len(out):
            raise ValueError('bad LZ4 offset')
        for _ in range(ml):
            out.append(out[-off])
        if len(out) > max_out:
            raise ValueError('LZ4 output too large')
    return bytes(out)


def pack(raw):
    """the plain kernel image (version-1 header, CRC set) -> the version-2 file"""
    if raw[:8] != MAGIC or struct.unpack_from('<I', raw, 8)[0] != 1:
        raise ValueError('not a plain SmolOS kernel image')
    _, _, load, entry, size, bss_s, bss_e, _ = struct.unpack_from('<8sIIIIIII', raw, 0)
    if size != len(raw):
        raise ValueError('the image size in its header is wrong')
    body = compress(raw)
    if decompress(body) != raw:
        raise ValueError('LZ4 round trip failed')
    f = bytearray(HDR) + body
    struct.pack_into('<8sIIIIIIII', f, 0, MAGIC, 2, load, entry, len(f), bss_s, bss_e, 0, len(raw))
    struct.pack_into('<I', f, 32, zlib.crc32(bytes(f)) & 0xFFFFFFFF)
    return bytes(f)


def unpack(f):
    """the version-2 file -> the plain image (checks both CRCs)"""
    if f[:8] != MAGIC or struct.unpack_from('<I', f, 8)[0] != 2:
        raise ValueError('not a compressed SmolOS kernel')
    g = bytearray(f)
    want = struct.unpack_from('<I', g, 32)[0]
    struct.pack_into('<I', g, 32, 0)
    if zlib.crc32(bytes(g)) & 0xFFFFFFFF != want or struct.unpack_from('<I', f, 20)[0] != len(f):
        raise ValueError('the compressed kernel is damaged')
    raw = decompress(f[HDR:])
    if len(raw) != struct.unpack_from('<I', f, 36)[0]:
        raise ValueError('the plain image has the wrong size')
    r = bytearray(raw)
    want = struct.unpack_from('<I', r, 32)[0]
    struct.pack_into('<I', r, 32, 0)
    if zlib.crc32(bytes(r)) & 0xFFFFFFFF != want:
        raise ValueError('the plain image is damaged')
    return raw


def main(argv):
    if len(argv) != 4 or argv[1] not in ('pack', 'unpack'):
        print(__doc__, file=sys.stderr)
        return 2
    data = open(argv[2], 'rb').read()
    res = pack(data) if argv[1] == 'pack' else unpack(data)
    if argv[1] == 'pack' and unpack(res) != data:
        raise SystemExit('lz4k: the packed kernel does not unpack to the same image')
    with open(argv[3], 'wb') as f:
        f.write(res)
    if argv[1] == 'pack':
        print('[lz4k] kernel %d -> %d bytes (%.0f%%)' % (len(data), len(res), 100.0 * len(res) / len(data)))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
