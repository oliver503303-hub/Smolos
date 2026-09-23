#!/usr/bin/env python3
"""fatput.py IMG [--lba N] [dst=src | dst:"text" | dir/ | --account USER PASS | --legacy-account USER PASS]...

Adds files to the FAT32 partition of an existing SmolOS disk image (tests).
  dst=src           copy the host file src to dst
  dst:"text"        write the literal text (\\n escapes) to dst
  dir/              create the directory
  --account U P     write system/setup.cfg with an account whose password
                    record is PBKDF2-SHA256 (the v5.1 format)
  --legacy-account  the same with the pre-v5.1 FNV-1a hash (tests the
                    upgrade at the next login)
"""
import hashlib, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fat32 import Fat32

def fnv(pw):
    h = 0xCBF29CE484222325
    for b in b'smolos-setup-v1|' + pw.encode():
        h ^= b
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h

def setup_cfg(user, pw, legacy):
    if legacy:
        rec = '%x' % fnv(pw)
    else:
        salt = os.urandom(16)
        dk = hashlib.pbkdf2_hmac('sha256', pw.encode(), salt, 20000, 32)
        rec = 'pbkdf2-sha256$20000$%s$%s' % (salt.hex(), dk.hex())
    return ('firstboot=0\ncomputer=SMOLOS-PC\nuser=%s\npwhash=%s\n' % (user, rec)).encode()

def main(argv):
    if len(argv) < 3:
        print(__doc__); return 2
    img = argv[1]; args = argv[2:]; lba = 6144
    if args[:1] == ['--lba']:
        lba = int(args[1]); args = args[2:]
    with open(img, 'r+b') as f:
        fs = Fat32(f, lba)
        i = 0
        while i < len(args):
            a = args[i]
            if a in ('--account', '--legacy-account'):
                if fs.resolve('/system')[1] is None:
                    fs.mkdir('/system')
                fs.write_file('/system/setup.cfg', setup_cfg(args[i + 1], args[i + 2], a == '--legacy-account'))
                i += 3; continue
            if a.endswith('/'):
                fs.mkdir('/' + a.strip('/').replace('\\', '/'))
            elif ':"' in a or (':' in a and '=' not in a):
                dst, text = a.split(':', 1)
                fs.write_file('/' + dst.replace('\\', '/').lstrip('/'), text.strip('"').encode().decode('unicode_escape').encode())
            else:
                dst, src = a.split('=', 1)
                fs.write_file('/' + dst.replace('\\', '/').lstrip('/'), open(src, 'rb').read())
            i += 1
    return 0

if __name__ == '__main__':
    sys.exit(main(sys.argv))
