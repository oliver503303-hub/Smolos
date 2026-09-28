#!/usr/bin/env python3
"""Growing C: over a bigger disk (tools/test_grow.py, v5.5).

    python3 tools/test_grow.py IMG OUTDIR
    python3 tools/test_grow.py DESKTOP-IMG OUTDIR desktop

IMG is the Server edition's disk image. Each case prepares a copy with
known files (a 3 MB file, folders six deep, an empty file, long names,
400 files in one folder, fixed modification times), makes the disk file
bigger (as Proxmox's disk resize does), boots it, and then reads the disk
on the host (tools/fat32.py) to check that C: now fills the disk (MBR,
FAT32 boot sector, 4 KiB clusters) and that every folder and file came
back with the same size, contents and time:

  new       no account yet: C: grows by itself at the first start
  asked     accounts, C:\\system\\grow-c present: grows; the flag is gone
  notasked  accounts, no flag: C: stays as it is, the log says why
  cut       as "asked", but QEMU is killed (a power cut) right after the
            formatting starts; the next start must finish it from the
            copy at the end of the disk
  again     a grown disk boots without growing again
  forged    C: covers the disk's last sector (as Setup makes it) and a
            valid-looking grow header is planted there: ignored
  web       accounts, no flag: in the web admin (headless Chromium,
            tools/storage_ui_check.js) Storage Manager shows the unused
            space; Expand C:, Restart now; the next start grows C:

With "desktop" IMG is the Desktop Edition's image (build/smolos.img),
which never grows C: by itself: "new" checks that it does not; then
again, notasked, asked, count, forged, cut as above, and "terminal"
(an Administrator types "disk grow" and "restart", over SSH) instead
of "web".

Writes OUTDIR/checks.txt; the last line reads "test_grow: N passed, 0 failed".
"""
import hashlib, os, shutil, struct, subprocess, sys, time

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
from fat32 import Fat32  # noqa: E402
import exfat  # noqa: E402
from qemu_drive import VM  # noqa: E402

LBA = 6144
passed = failed = 0
lines = []
DESKTOP = False                           # the Desktop Edition's image (argument 3)
READY = 'listening on port 5000'          # the boot has finished (desktop: the Welcome screen)


def ok(cond, what, detail=''):
    global passed, failed
    if cond:
        passed += 1
        lines.append('PASS ' + what)
    else:
        failed += 1
        lines.append('FAIL ' + what + (': ' + str(detail)[:300] if detail else ''))
    print(lines[-1], flush=True)


def is_exfat(img):
    with open(img, 'rb') as f:
        f.seek(LBA * 512)
        return f.read(11)[3:11] == b'EXFAT   '


def tree(img):
    """{path: (is_dir, size, sha256, (mtime, mdate))} of C: (FAT32 or, v5.7, exFAT)"""
    out = {}
    if is_exfat(img):
        with open(img, 'rb') as f:
            v = exfat.ExFat(f, LBA)
            for p, s in v.walk('/'):
                when = (s['mtime'] & 0xFFFF, s['mtime'] >> 16)   # (the same DOS time and date words as FAT's)
                if s['attr'] & 0x10:
                    out[p] = (True, 0, '', when)
                else:
                    out[p] = (False, s['size'], hashlib.sha256(v.read_entry(s)).hexdigest(), when)
        return out
    with open(img, 'rb') as f:
        fs = Fat32(f, LBA)

        def walk(cluster, path):
            raw = fs.read_chain(cluster)
            for name, attr, first, size, idx in list(fs.read_dir(cluster)):
                if name in ('.', '..') or attr & 0x08:
                    continue
                e = raw[idx * 32:idx * 32 + 32]
                when = struct.unpack_from('<HH', e, 22)
                p = path + '/' + name
                if attr & 0x10:
                    out[p] = (True, 0, '', when)
                    walk(first, p)
                else:
                    data = fs.read_chain(first, size) if first else b''
                    out[p] = (False, size, hashlib.sha256(data).hexdigest(), when)
        walk(fs.root, '')
    return out


