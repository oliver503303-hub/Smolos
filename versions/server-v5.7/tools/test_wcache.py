#!/usr/bin/env python3
"""The RAM write cache on an exFAT volume (Server Edition v5.7).

    python3 tools/test_wcache.py SERVER-IMG OUTDIR [--mib N]

A server on SATA with a second, empty disk: `volume create sata1 data`
makes an exFAT volume on it (C:\\Volumes\\data). Then:
  - a file (--mib, 48 MiB by default) uploaded through File Station
    (HTTPS) into C:\\Volumes\\data: its speed (the network's as much as
    the disk's);
  - held writes: right after a copy on the volume `cache config` shows
    bytes held; 8 s later none (the flush task writes what waited 5 s);
  - the disk's speed: the same copy with the write cache on, off (`cache
    write off`) and on again, timed on the host;
  - a power cut: a.bin uploaded and given time to reach the disk, then
    b.bin uploaded and QEMU killed at once (the RAM cache still holds some
    of it). At the next start the volume is found not put away cleanly,
    checked and repaired; a.bin reads back whole; b.bin is whole, cut
    short or missing, never another file's bytes; after a clean shutdown
    fsck.exfat on the host finds the volume clean.
Writes OUTDIR/checks.txt.
"""
import hashlib, os, shutil, subprocess, sys, tempfile, time, urllib.parse, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_srv as T  # noqa: E402
from qemu_drive import VM  # noqa: E402
from test_vm import Tty, Web  # noqa: E402
import exfat  # noqa: E402

MiB = 1 << 20
HTTP, HTTPS = 16480, 16481


def boot(simg, out, name, disk):
    d = tempfile.mkdtemp(prefix='wc')
    sock = os.path.join(d, 'ttyS0.sock')
    nic = 'user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:%d-:5000,hostfwd=tcp:127.0.0.1:%d-:5001' % (HTTP, HTTPS)
    vm = VM(simg, os.path.join(out, name), serial_sock=sock, mem=1024, disk_bus='sata', disks=[disk], nic_spec=nic)
    vm.start()
    t = Tty(sock)
    vm.wait_serial(T.READY, 180)
    # HTTPS starts once the random generator has enough entropy (network interrupts)
    t0 = time.time()
    while 'listening on port 5001' not in vm.serial() and time.time() - t0 < 120:
        try:
            urllib.request.urlopen('http://127.0.0.1:%d/webapi/state' % HTTP, timeout=2).read()
        except Exception:
            pass
        time.sleep(0.3)
    return vm, t


def upload(w, name, data, timeout=600):
    q = urllib.parse.urlencode({'dir': '/Volumes/data', 'name': name, 'overwrite': '1'})
    t0 = time.time()
    st, j = w.req('POST', '/webapi/upload?' + q, data, ctype='application/octet-stream', timeout=timeout)
    return st, j, time.time() - t0


def kv(text):
    return dict(l.split('=', 1) for l in text.splitlines() if '=' in l and ' ' not in l.split('=', 1)[0])


