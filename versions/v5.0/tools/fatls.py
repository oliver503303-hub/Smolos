#!/usr/bin/env python3
"""fatls.py IMG PART_LBA [path]         list the tree (or a directory)
   fatls.py IMG PART_LBA --cat path    print a file
   fatls.py IMG PART_LBA --get path out save a file
   fatls.py IMG PART_LBA --check       walk everything, verify chains, report"""
import sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fat32 import Fat32, ATTR_DIR

def main(argv):
    if len(argv) < 3: print(__doc__); return 2
    with open(argv[1], 'rb') as f:
        fs = Fat32(f, int(argv[2]))
        rest = argv[3:]
        if rest and rest[0] == '--cat':
            sys.stdout.buffer.write(fs.read_file(rest[1])); return 0
        if rest and rest[0] == '--get':
            open(rest[2], 'wb').write(fs.read_file(rest[1])); return 0
        if rest and rest[0] == '--check':
            files = dirs = total = 0
            for p, a, s in fs.walk('/'):
                if a & ATTR_DIR: dirs += 1
                else:
                    files += 1; total += s
                    data = fs.read_file(p)
                    if len(data) != s: print('BAD SIZE', p, len(data), s); return 1
            print('ok: %d files (%d bytes), %d dirs, %d/%d clusters free' % (files, total, dirs, fs.free_clusters(), fs.nclusters))
            return 0
        path = rest[0] if rest else '/'
        for p, a, s in fs.walk(path) if not rest else [(path.rstrip('/') + '/' + n, a, s) for n, a, s in fs.listdir(path)]:
            print('%s %10d  %s' % ('d' if a & ATTR_DIR else '-', s, p))
    return 0

if __name__ == '__main__':
    sys.exit(main(sys.argv))
