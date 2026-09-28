#!/usr/bin/env python3
"""fat32.py — a small host-side FAT32 library for SmolOS images.

Used by the build (tools/mkfs_fat32.py) to format the partition of the
shipped disk image and seed it, and by the tests (tools/fatls.py) to
list and extract what the kernel wrote, so the driver is checked
against an independent implementation. Supports long file names,
directories, any cluster size, and volumes far smaller than the
65525-cluster minimum the spec asks for (the kernel driver and Linux
both trust the boot sector, not the cluster count).
"""
import struct, time, os

ATTR_RO, ATTR_HID, ATTR_SYS, ATTR_VOL, ATTR_DIR, ATTR_ARCH = 1, 2, 4, 8, 0x10, 0x20
ATTR_LFN = 0x0F

def _dos_time(t=None):
    tm = time.localtime(t if t is not None else time.time())
    d = ((tm.tm_year - 1980) << 9) | (tm.tm_mon << 5) | tm.tm_mday
    h = (tm.tm_hour << 11) | (tm.tm_min << 5) | (tm.tm_sec // 2)
    return h, d

def lfn_checksum(short):
    s = 0
    for c in short:
        s = ((s & 1) << 7) + (s >> 1) + c
        s &= 0xFF
    return s

class Fat32:
    def __init__(self, f, part_lba):
        self.f = f
        self.base = part_lba * 512
        f.seek(self.base)
        bs = f.read(512)
        (self.bps, self.spc, self.reserved, self.nfats) = struct.unpack_from('<HBHB', bs, 11)
        self.total = struct.unpack_from('<I', bs, 32)[0]
        self.fatsz = struct.unpack_from('<I', bs, 36)[0]
        self.root = struct.unpack_from('<I', bs, 44)[0]
        self.fsinfo = struct.unpack_from('<H', bs, 48)[0]
        if bs[510:512] != b'\x55\xAA' or self.bps != 512 or self.fatsz == 0:
            raise ValueError('not a FAT32 boot sector')
        self.cs = self.bps * self.spc
        self.fat_off = self.reserved * self.bps
        self.data_off = (self.reserved + self.nfats * self.fatsz) * self.bps
        self.nclusters = (self.total - self.reserved - self.nfats * self.fatsz) // self.spc

    # ---- FAT ----
    def fat_get(self, n):
        self.f.seek(self.base + self.fat_off + n * 4)
        return struct.unpack('<I', self.f.read(4))[0] & 0x0FFFFFFF
    def fat_set(self, n, v):
        self._count_unknown()
        for k in range(self.nfats):
            self.f.seek(self.base + self.fat_off + k * self.fatsz * self.bps + n * 4)
            self.f.write(struct.pack('<I', v & 0x0FFFFFFF))
    def chain(self, start):
        out = []
        c = start
        while 2 <= c < 0x0FFFFFF8 and len(out) < self.nclusters + 2:
            out.append(c)
            c = self.fat_get(c)
        return out
    def _count_unknown(self):
        # v5.5: SmolOS trusts FSInfo's free count on a volume that was put
        # away cleanly; this tool does not keep the count, so it says
        # "unknown" once it changes the FAT (the kernel counts again)
        if getattr(self, '_fsi_done', False) or not self.fsinfo:
            return
        self._fsi_done = True
        pos = self.base + self.fsinfo * 512
        self.f.seek(pos)
        fsi = bytearray(self.f.read(512))
        if fsi[0:4] == b'RRaA':
            struct.pack_into('<I', fsi, 488, 0xFFFFFFFF)
            self.f.seek(pos)
            self.f.write(fsi)

    def alloc(self, prev=0):
        for n in range(2, self.nclusters + 2):
            if self.fat_get(n) == 0:
                self.fat_set(n, 0x0FFFFFFF)
                if prev: self.fat_set(prev, n)
                self.f.seek(self.cluster_off(n)); self.f.write(b'\0' * self.cs)
                return n
        raise RuntimeError('disk full')
    def free_chain(self, start):
        for c in self.chain(start): self.fat_set(c, 0)
    def cluster_off(self, n):
        return self.base + self.data_off + (n - 2) * self.cs

    # ---- raw cluster I/O ----
    def read_chain(self, start, size=None):
        data = b''
        for c in self.chain(start):
            self.f.seek(self.cluster_off(c)); data += self.f.read(self.cs)
        return data if size is None else data[:size]
    def write_chain(self, data):
        """Allocate a fresh chain for data; returns first cluster (0 if empty)."""
        if not data: return 0
        first = prev = 0
        for i in range(0, len(data), self.cs):
            c = self.alloc(prev)
            if not first: first = c
            self.f.seek(self.cluster_off(c)); self.f.write(data[i:i + self.cs].ljust(self.cs, b'\0'))
            prev = c
        return first

    # ---- directories ----
    def read_dir(self, cluster):
        """Yields (name, attr, first_cluster, size, raw_index_list)."""
        raw = self.read_chain(cluster)
        lfn = {}
        for i in range(0, len(raw), 32):
            e = raw[i:i + 32]
            if e[0] == 0: break
            if e[0] == 0xE5: lfn = {}; continue
            if e[11] == ATTR_LFN:
                seq = e[0] & 0x1F
                chars = e[1:11] + e[14:26] + e[28:32]
                lfn[seq] = chars
                continue
            name = None
            if lfn:
                s = b''.join(lfn[k] for k in sorted(lfn))
                name = s.decode('utf-16-le', 'replace').split('￿')[0].rstrip('\0')
            if name is None:
                base = e[0:8].decode('ascii', 'replace').rstrip()
                ext = e[8:11].decode('ascii', 'replace').rstrip()
                if e[0] == 0x05: base = '\xe5' + base[1:]
                name = base + ('.' + ext if ext else '')
                if e[12] & 0x08: base = base.lower()
                if e[12] & 0x10: ext = ext.lower()
                name = base + ('.' + ext if ext else '')
            lfn = {}
            first = (struct.unpack_from('<H', e, 20)[0] << 16) | struct.unpack_from('<H', e, 26)[0]
            size = struct.unpack_from('<I', e, 28)[0]
            yield name, e[11], first, size, i // 32

    def lookup(self, dir_cluster, name):
        for n, attr, first, size, idx in self.read_dir(dir_cluster):
            if n.lower() == name.lower(): return attr, first, size, idx
        return None

    def resolve(self, path):
        """Returns (dir_cluster_of_parent, entry) for a path; entry None if missing."""
        parts = [p for p in path.replace('\\', '/').split('/') if p]
        cur = self.root
        for i, p in enumerate(parts):
            e = self.lookup(cur, p)
            if e is None:
                if i == len(parts) - 1: return cur, None
                raise FileNotFoundError(path)
            attr, first, size, idx = e
            if i == len(parts) - 1: return cur, e
            if not attr & ATTR_DIR: raise NotADirectoryError(path)
            cur = first
        return cur, (ATTR_DIR, self.root, 0, -1)

    def _short_name(self, dir_cluster, name):
        """8.3 alias: uppercase, invalid chars replaced, ~N when needed."""
        base, _, ext = name.rpartition('.') if '.' in name else (name, '', '')
        if not base: base, ext = ext, ''
        def clean(s):
            return ''.join(c if c.isalnum() or c in '_-' else '_' for c in s.upper())
        b, x = clean(base), clean(ext)[:3]
        needs_tilde = len(b) > 8 or clean(base) != base.upper() or len(clean(ext)) > 3 or '.' in base
        fits = (b.ljust(8) + x.ljust(3)).encode('ascii')
        if not needs_tilde and self._short_free(dir_cluster, fits):
            return fits, (name == name.lower() and base == base.lower())
        for n in range(1, 1000):
            tail = ('~%d' % n)
            cand = (b[:8 - len(tail)] + tail).ljust(8) + x.ljust(3)
            if self._short_free(dir_cluster, cand.encode('ascii')):
                return cand.encode('ascii'), False
        raise RuntimeError('no short name')
    def _short_free(self, dir_cluster, short):
        raw = self.read_chain(dir_cluster)
        for i in range(0, len(raw), 32):
            e = raw[i:i + 32]
            if e[0] == 0: return True
            if e[0] != 0xE5 and e[11] != ATTR_LFN and e[0:11] == short: return False
        return True

    def _add_entries(self, dir_cluster, entries):
        """Write consecutive 32-byte entries into the directory, growing it."""
        raw = bytearray(self.read_chain(dir_cluster))
        need = len(entries)
        # find a run of free slots
        run = 0; start = None
        for i in range(0, len(raw), 32):
            if raw[i] in (0, 0xE5):
                if run == 0: start = i
                run += 1
                if run == need: break
                if raw[i] == 0:
                    # everything after an end marker is free
                    run = need; break
            else:
                run = 0; start = None
        if run < need:
            # grow the directory by a cluster
            chain = self.chain(dir_cluster)
            self.alloc(chain[-1])
            raw += b'\0' * self.cs
            if start is None: start = len(raw) - self.cs
        for k, e in enumerate(entries):
            raw[start + 32 * k:start + 32 * k + 32] = e
        # write back
        chain = self.chain(dir_cluster)
        for k, c in enumerate(chain):
            self.f.seek(self.cluster_off(c)); self.f.write(bytes(raw[k * self.cs:(k + 1) * self.cs]))

    def _make_entries(self, dir_cluster, name, attr, first, size, mtime=None):
        short, lower = self._short_name(dir_cluster, name)
        h, d = _dos_time(mtime)
        main = bytearray(32)
        main[0:11] = short
        main[11] = attr
        main[12] = 0x18 if lower else 0
        struct.pack_into('<HHH', main, 14, h, d, d)      # create time/date, access date
        struct.pack_into('<H', main, 20, first >> 16)
        struct.pack_into('<HH', main, 22, h, d)
        struct.pack_into('<H', main, 26, first & 0xFFFF)
        struct.pack_into('<I', main, 28, size)
        entries = []
        if not lower and short.decode('ascii').rstrip() != (name.upper().replace('.', '') if False else None):
            pass
        need_lfn = True
        b8 = short[:8].decode('ascii').rstrip(); x3 = short[8:].decode('ascii').rstrip()
        if (b8 + ('.' + x3 if x3 else '')) == name.upper() and '~' not in b8:
            need_lfn = name != name.upper() and name != name.lower()
            if lower: need_lfn = False
            elif name == name.upper(): need_lfn = False
        if need_lfn:
            cs = lfn_checksum(short)
            u = name.encode('utf-16-le') + b'\0\0'
            if len(u) % 26: u += b'\xff' * (26 - len(u) % 26)
            n = len(u) // 26
            for i in range(n - 1, -1, -1):
                chunk = u[i * 26:(i + 1) * 26]
                e = bytearray(32)
                e[0] = (i + 1) | (0x40 if i == n - 1 else 0)
                e[1:11] = chunk[0:10]; e[11] = ATTR_LFN; e[12] = 0; e[13] = cs
                e[14:26] = chunk[10:22]; e[26:28] = b'\0\0'; e[28:32] = chunk[22:26]
                entries.append(bytes(e))
        entries.append(bytes(main))
        return entries

    def mkdir(self, path, mtime=None):
        parent, e = self.resolve(path)
        if e is not None: return e[1]
        name = [p for p in path.replace('\\', '/').split('/') if p][-1]
        c = self.alloc()
        # . and ..
        h, d = _dos_time(mtime)
        def dot(nm, first):
            m = bytearray(32); m[0:11] = nm; m[11] = ATTR_DIR
            struct.pack_into('<HHH', m, 14, h, d, d); struct.pack_into('<H', m, 20, first >> 16)
            struct.pack_into('<HH', m, 22, h, d); struct.pack_into('<H', m, 26, first & 0xFFFF)
            return bytes(m)
        pc = 0 if parent == self.root else parent
        self.f.seek(self.cluster_off(c)); self.f.write(dot(b'.          ', c) + dot(b'..         ', pc))
        self._add_entries(parent, self._make_entries(parent, name, ATTR_DIR, c, 0, mtime))
        return c

    def write_file(self, path, data, mtime=None):
        parent, e = self.resolve(path)
        if e is not None: self.unlink(path)
        name = [p for p in path.replace('\\', '/').split('/') if p][-1]
        first = self.write_chain(data)
        self._add_entries(parent, self._make_entries(parent, name, ATTR_ARCH, first, len(data), mtime))

    def unlink(self, path):
        parent, e = self.resolve(path)
        if e is None: raise FileNotFoundError(path)
        attr, first, size, idx = e
        raw = bytearray(self.read_chain(parent))
        # mark the entry and the LFN entries before it
        i = idx
        raw[i * 32] = 0xE5
        j = i - 1
        while j >= 0 and raw[j * 32 + 11] == ATTR_LFN and raw[j * 32] != 0xE5:
            raw[j * 32] = 0xE5; j -= 1
        for k, c in enumerate(self.chain(parent)):
            self.f.seek(self.cluster_off(c)); self.f.write(bytes(raw[k * self.cs:(k + 1) * self.cs]))
        if first: self.free_chain(first)

    def read_file(self, path):
        parent, e = self.resolve(path)
        if e is None: raise FileNotFoundError(path)
        attr, first, size, idx = e
        return self.read_chain(first, size) if first else b''

    def listdir(self, path='/'):
        parent, e = self.resolve(path) if path.strip('/\\') else (None, (ATTR_DIR, self.root, 0, -1))
        if e is None or not e[0] & ATTR_DIR: raise NotADirectoryError(path)
        return [(n, a, s) for n, a, first, s, idx in self.read_dir(e[1]) if n not in ('.', '..') and not a & ATTR_VOL]

    def walk(self, path='/'):
        for n, a, s in self.listdir(path):
            p = (path.rstrip('/') + '/' + n)
            yield p, a, s
            if a & ATTR_DIR:
                yield from self.walk(p)

    def free_clusters(self):
        return sum(1 for n in range(2, self.nclusters + 2) if self.fat_get(n) == 0)


def format_fat32(f, part_lba, part_sectors, label='SMOLOS', cluster_bytes=None):
    """Write a FAT32 boot sector, FSInfo, backup, FATs and an empty root."""
    if cluster_bytes is None:
        mib = part_sectors * 512 // (1024 * 1024)
        cluster_bytes = 512 if mib <= 64 else 1024 if mib <= 256 else 4096
    spc = cluster_bytes // 512
    reserved = 32
    nfats = 2
    # iterate: fatsz depends on the cluster count which depends on fatsz
    fatsz = 1
    for _ in range(4):
        clusters = (part_sectors - reserved - nfats * fatsz) // spc
        fatsz = ((clusters + 2) * 4 + 511) // 512
    clusters = (part_sectors - reserved - nfats * fatsz) // spc
    bs = bytearray(512)
    bs[0:3] = b'\xEB\x58\x90'; bs[3:11] = b'SMOLOS  '
    struct.pack_into('<HBHBHHBHHHII', bs, 11, 512, spc, reserved, nfats, 0, 0, 0xF8, 0, 63, 255, part_lba, part_sectors)
    struct.pack_into('<IHHIHH', bs, 36, fatsz, 0, 0, 2, 1, 6)
    bs[64] = 0x80; bs[66] = 0x29
    struct.pack_into('<I', bs, 67, 0x534D4F4C)
    bs[71:82] = label.upper().ljust(11)[:11].encode('ascii'); bs[82:90] = b'FAT32   '
    bs[510:512] = b'\x55\xAA'
    fsi = bytearray(512)
    struct.pack_into('<I', fsi, 0, 0x41615252); struct.pack_into('<I', fsi, 484, 0x61417272)
    struct.pack_into('<II', fsi, 488, clusters - 1, 3); fsi[510:512] = b'\x55\xAA'
    base = part_lba * 512
    f.seek(base); f.write(b'\0' * (reserved * 512))
    f.seek(base); f.write(bs); f.write(fsi)
    f.seek(base + 6 * 512); f.write(bs); f.write(fsi)
    for k in range(nfats):
        f.seek(base + (reserved + k * fatsz) * 512)
        f.write(b'\0' * (fatsz * 512))
        f.seek(base + (reserved + k * fatsz) * 512)
        f.write(struct.pack('<III', 0x0FFFFFF8, 0x0FFFFFFF, 0x0FFFFFFF))   # media, EOC, root EOC
    data = base + (reserved + nfats * fatsz) * 512
    f.seek(data); f.write(b'\0' * cluster_bytes)                          # root cluster (2)
    return Fat32(f, part_lba)
