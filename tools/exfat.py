#!/usr/bin/env python3
"""A small exFAT reader (and a writer for the root folder) for the tests.

    v = ExFat(f, lba)           f: an image opened 'rb' (or 'r+b' to add files);
                                lba: the volume's first sector in it
    v.read_file('/a/b.txt')     its bytes (FileNotFoundError if not there)
    v.listdir('/a')             [(name, is_dir, size), ...]
    v.label                     the volume label
    v.dirty                     VolumeFlags' VolumeDirty bit
    v.add_file('name', data)    a new file in the root folder, its clusters
                                contiguous (NoFatChain), on a volume made by
                                mkfs.exfat (tests: a volume SmolOS did not make)

Written from Microsoft's exFAT specification, independently of the kernel's
driver (src/kernel/srv_exfat.c), so the tests can check what the driver
wrote. Names compare as exFAT compares them: UTF-16 units through the
volume's own up-case table (so "Straße" and "STRASSE" are two names, as
Python's upper() would not have it); names outside the BMP (surrogate
pairs) are read whole.
"""
import struct

SEC = 512


class ExFat:
    def __init__(self, f, lba=0):
        self.f, self.base = f, lba * SEC
        b = self._read(0, SEC)
        if b[3:11] != b'EXFAT   ':
            raise ValueError('not an exFAT volume')
        self.bps = 1 << b[108]
        self.spc = 1 << b[109]
        self.cb = self.bps * self.spc
        self.fat_off, self.fat_len, self.heap_off, self.nclus, self.root = struct.unpack_from('<IIIII', b, 80)
        self.flags = struct.unpack_from('<H', b, 106)[0]
        self.dirty = bool(self.flags & 2)
        self.label = ''
        self.bitmap = None
        self._up = None                                              # the up-case table, when first needed
        for t, e in self._entries(self.root, False, None):
            if t == 0x83:
                n = e[1]
                self.label = e[2:2 + 2 * n].decode('utf-16le')
            elif t == 0x81:
                self.bitmap = (struct.unpack_from('<I', e, 20)[0], struct.unpack_from('<Q', e, 24)[0])

    # ---- the disk
    def _read(self, off, n):
        self.f.seek(self.base + off)
        return self.f.read(n)

    def _write(self, off, data):
        self.f.seek(self.base + off)
        self.f.write(data)

    def _clus_off(self, c):
        return (self.heap_off + (c - 2) * self.spc) * self.bps

    def _fat(self, c):
        return struct.unpack('<I', self._read(self.fat_off * self.bps + 4 * c, 4))[0]

    def _chain(self, first, nofat, length):
        """the clusters of a file or folder, in order"""
        out, c = [], first
        n = (length + self.cb - 1) // self.cb if length is not None else None
        while c >= 2 and c < self.nclus + 2 and (n is None or len(out) < n):
            out.append(c)
            if len(out) > self.nclus:
                raise ValueError('a cluster chain loops')
            c = c + 1 if nofat else self._fat(c)
        return out

    def _data(self, first, nofat, length):
        return b''.join(self._read(self._clus_off(c), self.cb) for c in self._chain(first, nofat, length))[:length]

    # ---- folders
    def _entries(self, first, nofat, length):
        """(type, 32 bytes) of each entry of a folder, to the end mark"""
        data = self._data(first, nofat, length) if length is not None else \
            b''.join(self._read(self._clus_off(c), self.cb) for c in self._chain(first, False, None))
        for i in range(0, len(data), 32):
            e = data[i:i + 32]
            if e[0] == 0:
                return
            yield e[0], e

    def _sets(self, first, nofat, length):
        """the File entry sets of a folder: dicts with name, attr, first, nofat, size, valid"""
        ents = list(self._entries(first, nofat, length))
        i = 0
        while i < len(ents):
            t, e = ents[i]
            if t != 0x85:
                i += 1
                continue
            n = e[1]
            if i + n >= len(ents):
                break
            st = ents[i + 1][1]
            if ents[i + 1][0] != 0xC0:
                i += 1
                continue
            nlen = st[3]
            raw = b''.join(ents[i + 2 + k][1][2:32] for k in range((nlen + 14) // 15))[:2 * nlen]
            name = raw.decode('utf-16le', 'surrogatepass')          # (NameLength counts UTF-16 units)
            yield {'name': name, 'attr': struct.unpack_from('<H', e, 4)[0], 'nofat': bool(st[1] & 2),
                   'mtime': struct.unpack_from('<I', e, 12)[0],            # LastModifiedTimestamp (DOS date << 16 | time)
                   'valid': struct.unpack_from('<Q', st, 8)[0], 'first': struct.unpack_from('<I', st, 20)[0],
                   'size': struct.unpack_from('<Q', st, 24)[0]}
            i += 1 + n

    def _key(self, name):
        """a name as exFAT compares it: its UTF-16 units, up-cased by the volume's table"""
        if self._up is None:
            self._up = self._upcase()
        raw = name.encode('utf-16le', 'surrogatepass')
        return tuple(self._up.get(u, u) for u in struct.unpack('<%dH' % (len(raw) // 2), raw))

    def _lookup(self, path):
        cur = {'first': self.root, 'nofat': False, 'size': None, 'attr': 0x10, 'valid': None}
        for part in [p for p in path.replace('\\', '/').split('/') if p]:
            if not cur['attr'] & 0x10:
                return None
            want = self._key(part)
            for s in self._sets(cur['first'], cur['nofat'], cur['size']):
                if self._key(s['name']) == want:
                    cur = s
                    break
            else:
                return None
        return cur

    def listdir(self, path='/'):
        d = self._lookup(path)
        if d is None or not d['attr'] & 0x10:
            raise FileNotFoundError(path)
        return [(s['name'], bool(s['attr'] & 0x10), s['size']) for s in self._sets(d['first'], d['nofat'], d['size'])]

    def walk(self, path='/'):
        """(path, entry dict) of every folder and file under path, folders first"""
        d = self._lookup(path)
        if d is None or not d['attr'] & 0x10:
            raise FileNotFoundError(path)
        todo = [(path.rstrip('/'), d)]
        while todo:
            base, cur = todo.pop(0)
            for s in self._sets(cur['first'], cur['nofat'], cur['size']):
                p = base + '/' + s['name']
                yield p, s
                if s['attr'] & 0x10 and s['first']:
                    todo.append((p, s))

    def read_entry(self, s):
        """the bytes of a file from its entry dict (walk)"""
        if not s['first'] or not s['size']:
            return b''
        data = self._data(s['first'], s['nofat'], s['size'])
        return data[:s['valid']] + b'\0' * (s['size'] - s['valid'])

    def read_file(self, path):
        s = self._lookup(path)
        if s is None or s['attr'] & 0x10:
            raise FileNotFoundError(path)
        if not s['first'] or not s['size']:
            return b''
        data = self._data(s['first'], s['nofat'], s['size'])
        return data[:s['valid']] + b'\0' * (s['size'] - s['valid'])

    # ---- adding a file to the root folder (a fresh volume)
    def _upcase(self):
        for t, e in self._entries(self.root, False, None):
            if t == 0x82:
                first, size = struct.unpack_from('<I', e, 20)[0], struct.unpack_from('<Q', e, 24)[0]
                raw = self._data(first, False, size)
                vals = struct.unpack('<%dH' % (len(raw) // 2), raw)
                table, i, ch = {}, 0, 0
                while i < len(vals):
                    if vals[i] == 0xFFFF and i + 1 < len(vals):      # (a run of characters that map to themselves)
                        ch += vals[i + 1]
                        i += 2
                        continue
                    table[ch] = vals[i]
                    ch += 1
                    i += 1
                return table
        return {}

    def add_file(self, name, data):
        raw = name.encode('utf-16le', 'surrogatepass')
        units = list(struct.unpack('<%dH' % (len(raw) // 2), raw))
        h = 0
        for u in self._key(name):
            for b in (u & 0xFF, u >> 8):
                h = (((h << 15) | (h >> 1)) & 0xFFFF) + b & 0xFFFF
        need = max(1, (len(data) + self.cb - 1) // self.cb) if data else 0
        bm_first, bm_len = self.bitmap
        bm = bytearray(self._data(bm_first, False, bm_len))
        first = 0
        if need:
            run = 0
            for c in range(self.nclus):
                run = run + 1 if not (bm[c // 8] >> (c % 8)) & 1 else 0
                if run == need:
                    first = c - need + 1 + 2
                    break
            if not first:
                raise OSError('the volume is full')
            for c in range(first - 2, first - 2 + need):
                bm[c // 8] |= 1 << (c % 8)
            self._write(self._clus_off(first), data + b'\0' * (need * self.cb - len(data)))
            for i, c in enumerate(self._chain(bm_first, False, bm_len)):   # the bitmap back
                self._write(self._clus_off(c), bytes(bm[i * self.cb:(i + 1) * self.cb]).ljust(self.cb, b'\0'))
        nn = (len(units) + 14) // 15
        ents = bytearray(32 * (2 + nn))
        ents[0], ents[1] = 0x85, 1 + nn
        struct.pack_into('<H', ents, 4, 0x20)                        # archive
        ts = (46 << 25) | (1 << 21) | (1 << 16)                      # 2026-01-01 00:00:00
        struct.pack_into('<III', ents, 8, ts, ts, ts)
        ents[32], ents[33], ents[35] = 0xC0, 0x01 | (0x02 if need else 0), len(units)
        struct.pack_into('<H', ents, 36, h)
        struct.pack_into('<Q', ents, 40, len(data))
        struct.pack_into('<IQ', ents, 52, first, len(data))
        for k in range(nn):
            o = 64 + 32 * k
            ents[o], ents[o + 1] = 0xC1, 0
            chunk = units[15 * k:15 * k + 15]
            struct.pack_into('<%dH' % len(chunk), ents, o + 2, *chunk)
        s = 0
        for i, b in enumerate(ents):
            if i in (2, 3):
                continue
            s = (((s << 15) | (s >> 1)) & 0xFFFF) + b & 0xFFFF
        struct.pack_into('<H', ents, 2, s)
        # the first free run of slots in the root folder (its first cluster only)
        c0 = self._clus_off(self.root)
        raw = self._read(c0, self.cb)
        run, at = 0, None
        for i in range(0, len(raw), 32):
            run = run + 1 if raw[i] < 0x80 else 0
            if run == len(ents) // 32:
                at = i - len(ents) + 32
                break
        if at is None:
            raise OSError('no room in the root folder')
        self._write(c0 + at, bytes(ents))


if __name__ == '__main__':
    import sys
    with open(sys.argv[1], 'rb') as f:
        v = ExFat(f, int(sys.argv[2]) if len(sys.argv) > 2 else 0)
        print('label=%r dirty=%s clusters=%d of %d B' % (v.label, v.dirty, v.nclus, v.cb))
        for n, d, sz in v.listdir(sys.argv[3] if len(sys.argv) > 3 else '/'):
            print('%s %10d %s' % ('d' if d else '-', sz, n))