def layout(img):
    with open(img, 'rb') as f:
        mbr = f.read(512)
        start, length = struct.unpack_from('<II', mbr, 446 + 8)
        f.seek(start * 512)
        bs = f.read(512)
        f.seek(0, 2)
        total = f.tell() // 512
        f.seek((total - 1) * 512)
        last = f.read(512)
    if bs[3:11] == b'EXFAT   ':                     # v5.7: VolumeLength, SectorsPerClusterShift
        return {'start': start, 'len': length, 'total': total, 'cluster': 512 << bs[109],
                'fat_sectors': struct.unpack_from('<Q', bs, 72)[0], 'last': last, 'fs': 'exFAT', 'type': mbr[446 + 4]}
    spc = bs[13]
    tot32 = struct.unpack_from('<I', bs, 32)[0]
    return {'start': start, 'len': length, 'total': total, 'cluster': spc * 512, 'fat_sectors': tot32, 'last': last,
            'fs': 'FAT32', 'type': mbr[446 + 4]}


def prepare(src, dst, users, flag, big=3):
    shutil.copy(src, dst)
    if users:
        subprocess.run([sys.executable, os.path.join(TOOLS, 'fatput.py'), dst, '--users', 'Oliver:secret:admin,Bob:bobpw:standard'],
                       check=True, stdout=subprocess.DEVNULL)
    t = 1600000000                                  # 2020-09-13, an even second
    with open(dst, 'r+b') as f:
        fs = Fat32(f, LBA)
        fs.mkdir('/grow', mtime=t)
        fs.write_file('/grow/big.bin', hashlib.sha256(b'grow').digest() * (big * 1024 * 1024 // 32), mtime=t + 2)
        fs.write_file('/grow/empty.txt', b'', mtime=t + 4)
        fs.write_file('/grow/A file with a rather long name, more than 13 characters.txt', b'long name\n', mtime=t + 6)
        p = '/grow'
        for d in range(6):
            p += '/level%d' % d
            fs.mkdir(p, mtime=t + 100 + d * 2)
            fs.write_file(p + '/note.txt', ('depth %d\n' % d).encode() * (d + 1), mtime=t + 200 + d * 2)
        fs.mkdir('/many', mtime=t + 300)
        for i in range(400):
            fs.write_file('/many/file%03d.txt' % i, os.urandom(i * 7 % 1500), mtime=t + 400 + 2 * i)
        if flag:
            fs.write_file('/system/grow-c', b'grow C: to the whole disk at the next start\n')


def enlarge(img, mib):
    with open(img, 'r+b') as f:
        f.truncate(mib * 1024 * 1024)


def boot(img, out, name, until, timeout=240, kill_at=None):
    vm = VM(img, os.path.join(out, name))
    vm.start()
    try:
        if kill_at:
            vm.wait_serial(kill_at, timeout)
            vm.proc.kill()                          # a power cut
            vm.proc.wait()
            return vm.serial()
        vm.wait_serial(until, timeout)
        time.sleep(1)
        return vm.serial()
    finally:
        vm.stop()


def expect_same(before, after, what, flag_gone=False):
    b = dict(before)
    if flag_gone:
        b.pop('/system/grow-c', None)
        ok('/system/grow-c' not in after, what + ': the grow request is gone')
    # (what the running system adds at its start, logs and the web
    # site's pages, is not compared: every entry that was there must be)
    missing = sorted(set(b) - set(after))
    diff = sorted(p for p in b if p in after and b[p] != after[p])
    ok(not missing and not diff, what + ': every folder and file came back the same (%d entries)' % len(b),
       'missing %s differ %s' % (missing[:5], [(p, b[p], after.get(p)) for p in diff[:3]]))


def check_grown(img, mib, what, fs='FAT32'):
    L = layout(img)
    want = L['total'] - 1 - L['start']
    ok(L['fs'] == fs and L['type'] == (0x07 if fs == 'exFAT' else 0x0C), what + ': C: is %s (partition type %s)' % (fs, '07h' if fs == 'exFAT' else '0Ch'),
       (L['fs'], hex(L['type'])))
    ok(L['start'] == LBA and L['len'] == want and L['fat_sectors'] == want,
       what + ': C: runs to the last sector but one (MBR and %s agree)' % L['fs'], L)
    # (FAT32: 4 KiB above 256 MiB; exFAT as Windows: 32 KiB from 256 MiB to 32 GiB)
    ok(L['cluster'] == (32768 if fs == 'exFAT' else 4096), what + ': %d KiB clusters on the bigger C:' % (L['cluster'] // 1024), L['cluster'])
    ok(L['last'] == b'\0' * 512, what + ': the grow header is cleared')


def forged_case(src, out):
    import zlib
    img = os.path.join(out, 'forged.img')
    prepare(src, img, users=True, flag=False)
    before = tree(img)
    L = layout(img)
    ok(L['start'] + L['len'] == L['total'], 'forged: C: runs to the last sector of the disk', L)
    # a "copy of C:" holding one planted file, and a header that is valid
    # in every way (magic, version, SHA-256s) in the last sector
    path = b'/system/owned.txt'
    data = b'planted by a forged grow header\n'
    arch = bytes([2, len(path) & 255, len(path) >> 8]) + struct.pack('<II', 0, len(data)) + path + data + b'\0'
    last = L['total'] - 1
    alba = last - 8
    h = bytearray(512)
    h[0:8] = b'SMOLGROW'
    struct.pack_into('<IIIII', h, 8, 1, alba, len(arch), L['start'], last - L['start'])
    h[28:60] = hashlib.sha256(arch).digest()
    h[60:92] = hashlib.sha256(bytes(h[:60])).digest()
    with open(img, 'r+b') as f:
        f.seek(alba * 512); f.write(arch.ljust(8 * 512, b'\0'))
        f.seek(last * 512); f.write(bytes(h))
    log = boot(img, out, 'forged', READY)
    ok('interrupted grow' not in log and '[storage] formatting' not in log, 'forged: the header inside C: is ignored', log[-500:])
    after = tree(img)
    ok('/system/owned.txt' not in after, 'forged: nothing planted')
    expect_same(before, after, 'forged')


def fsinfo(img):
    """(marker, count, clean bit, free clusters counted here)"""
    with open(img, 'rb') as f:
        fs = Fat32(f, LBA)
        f.seek(fs.base + fs.fsinfo * 512)
        fsi = f.read(512)
        f.seek(fs.base + fs.fat_off + 4)
        fat1 = struct.unpack('<I', f.read(4))[0]
        return fsi[4:12] == b'SMOLFREE', struct.unpack_from('<I', fsi, 488)[0], bool(fat1 & 0x08000000), fs.free_clusters()


def freecount_case(src, out):
    """the free cluster count survives a clean shutdown, not a power cut"""
    img = os.path.join(out, 'count.img')
    prepare(src, img, users=True, flag=False)
    m, cnt, clean, real = fsinfo(img)
    ok(not m and cnt == 0xFFFFFFFF, 'count: files added by the image tools leave the count unknown', (m, hex(cnt)))
    vm = VM(img, os.path.join(out, 'count1'))
    vm.start()
    try:
        vm.wait_serial(READY, 120)
        m, cnt, clean, real = fsinfo(img)
        ok(not m and not clean, 'count: while C: is in use it is marked so (no marker, not clean)', (m, clean))
        vm.cmd('system_powerdown')
        t0 = time.time()
        while vm.proc.poll() is None and time.time() - t0 < 60:
            time.sleep(0.3)
    finally:
        vm.stop()
    m, cnt, clean, real = fsinfo(img)
    ok(m and clean and cnt == real, 'count: a clean shutdown writes the right count (%d free clusters)' % real, (m, clean, cnt, real))
    log = boot(img, out, 'count2', READY, kill_at=READY)
    m, cnt, clean, real2 = fsinfo(img)
    ok(not m and not clean, 'count: after a power cut the count is not trusted', (m, clean))
    vm = VM(img, os.path.join(out, 'count3'))
    vm.start()
    try:
        vm.wait_serial(READY, 120)
        mib = [l for l in vm.serial().splitlines() if '[vfs] C: is FAT32' in l]
        vm.cmd('system_powerdown')
        t0 = time.time()
        while vm.proc.poll() is None and time.time() - t0 < 60:
            time.sleep(0.3)
    finally:
        vm.stop()
    m, cnt, clean, real3 = fsinfo(img)
    ok(m and clean and cnt == real3, 'count: counted again after the power cut, right at the next shutdown', (m, clean, cnt, real3, mib))


def web_case(src, out):
    import urllib.request
    img = os.path.join(out, 'web.img')
    prepare(src, img, users=True, flag=False)
    before = tree(img)
    enlarge(img, 768)
    nic = 'user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:15520-:5000,hostfwd=tcp:127.0.0.1:15521-:5001'
    vm = VM(img, os.path.join(out, 'web1'), nic_spec=nic)
    vm.start()
    try:
        vm.wait_serial('listening on port 5000', 120)
        t0 = time.time()
        while 'listening on port 5001' not in vm.serial() and time.time() - t0 < 120:   # (HTTPS waits for entropy)
            try:
                urllib.request.urlopen('http://127.0.0.1:15520/webapi/state', timeout=2).read()
            except Exception:
                pass
            time.sleep(0.3)
        env = dict(os.environ)
        env['NODE_PATH'] = subprocess.run(['npm', 'root', '-g'], capture_output=True, text=True).stdout.strip()
        r = subprocess.run(['node', os.path.join(TOOLS, 'storage_ui_check.js'), out, 'https://127.0.0.1:15521', 'Oliver', 'secret'],
                           capture_output=True, text=True, env=env, timeout=300)
        with open(os.path.join(out, 'storage_ui.txt'), 'w') as f:
            f.write(r.stdout + r.stderr)
        ok(r.returncode == 0 and 'storage_ui_check:' in r.stdout, 'web: Storage Manager, Expand C:, Restart now (Chromium)', r.stdout[-600:])
        t0 = time.time()
        while vm.proc.poll() is None and time.time() - t0 < 90:
            time.sleep(0.3)
        ok(vm.proc.poll() is not None and 'asked to grow C: at the next start' in vm.serial(), 'web: the request is logged and the server restarts', vm.serial()[-400:])
    finally:
        vm.stop()
    log = boot(img, out, 'web2', 'listening on port 5000')
    ok('(an Administrator asked)' in log and 'C: now fills the disk' in log, 'web: the next start grows C:', log[-600:])
    check_grown(img, 768, 'web')
    expect_same(before, tree(img), 'web')


def terminal_case(src, out):
    """the Desktop Edition: an Administrator types "disk grow", then
    "restart" (over SSH here: the Terminal's commands)"""
    sys.path.insert(0, TOOLS)
    from test_vm import ssh
    img = os.path.join(out, 'terminal.img')
    prepare(src, img, users=True, flag=False)
    subprocess.run([sys.executable, os.path.join(TOOLS, 'fatput.py'), img, 'system/services.cfg:"icmp=1\\nssh=1\\n"'],
                   check=True, stdout=subprocess.DEVNULL)
    before = tree(img)
    enlarge(img, 768)
    port = 15525
    vm = VM(img, os.path.join(out, 'terminal1'), nic_spec='user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:%d-:22' % port)
    vm.start()
    try:
        vm.wait_serial(READY, 120)
        got = ''
        t0 = time.time()
        while time.time() - t0 < 120 and 'grow_possible' not in got:
            got = ssh(port, 'Oliver', 'secret', 'disk', 30)
            if 'grow_possible' not in got:
                time.sleep(2)
        ok('grow_possible=1' in got and 'grow_pending=0' in got, 'terminal: "disk" shows the unused space', got)
        got = ssh(port, 'Bob', 'bobpw', 'disk grow')
        ok('denied' in got.lower() and 'asked to grow' not in vm.serial(), 'terminal: a Standard user cannot ask for it', got)
        got = ssh(port, 'Oliver', 'secret', 'disk grow')
        ok('next' in got and 'asked to grow C: at the next start' in vm.serial(), 'terminal: "disk grow" asks for it', got)
        ssh(port, 'Oliver', 'secret', 'restart', 20)
        t0 = time.time()
        while vm.proc.poll() is None and time.time() - t0 < 90:
            time.sleep(0.3)
        ok(vm.proc.poll() is not None, 'terminal: "restart" restarts', vm.serial()[-400:])
    finally:
        vm.stop()
    log = boot(img, out, 'terminal2', READY)
    ok('(an Administrator asked)' in log and 'C: now fills the disk' in log, 'terminal: the next start grows C:', log[-600:])
    check_grown(img, 768, 'terminal')
    expect_same(before, tree(img), 'terminal')


def convert_cases(src, out):
    """v5.7: C: made exFAT on a set-up server (`disk convert`, Storage
    Manager's Convert to exFAT): the flag C:\\system\\convert-c, then the
    same steps as a grow; and a power cut in the middle of it"""
    def flagged(name, big=3):
        img = os.path.join(out, name + '.img')
        prepare(src, img, users=True, flag=False, big=big)
        with open(img, 'r+b') as f:
            Fat32(f, LBA).write_file('/system/convert-c', b'make C: exFAT (and grow it over the disk) at the next start\n')
        return img
    img = flagged('convert')
    before = tree(img)
    before.pop('/system/convert-c', None)
    enlarge(img, 1024)
    log = boot(img, out, 'convert', READY)
    ok('(an Administrator asked), as exFAT' in log and '[storage] C: is exFAT' in log and '[users] 2 account' in log,
       'convert: C: becomes exFAT at the next start; the accounts load', log[-800:])
    check_grown(img, 1024, 'convert', 'exFAT')
    after = tree(img)
    ok('/system/convert-c' not in after, 'convert: the request is gone')
    expect_same(before, after, 'convert')
    log = boot(img, out, 'convert-again', READY)
    ok('[storage] growing' not in log and '[vfs] C: is exFAT' in log, 'convert: the next start mounts the exFAT C: and does nothing more', log[-400:])
    # the power fails while C: is being made exFAT: the next start finishes it, as exFAT
    img = flagged('convcut', big=7)
    before = tree(img)
    before.pop('/system/convert-c', None)
    enlarge(img, 1024)
    boot(img, out, 'convcut1', None, kill_at='[storage] formatting C: over')
    L = layout(img)
    ok(L['last'][:8] == b'SMOLGROW', 'convert, power cut: the header is on the disk', L['last'][:16])
    log = boot(img, out, 'convcut2', READY)
    ok('an interrupted grow of C: was found: finishing it' in log and '[storage] C: is exFAT' in log,
       'convert, power cut: the next start finishes it as exFAT', log[-800:])
    check_grown(img, 1024, 'convert after the power cut', 'exFAT')
    expect_same(before, tree(img), 'convert after the power cut')


def main():
    global DESKTOP, READY
    src, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    if len(sys.argv) > 3 and sys.argv[3] == 'desktop':
        DESKTOP, READY = True, '[logon] Welcome screen'
    can_expand = '(disk grow in a Terminal expands C:)' if DESKTOP else '(Storage Manager can expand C:)'
    try:
        # new: no account yet
        img = os.path.join(out, 'new.img')
        prepare(src, img, users=False, flag=False)
        before = tree(img)
        enlarge(img, 1024)
        log = boot(img, out, 'new', READY)
        if DESKTOP:
            ok(can_expand in log and '[storage] growing' not in log, 'desktop without accounts: C: does not grow by itself', log[-800:])
            L = layout(img)
            ok(L['start'] + L['len'] == 32768, 'desktop without accounts: the partition is unchanged', L)
            expect_same(before, tree(img), 'desktop without accounts')
            # (the rest runs on a grown disk: the "asked" case's)
        else:
            ok('[storage] growing C: from' in log and '(a new server), as exFAT' in log and 'C: now fills the disk' in log and
               '[storage] C: is exFAT' in log, 'new server: C: grows at the first start, as exFAT (v5.7)', log[-800:])
            check_grown(img, 1024, 'new server', 'exFAT')
            expect_same(before, tree(img), 'new server')
            # again: nothing more to do
            log = boot(img, out, 'again', READY)
            ok('[storage] growing' not in log and 'after C:' not in log, 'a grown disk boots without growing again', log[-400:])
        # notasked: accounts, no request
        img = os.path.join(out, 'notasked.img')
        prepare(src, img, users=True, flag=False)
        before = tree(img)
        enlarge(img, 512)
        log = boot(img, out, 'notasked', READY)
        ok(can_expand in log and '[storage] growing' not in log, 'set-up computer, not asked: C: stays, the log says so', log[-600:])
        L = layout(img)
        ok(L['start'] + L['len'] == 32768, 'set-up computer, not asked: the partition is unchanged', L)
        expect_same(before, tree(img), 'set-up computer, not asked')
        # asked
        img = os.path.join(out, 'asked.img')
        prepare(src, img, users=True, flag=True)
        before = tree(img)
        enlarge(img, 1536)
        log = boot(img, out, 'asked', READY)
        ok('(an Administrator asked)' in log and 'C: now fills the disk' in log and '[users] 2 account' in log,
           'set-up computer, asked: C: grows; the accounts load', log[-800:])
        check_grown(img, 1536, 'asked')
        expect_same(before, tree(img), 'asked', flag_gone=True)
        if DESKTOP:
            log = boot(img, out, 'again', READY)
            ok('[storage] growing' not in log and 'after C:' not in log, 'a grown disk boots without growing again', log[-400:])
        # the free space count across restarts (FSInfo)
        freecount_case(src, out)
        # forged: C: runs to the disk's end (as Setup makes it), and a
        # file's data in the last sector looks like a grow header with its
        # own archive: the next start must ignore it
        forged_case(src, out)
        # web: an Administrator presses Expand C: in Storage Manager
        # (the desktop: types "disk grow" in a Terminal)
        if DESKTOP:
            terminal_case(src, out)
        else:
            web_case(src, out)
        # cut: the power fails during the grow
        img = os.path.join(out, 'cut.img')
        prepare(src, img, users=True, flag=True, big=7)
        before = tree(img)
        enlarge(img, 1536)
        boot(img, out, 'cut1', None, kill_at='[storage] formatting C: over')
        L = layout(img)
        ok(L['last'][:8] == b'SMOLGROW', 'power cut: the grow header is on the disk', L['last'][:16])
        log = boot(img, out, 'cut2', READY)
        ok('an interrupted grow of C: was found: finishing it' in log and 'C: now fills the disk' in log,
           'the next start finishes the grow from the copy', log[-800:])
        check_grown(img, 1536, 'after the power cut')
        expect_same(before, tree(img), 'after the power cut', flag_gone=True)
        if not DESKTOP:
            convert_cases(src, out)
    except Exception as e:
        import traceback
        traceback.print_exc()
        ok(False, 'the grow test ran to its end', repr(e))
    lines.append('test_grow: %d passed, %d failed' % (passed, failed))
    print(lines[-1])
    with open(os.path.join(out, 'checks.txt'), 'w') as f:
        f.write('\n'.join(lines) + '\n')
    return 0 if failed == 0 else 1


if __name__ == '__main__':
    sys.exit(main())
