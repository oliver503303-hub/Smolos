#!/bin/bash
# SmolOS — every host test of the exFAT driver (src/kernel/srv_exfat.c).
#
#   bash tools/test_exfat.sh [OUTDIR]
#
# 1. tools/test_exfat.c under AddressSanitizer and UndefinedBehaviorSanitizer,
#    every mode ("all": unit, random, big, powercut, fuzz), its images also
#    checked with exfatprogs' fsck.exfat (--fsck).
# 2. Across implementations: a tree the driver writes is read back by
#    tools/exfat.py (written from the specification, apart from the driver)
#    and found clean by fsck.exfat; files tools/exfat.py puts on a volume
#    mkfs.exfat made are read by the driver; a tree the driver writes on
#    mkfs.exfat's volumes is clean for fsck.exfat and read by tools/exfat.py.
#
# Needs gcc, python3 and exfatprogs (mkfs.exfat, fsck.exfat). Prints
# "test_exfat.sh: all passed" and exits 0 when everything passed.
set -u
top=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$(mktemp -d /tmp/test_exfat.XXXXXX)}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$top" || exit 1
fail=0
bin=$out/test_exfat
gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude -Isrc/kernel \
    tools/test_exfat.c -o "$bin" || { echo "test_exfat.sh: the build failed"; exit 1; }

echo "== test_exfat --fsck all (the log: $out/all.log)"
"$bin" --fsck --tmp "$out" all > "$out/all.log" 2>&1 || fail=1
tail -3 "$out/all.log"

echo "== across implementations"
python3 - "$bin" "$out" <<'PY' || fail=1
import os, random, subprocess, sys
sys.path.insert(0, 'tools')
import exfat

drv, out = sys.argv[1], sys.argv[2]
bad = 0


def ok(cond, what):
    global bad
    print(('PASS ' if cond else 'FAIL ') + what, flush=True)
    bad += 0 if cond else 1


def fnv(b):
    h = 0xCBF29CE484222325
    for x in b:
        h = ((h ^ x) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def run(*cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    return r.returncode, (r.stdout + r.stderr).strip()


def fsck(img):
    rc, text = run('fsck.exfat', '-n', img)
    return rc == 0, text[-300:]


def read_manifest(img, lba, man):
    """every folder and file of MAN read with tools/exfat.py: (matched, differ)"""
    good = diff = 0
    with open(img, 'rb') as f:
        v = exfat.ExFat(f, lba)
        for line in open(man, encoding='utf-8'):
            line = line.rstrip('\n')
            if line.startswith('D '):
                try:
                    v.listdir(line[2:])
                    good += 1
                except Exception as e:
                    diff += 1
                    print('  folder %s: %r' % (line[2:], e))
            elif line.startswith('F '):
                size, h, path = line[2:].split(' ', 2)
                try:
                    data = v.read_file(path)
                except Exception as e:
                    data = None
                    print('  file %s: %r' % (path, e))
                if data is not None and len(data) == int(size) and fnv(data) == int(h, 16):
                    good += 1
                else:
                    diff += 1
                    print('  file %s differs' % path)
    return good, diff


def new_image(name, mib):
    img = os.path.join(out, name)
    with open(img, 'wb') as f:
        f.truncate(mib << 20)
    return img


# 1. the driver makes a volume and writes a tree: tools/exfat.py and fsck.exfat
for mib, lba, seed in ((64, 0, 1), (300, 0, 2), (80, 2048, 3)):
    img = os.path.join(out, 'drv-%d-%d.img' % (mib, lba))
    man = img + '.man'
    rc, text = run(drv, 'mkimg', img, str(mib), str(lba))
    ok(rc == 0, 'the driver made a %d MiB volume at sector %d' % (mib, lba))
    rc, text = run(drv, 'seed', img, str(lba), man, str(seed))
    ok(rc == 0, 'the driver wrote a tree on it (%s)' % (text.splitlines()[-1][:120] if text else ''))
    good, diff = read_manifest(img, lba, man)
    ok(good > 0 and diff == 0, 'tools/exfat.py reads what the driver wrote: %d match, %d differ' % (good, diff))
    if lba == 0:
        clean, text = fsck(img)
        ok(clean, 'fsck.exfat finds the driver\'s volume clean' + ('' if clean else ': ' + text))

# 2. mkfs.exfat's volumes, files put there by tools/exfat.py: the driver reads them
rnd = random.Random(7)
for mib, opts in ((64, []), (48, ['-c', '4K']), (200, ['-c', '128K'])):
    img = new_image('mkfs-%d%s.img' % (mib, ''.join(opts)), mib)
    rc, text = run('mkfs.exfat', *opts, img)
    ok(rc == 0, 'mkfs.exfat %s made a %d MiB volume' % (' '.join(opts), mib))
    man = img + '.man'
    with open(img, 'r+b') as f, open(man, 'w', encoding='utf-8') as m:
        v = exfat.ExFat(f, 0)
        for i in range(12):
            size = rnd.choice((0, 1, 511, 512, 4096, 70000, 1 << 20, rnd.randrange(3 << 20)))
            data = bytes(rnd.randrange(256) for _ in range(min(size, 4096))) * (size // 4096 + 1)
            data = data[:size]
            name = 'file %02d of %s.bin' % (i, 'mkfs')
            v.add_file(name, data)
            m.write('F %d %016x /%s\n' % (size, fnv(data), name))
    rc, text = run(drv, 'verify', img, '0', man)
    ok(rc == 0, 'the driver reads what tools/exfat.py put there (%s)' % (text.splitlines()[-1][:120] if text else ''))
    # 3. the driver writes a tree on mkfs.exfat's volume: fsck.exfat, tools/exfat.py
    man2 = img + '.man2'
    rc, text = run(drv, 'seed', img, '0', man2, str(mib))
    ok(rc == 0, 'the driver wrote a tree on mkfs.exfat\'s volume (%s)' % (text.splitlines()[-1][:120] if text else ''))
    clean, text = fsck(img)
    ok(clean, 'fsck.exfat finds it clean' + ('' if clean else ': ' + text))
    good, diff = read_manifest(img, 0, man2)
    ok(good > 0 and diff == 0, 'tools/exfat.py reads it: %d match, %d differ' % (good, diff))
    good, diff = read_manifest(img, 0, man)
    ok(good > 0 and diff == 0, 'the files tools/exfat.py put there are unchanged: %d match, %d differ' % (good, diff))

print('across implementations: %s' % ('all passed' if not bad else '%d failed' % bad))
sys.exit(1 if bad else 0)
PY

if [ $fail = 0 ]; then echo "test_exfat.sh: all passed"; else echo "test_exfat.sh: FAILED (logs in $out)"; fi
exit $fail
