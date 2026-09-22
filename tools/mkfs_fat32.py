#!/usr/bin/env python3
"""mkfs_fat32.py IMG PART_LBA PART_SECTORS [dst=src | dst:"text" | dir/]...

Formats the partition of a SmolOS disk image as FAT32 and seeds it.
  dst=src      copy the host file src to dst (paths use / or \\)
  dst:"text"   write the literal text (\\n escapes) to dst
  dir/         create the directory
"""
import sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fat32 import format_fat32

def main(argv):
    if len(argv) < 4:
        print(__doc__); return 2
    img, lba, sectors = argv[1], int(argv[2]), int(argv[3])
    with open(img, 'r+b') as f:
        fs = format_fat32(f, lba, sectors)
        for spec in argv[4:]:
            if spec.endswith('/'):
                fs.mkdir(spec.rstrip('/'))
            elif '=' in spec.split(':', 1)[0]:
                dst, src = spec.split('=', 1)
                with open(src, 'rb') as s: data = s.read()
                fs.write_file(dst, data, os.path.getmtime(src))
            else:
                dst, text = spec.split(':', 1)
                fs.write_file(dst, text.strip('"').replace('\\n', '\n').replace('\\t', '\t').replace('\\\\', '\\').encode('utf-8'))
        print('mkfs_fat32: %s: %d clusters of %d bytes, %d free' % (img, fs.nclusters, fs.cs, fs.free_clusters()))
    return 0

if __name__ == '__main__':
    sys.exit(main(sys.argv))
