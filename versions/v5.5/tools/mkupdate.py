#!/usr/bin/env python3
"""mkupdate.py OUT --edition E --version V [--build B] --stage1 F --stage2 F --kernel F --pack F

Makes a SmolOS update file (v5.5): what a disk's boot area holds (the
MBR boot code, stage2, the kernel, the app pack) after a 256-byte header
with a SHA-256 of itself and one of the payload. The layout is described
in src/kernel/update_fmt.h; the kernel checks all of it (update_fmt.c)
before `update apply` writes anything.

The Makefile makes build*/smolos-<version>-<flavour>.sup next to the disk
image. Upload it in the web admin (Control Panel > Update & Restore) or
copy it to C:\\system\\update.sup and run `update apply` in a Terminal.

Also usable as a library (tools/test_vm.py builds test files with it).
"""
import hashlib, struct, sys

HEADER = 256
FORMAT = 1
STAGE2_MAX = 32 * 1024
KERNEL_MAX = 574 * 1024
PACK_MAX = 2 * 1024 * 1024


def field(text, n):
    b = text.encode('ascii')
    if len(b) >= n or any(c < 0x20 or c > 0x7E for c in b):
        raise ValueError('%r does not fit a %d-byte field' % (text, n))
    return b.ljust(n, b'\0')


def build(edition, version, build_str, stage1, stage2, kernel, pack):
    if len(stage1) != 512 or stage1[510:512] != b'\x55\xaa':
        raise ValueError('stage1 must be the 512-byte boot sector')
    if not 0 < len(stage2) <= STAGE2_MAX:
        raise ValueError('stage2 is %d bytes (at most %d)' % (len(stage2), STAGE2_MAX))
    if not 36 <= len(kernel) <= KERNEL_MAX or kernel[:8] != b'SMOLKERN':
        raise ValueError('the kernel is %d bytes (at most %d) or has no SMOLKERN header' % (len(kernel), KERNEL_MAX))
    if not 24 <= len(pack) <= PACK_MAX or pack[:8] != b'SMOLPAK1':
        raise ValueError('the app pack is %d bytes (at most %d) or has no SMOLPAK1 header' % (len(pack), PACK_MAX))
    payload = stage1 + stage2 + kernel + pack
    h = bytearray(HEADER)
    h[0:8] = b'SMOLUPD1'
    struct.pack_into('<II', h, 8, HEADER, FORMAT)
    h[16:32] = field(edition, 16)
    h[32:48] = field(version, 16)
    h[48:80] = field(build_str, 32)
    struct.pack_into('<IIII', h, 80, len(stage1), len(stage2), len(kernel), len(pack))
    h[96:128] = hashlib.sha256(payload).digest()
    h[224:256] = hashlib.sha256(bytes(h[:224])).digest()
    return bytes(h) + payload


def main(argv):
    if len(argv) < 2 or argv[1].startswith('-'):
        print(__doc__)
        return 2
    out = argv[1]
    opts = {}
    a = argv[2:]
    while a:
        if len(a) < 2 or not a[0].startswith('--'):
            print(__doc__)
            return 2
        opts[a[0][2:]] = a[1]
        a = a[2:]
    for k in ('edition', 'version', 'stage1', 'stage2', 'kernel', 'pack'):
        if k not in opts:
            print('mkupdate: --%s is missing' % k, file=sys.stderr)
            return 2
    rd = lambda p: open(p, 'rb').read()
    data = build(opts['edition'], opts['version'], opts.get('build', ''), rd(opts['stage1']),
                 rd(opts['stage2']), rd(opts['kernel']), rd(opts['pack']))
    with open(out, 'wb') as f:
        f.write(data)
    print('mkupdate: %s (%d bytes, SmolOS %s %s)' % (out, len(data), opts['edition'], opts['version']))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
