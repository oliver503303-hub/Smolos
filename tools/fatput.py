#!/usr/bin/env python3
"""fatput.py IMG [--lba N] [dst=src | dst:"text" | dir/ | --account USER PASS | --legacy-account USER PASS | --users SPEC]...

Adds files to the FAT32 partition of an existing SmolOS disk image (tests).
  dst=src           copy the host file src to dst
  dst:"text"        write the literal text (\\n escapes) to dst
  dir/              create the directory
  --account U P     write system/setup.cfg with an account whose password
                    record is PBKDF2-SHA256 (the v5.1 format)
  --legacy-account  the same with the pre-v5.1 FNV-1a hash (tests the
                    upgrade at the next login)
  --users SPEC      v5.4: write system/users.cfg with several accounts and a
                    set-up setup.cfg. SPEC is "name:password:admin|standard
                    [:sharing password],..." (an empty password is allowed)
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

def users_cfg(spec):
    """C:\\system\\users.cfg as src/kernel/users_db.c writes it (PBKDF2-SHA256,
    50000 iterations, NT hash for file sharing, CRC-32 line)."""
    import zlib
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from fuzz_smbd import md4
    lines = []
    uid = 1000
    for item in spec.split(','):
        parts = item.split(':')
        name, pw, kind = parts[0], parts[1], parts[2]
        share = parts[3] if len(parts) > 3 else ''
        rec = ''
        if pw:
            salt = os.urandom(16)
            dk = hashlib.pbkdf2_hmac('sha256', pw.encode(), salt, 50000, 32)
            rec = 'pbkdf2-sha256$50000$%s$%s' % (salt.hex(), dk.hex())
        nt = md4(share.encode('utf-16le')).hex() if share else ''
        lines.append('user=%d:%s:%s:%s:%s' % (uid, name, 'admin' if kind == 'admin' else 'standard', rec, nt))
        uid += 1
    body = ('# SmolOS user accounts (made by tools/fatput.py for a test)\nversion=1\nnext_uid=%d\nwww_editors=0\n' % uid +
            ''.join(l + '\n' for l in lines))
    return (body + 'end=%08x\n' % (zlib.crc32(body.encode()) & 0xFFFFFFFF)).encode()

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
            if a == '--users':
                if fs.resolve('/system')[1] is None:
                    fs.mkdir('/system')
                fs.write_file('/system/users.cfg', users_cfg(args[i + 1]))
                fs.write_file('/system/setup.cfg', b'firstboot=0\ncomputer=SMOLOS-PC\n')
                i += 2; continue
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