def main():
    img, out = sys.argv[1], sys.argv[2]
    mib = int(sys.argv[sys.argv.index('--mib') + 1]) if '--mib' in sys.argv else 48
    os.makedirs(out, exist_ok=True)
    ok = T.ok
    simg = os.path.join(out, 'sys.img')
    shutil.copy(img, simg)
    T.fatput(simg, '--users', 'Oliver:secret:admin', 'system/services.cfg:"icmp=1\\nwebadmin=1\\n"')
    disk = os.path.join(out, 'data.img')
    with open(disk, 'wb') as f:
        f.truncate(512 * MiB)
    big = os.urandom(mib * MiB)
    a = os.urandom(3 * MiB + 12345)
    b = bytes(range(251)) * ((6 * MiB) // 251)
    vm, t = boot(simg, out, 'boot1', disk)
    try:
        sh = T.Shell(t, 'Oliver', 'secret')
        got = sh.run('volume create sata1 data', 300)
        ok('made: C:\\Volumes\\data' in got, 'volume create sata1 data (exFAT)', got)
        w = Web(HTTPS)
        ok(w.login('Oliver', 'secret'), 'signed in to the web admin')
        # File Station shows the volume's own size and free space, not C:'s
        st, j = w.req('GET', '/webapi/files?' + urllib.parse.urlencode({'path': '/Volumes/data'}))
        ok(st == 200 and 400 * MiB < j.get('total', 0) <= 512 * MiB and j.get('free', 0) > 400 * MiB,
           'File Station in C:\\Volumes\\data: the volume\'s size and free space (%s of %s MiB free)' % (j.get('free', 0) >> 20, j.get('total', 0) >> 20), (st, j))
        # an upload (the network's speed as much as the disk's), then held writes
        st, j, secs = upload(w, 'big.bin', big)
        ok(st == 200 and j.get('size') == len(big), 'upload of %d MiB into the exFAT volume: %.1f s, %.2f MB/s' % (mib, secs, len(big) / secs / 1e6), j)
        c = kv(sh.run('cache config'))
        ok(c.get('write') == 'on', 'the write cache is on (the default)', c)
        got = sh.run(r'copy C:\Volumes\data\big.bin C:\Volumes\data\held.bin', 600)
        c = kv(sh.run('cache config'))
        ok('copied' in got and int(c.get('held_bytes', '0')) > 0, 'right after a copy, writes are held in memory (%s bytes)' % c.get('held_bytes'), (got, c))
        time.sleep(8)
        c = kv(sh.run('cache config'))
        ok(int(c.get('held_bytes', '1')) == 0, '8 s later everything is on the disk (the flush task)', c)
        # the disk's work alone: a copy on the volume with the write cache on, off, on
        took = {}
        for label, cmd in (('on', None), ('off', 'cache write off'), ('on again', 'cache write on')):
            if cmd:
                got = sh.run(cmd)
                ok(got.startswith('write cache:'), cmd, got)
            t0 = time.time()
            got = sh.run(r'copy C:\Volumes\data\big.bin C:\Volumes\data\copy.bin', 900)
            took[label] = time.time() - t0
            ok('copied' in got, 'a %d MiB copy on the volume, write cache %s: %.1f s (%.2f MB/s)' % (mib, label, took[label], len(big) / took[label] / 1e6), got)
            sh.run(r'del C:\Volumes\data\copy.bin')
        ok(max(took['on'], took['on again']) < took['off'], 'the copy is faster with the write cache (%.1f / %.1f s against %.1f s)' % (took['on'], took['on again'], took['off']))
        # the power cut
        st, j, secs = upload(w, 'a.bin', a)
        ok(st == 200, 'a.bin uploaded', j)
        time.sleep(8)                                    # (on the disk: the flush task)
        st, j, secs = upload(w, 'b.bin', b)
        c = kv(sh.run('cache config'))
        vm.stop()                                        # the power cut, the cache holding b.bin's last writes
        ok(st == 200, 'b.bin uploaded, then the power cut (%s bytes still held in memory)' % c.get('held_bytes'), j)
    finally:
        vm.stop()
    vm, t = boot(simg, out, 'boot2', disk)
    try:
        log = vm.serial()
        ok('[vol] sata1 was not put away cleanly: checked' in log, 'the next start finds the volume not put away cleanly and checks it',
           [l for l in log.splitlines() if '[vol]' in l])
        sh = T.Shell(t, 'Oliver', 'secret')
        got = sh.run('volume check data')
        ok(got.strip().startswith('clean'), 'volume check data: clean after the repair', got)
        T.no_kernel_trouble(sh, vm, 'after the power cut')
        sh.t.send('shutdown\r')                          # (a clean one: the volume put away)
        t0 = time.time()
        while vm.proc.poll() is None and time.time() - t0 < 90:
            time.sleep(0.5)
        ok(vm.proc.poll() is not None, 'a clean shutdown')
    finally:
        vm.stop()
    # on the host
    part = os.path.join(out, 'data-part.img')
    with open(disk, 'rb') as f, open(part, 'wb') as g:
        f.seek(2048 * 512)
        shutil.copyfileobj(f, g)
    r = subprocess.run(['fsck.exfat', '-n', part], capture_output=True, text=True)
    ok(r.returncode == 0, 'on the host: fsck.exfat finds the volume clean', (r.stdout + r.stderr)[-400:])
    with open(part, 'rb') as f:
        v = exfat.ExFat(f, 0)
        ok(not v.dirty, 'on the host: the volume is marked clean')
        ok(v.read_file('/big.bin') == big, 'on the host: big.bin (before the cut) is whole')
        ok(v.read_file('/a.bin') == a, 'on the host: a.bin (on the disk before the cut) is whole')
        try:
            got = v.read_file('/b.bin')
            n = len(got.rstrip(b'\0'))
            ok(got == b or (got[:n] == b[:n] and not got[n:].strip(b'\0')),
               'on the host: b.bin (cut) is whole or a start of itself (%d of %d bytes), never other data' % (n, len(b)))
        except FileNotFoundError:
            ok(True, 'on the host: b.bin (cut) is not there: fine')
    open(os.path.join(out, 'checks.txt'), 'w').write('\n'.join(T.lines) + '\n')
    print('test_wcache: %d passed, %d failed' % (T.passed, T.failed))
    return 1 if T.failed else 0


if __name__ == '__main__':
    sys.exit(main())
