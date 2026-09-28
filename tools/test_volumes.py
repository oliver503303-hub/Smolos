#!/usr/bin/env python3
"""More drives as volumes on the Server Edition (v5.7).

    python3 tools/test_volumes.py SERVER-IMG OUTDIR [--fs fat32|exfat] [--bus sata|q35]

The server starts on SATA with three more disks on the same adapter:
  sata1  empty (64 MiB): the server makes a volume on it (`volume create`);
  sata2  a FAT32 volume made on the host (an MBR partition from 1 MiB,
         label PHOTOS, a file in it): mounted by itself at boot;
  sata3  a FAT32 volume on the whole disk (no partition table), label
         NOTABLE: mounted too;
  sata4  an exFAT volume made by mkfs.exfat (exfatprogs) in an MBR
         partition, label HOSTX, with files added by tools/exfat.py: a
         volume another system made, mounted, read and written.
From the serial console, as an Administrator:
  - `volume list` shows C:, both volumes and the empty disk; `ls
    C:\\Volumes` lists them; the file made on the host reads back;
  - `volume create sata1 data` (the --fs file system; exFAT by default when
    the driver is there): the volume appears at C:\\Volumes\\data; files are
    written, copied from C:, moved between volumes (a copy, then the old
    file goes), a folder made; `df` shows every volume;
  - a Standard user (over SSH: the serial console and the web admin take
    Administrators only) may read a volume but not write to it; nobody may
    delete or rename C:\\Volumes\\data itself (DATA on FAT32, which keeps a
    volume's name in capitals);
  - `volume eject data` (refused while a file is open... then done) and
    `volume mount sata1`; after a restart every volume is there again with
    its files;
  - on the host afterwards the files are on the disks (tools/fat32.py, or
    fsck.exfat and tools/exfat.py for exFAT).
Writes OUTDIR/checks.txt.
"""
import os, re, shutil, struct, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_srv as T  # noqa: E402
from qemu_drive import VM  # noqa: E402
from test_vm import Tty, ssh  # noqa: E402
from fat32 import format_fat32, Fat32  # noqa: E402

MiB = 1 << 20
SSH_PORT = 16622                     # (not test_srv.py's 16322: the suites run side by side)


def mbr(path, lba, count, ptype):
    with open(path, 'r+b') as f:
        s = bytearray(512)
        e = 446
        s[e + 4] = ptype
        s[e + 8:e + 12] = struct.pack('<I', lba)
        s[e + 12:e + 16] = struct.pack('<I', count)
        s[440:444] = b'SmoL'
        s[510], s[511] = 0x55, 0xAA
        f.seek(0)
        f.write(bytes(s))


def make_disks(d):
    empty = os.path.join(d, 'empty.img')
    with open(empty, 'wb') as f:
        f.truncate(64 * MiB)
    photos = os.path.join(d, 'photos.img')
    with open(photos, 'wb') as f:
        f.truncate(48 * MiB)
    mbr(photos, 2048, 48 * 2048 - 2048, 0x0C)
    with open(photos, 'r+b') as f:
        fs = format_fat32(f, 2048, 48 * 2048 - 2048, label='PHOTOS')
        fs.mkdir('Summer')
        fs.write_file('Summer/beach.txt', b'sand and sea\n' * 100)
        fs.write_file('hello.txt', b'hello from the host\n')
    whole = os.path.join(d, 'whole.img')
    with open(whole, 'wb') as f:
        f.truncate(40 * MiB)
    with open(whole, 'r+b') as f:
        fs = format_fat32(f, 0, 40 * 2048, label='NOTABLE')
        fs.write_file('readme.txt', b'a volume without a partition table\n')
    hostx = os.path.join(d, 'hostx.img')
    with open(hostx, 'wb') as f:
        f.truncate(48 * MiB)
    mbr(hostx, 2048, 48 * 2048 - 2048, 0x07)
    part = os.path.join(d, 'hostx-part.img')
    with open(part, 'wb') as f:
        f.truncate((48 * 2048 - 2048) * 512)
    subprocess.run(['mkfs.exfat', '-L', 'HOSTX', part], check=True, stdout=subprocess.DEVNULL)
    import exfat
    with open(part, 'r+b') as f:
        v = exfat.ExFat(f, 0)
        v.add_file('hello.txt', b'hello from exfatprogs\n')
        v.add_file('Gr\u00f6\u00dfe \u2014 a long name.txt', bytes(range(256)) * 400)
    with open(part, 'rb') as f, open(hostx, 'r+b') as g:
        g.seek(2048 * 512)
        shutil.copyfileobj(f, g)
    os.unlink(part)
    return empty, photos, whole, hostx


def boot(img, out, name, disks, bus, fresh=True):
    simg = os.path.join(out, 'sys.img')
    if fresh:
        shutil.copy(img, simg)
        T.fatput(simg, '--users', 'Oliver:secret:admin,bob:bobpw123:standard', 'system/services.cfg:"icmp=1\\nwebadmin=1\\nssh=1\\n"')
    d = tempfile.mkdtemp(prefix='sv')
    sock = os.path.join(d, 'ttyS0.sock')
    vm = VM(simg, os.path.join(out, name), serial_sock=sock, mem=1024, disk_bus=bus, disks=disks,
            nic_spec='user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:%d-:22' % SSH_PORT)
    vm.start()
    t = Tty(sock)
    vm.wait_serial(T.READY, 180)
    return vm, t, simg


def kv(line):
    return dict(p.split('=', 1) for p in line.split() if '=' in p)


def main():
    img, out = sys.argv[1], sys.argv[2]
    fs = sys.argv[sys.argv.index('--fs') + 1] if '--fs' in sys.argv else 'exfat'
    bus = sys.argv[sys.argv.index('--bus') + 1] if '--bus' in sys.argv else 'sata'
    os.makedirs(out, exist_ok=True)
    empty, photos, whole, hostx = make_disks(out)
    disks = [empty, photos, whole, hostx]
    vm, t, simg = boot(img, out, 'boot1', disks, bus)
    ok = T.ok
    try:
        sh = T.Shell(t, 'Oliver', 'secret')
        log = vm.serial()
        ok('[vol] sata2: FAT32 volume' in log and 'C:\\Volumes\\PHOTOS' in log, 'the FAT32 volume on sata2 (an MBR partition) mounted at boot',
           [l for l in log.splitlines() if '[vol]' in l])
        ok('C:\\Volumes\\NOTABLE' in log, 'the FAT32 volume on the whole of sata3 (no partition table) mounted at boot',
           [l for l in log.splitlines() if '[vol]' in l])
        got = sh.run('volume list')
        vols = [kv(l) for l in got.splitlines() if l.startswith('vol')]
        ok(any(v.get('name') == 'C:' for v in vols) and any(v.get('name') == 'PHOTOS' for v in vols), 'volume list: C: and PHOTOS', got)
        ok('empty disk=sata1' in got, 'volume list: sata1 is an empty disk', got)
        got = sh.run(r'cat C:\Volumes\PHOTOS\hello.txt')
        ok('hello from the host' in got, 'a file made on the host reads back', got)
        got = sh.run(r'ls C:\Volumes')
        ok('PHOTOS' in got and 'NOTABLE' in got, r'ls C:\Volumes lists the volumes', got)
        got = sh.run(r'cat C:\Volumes\NOTABLE\readme.txt')
        ok('without a partition table' in got, 'the whole-disk volume reads back', got)
        ok('[vol] sata4: exFAT volume' in log and 'C:\\Volumes\\HOSTX' in log, 'the exFAT volume mkfs.exfat made (an MBR partition) mounted at boot',
           [l for l in log.splitlines() if '[vol]' in l])
        got = sh.run(r'cat C:\Volumes\HOSTX\hello.txt')
        ok('hello from exfatprogs' in got, 'a file exfatprogs and tools/exfat.py made reads back', got)
        got = sh.run(r'ls C:\Volumes\HOSTX')
        ok('a long name.txt' in got and '102400' in got, 'a long name with accents and its size', got)
        got = sh.run(r'write C:\Volumes\HOSTX\from-smolos.txt "SmolOS wrote this on an exFAT volume it did not make"')
        ok('wrote 52 bytes' in got, 'a file written on that volume (all 52 bytes)', got)

        # a new volume on the empty disk (FAT32 keeps its name in capitals)
        vn = 'data' if fs == 'exfat' else 'DATA'
        got = sh.run('volume create sata1 data %s' % fs, 300)
        ok('made: C:\\Volumes\\' + vn in got, 'volume create sata1 data %s' % fs, got)
        got = sh.run('volume list')
        v = [kv(l) for l in got.splitlines() if 'name=' + vn + ' ' in l]
        ok(v and v[0].get('fs', '').lower() == fs, 'the new volume is %s, called %s' % (fs, vn), got)
        got = sh.run(r'write C:\Volumes\data\note.txt written on the new volume')
        ok('denied' not in got and 'error' not in got and 'full' not in got, 'write a file on the new volume', got)
        got = sh.run(r'cat C:\Volumes\data\note.txt')
        ok('written on the new volume' in got, 'the file on the new volume reads back', got)
        got = sh.run(r'mkdir C:\Volumes\data\Backups')
        got = sh.run(r'copy C:\Docs\CHANGELOG.TXT C:\Volumes\data\Backups\changelog.txt', 120)
        m = re.search(r'copied (\d+) bytes', got)
        ok(m and int(m.group(1)) > 10000, 'copy from C: to the new volume', got)
        sh.run(r'write C:\Users\Oliver\move-me.txt this file moves between volumes')
        got = sh.run(r'move C:\Users\Oliver\move-me.txt C:\Volumes\data\moved.txt', 60)
        ok('moved' in got and 'other volume' in got, 'move between volumes (a copy, then the old file goes)', got)
        ok('this file moves' in sh.run(r'cat C:\Volumes\data\moved.txt') and 'not found' in sh.run(r'stat C:\Users\Oliver\move-me.txt') ,
           'the moved file is on the volume and gone from C:')
        got = sh.run('df')
        ok('C:\\Volumes\\' + vn in got and 'C:\\Volumes\\PHOTOS' in got and 'C:\\Volumes\\NOTABLE' in got, 'df shows every volume', got)

        # who may do what
        got = sh.run(r'rmdir C:\Volumes\data')
        ok('denied' in got or 'not permitted' in got or 'not empty' in got, r'C:\Volumes\data itself cannot be removed', got)
        got = sh.run(r'move C:\Volumes\PHOTOS C:\Volumes\other')
        ok('denied' in got or 'not permitted' in got or 'invalid' in got, 'a volume cannot be renamed by moving it', got)
        # a Standard user: over SSH (the serial console takes Administrators only)
        ok(T.ssh_banner(SSH_PORT, 120), 'SSH answers')
        got = ssh(SSH_PORT, 'bob', 'bobpw123', r'cat C:\Volumes\PHOTOS\hello.txt')
        ok('hello from the host' in got, 'a Standard user may read a volume', got)
        got = ssh(SSH_PORT, 'bob', 'bobpw123', r'ls C:\Volumes')
        ok('PHOTOS' in got and vn in got, r'a Standard user sees the volumes in C:\Volumes', got)
        got = ssh(SSH_PORT, 'bob', 'bobpw123', r'write C:\Volumes\PHOTOS\bob.txt should not be here')
        ok('denied' in got.lower(), 'a Standard user may not write to a volume', got)
        got = ssh(SSH_PORT, 'bob', 'bobpw123', r'mkdir C:\Volumes\bobs')
        ok('denied' in got.lower(), r'a Standard user may not make a folder in C:\Volumes', got)
        got = ssh(SSH_PORT, 'bob', 'bobpw123', 'volume create sata1 x')
        ok('denied' in got.lower(), 'a Standard user may not make volumes', got)

        # eject and mount again
        got = sh.run('volume eject NOTABLE')
        ok('ejected' in got, 'volume eject NOTABLE', got)
        ok('NOTABLE' not in sh.run(r'ls C:\Volumes'), 'it is gone from C:\\Volumes')
        got = sh.run('volume mount sata3')
        ok(got.strip() == 'mounted', 'volume mount sata3', got)
        ok('NOTABLE' in sh.run(r'ls C:\Volumes'), 'and back')
        T.no_kernel_trouble(sh, vm, 'volumes')
        # a clean restart (every volume put away). QEMU runs with -no-reboot: it
        # ends; the kernel's messages are not on COM1 while a session is open
        sh.t.send('restart\r')
        t0 = time.time()
        while vm.proc.poll() is None and time.time() - t0 < 90:
            time.sleep(0.5)
        ok(vm.proc.poll() is not None, 'restart: the server restarts (%.0f s)' % (time.time() - t0))
    finally:
        vm.stop()

    # a restart: every volume there again, with its files
    vm, t, simg = boot(img, out, 'boot2', disks, bus, fresh=False)
    try:
        sh = T.Shell(t, 'Oliver', 'secret')
        log = vm.serial()
        ok('not put away cleanly' not in log, 'after the clean restart no volume needed a check', [l for l in log.splitlines() if '[vol]' in l])
        got = sh.run('volume list')
        ok('name=' + vn + ' ' in got and 'name=PHOTOS' in got and 'name=NOTABLE' in got, 'after a restart every volume is mounted again', got)
        ok('written on the new volume' in sh.run(r'cat C:\Volumes\data\note.txt'), 'the files are still there')
        ok('this file moves' in sh.run(r'cat C:\Volumes\data\moved.txt'), 'the moved file too')
        T.no_kernel_trouble(sh, vm, 'after the restart')
        sh.t.send('shutdown\r')                  # (a clean one: the host checks below want every volume put away)
        t0 = time.time()
        while vm.proc.poll() is None and time.time() - t0 < 90:
            time.sleep(0.5)
        ok(vm.proc.poll() is not None, 'a clean shutdown')
    finally:
        vm.stop()

    # on the host
    if fs == 'fat32':
        with open(empty, 'rb') as f:
            v = Fat32(f, 2048)
            ok(v.read_file('/note.txt') == b'written on the new volume', 'on the host: note.txt is on the new FAT32 volume')
            ok(v.read_file('/moved.txt') == b'this file moves between volumes', 'on the host: moved.txt too')
    else:
        part = os.path.join(out, 'data-part.img')
        with open(empty, 'rb') as f, open(part, 'wb') as g:
            f.seek(2048 * 512)
            shutil.copyfileobj(f, g)
        r = subprocess.run(['fsck.exfat', '-n', part], capture_output=True, text=True)
        ok(r.returncode == 0, 'on the host: fsck.exfat finds the new volume clean', (r.stdout + r.stderr)[-400:])
        try:
            import exfat
            v = exfat.ExFat(open(part, 'rb'), 0)
            ok(v.read_file('/note.txt') == b'written on the new volume', 'on the host: note.txt is on the new exFAT volume')
        except Exception as e:
            ok(False, 'on the host: reading the exFAT volume', repr(e))
    # the volume exfatprogs made: still clean for it, with the new file
    part = os.path.join(out, 'hostx-part.img')
    with open(hostx, 'rb') as f, open(part, 'wb') as g:
        f.seek(2048 * 512)
        shutil.copyfileobj(f, g)
    r = subprocess.run(['fsck.exfat', '-n', part], capture_output=True, text=True)
    ok(r.returncode == 0, 'on the host: fsck.exfat finds HOSTX clean after SmolOS wrote to it', (r.stdout + r.stderr)[-400:])
    import exfat
    with open(part, 'rb') as f:
        v = exfat.ExFat(f, 0)
        ok(v.read_file('/from-smolos.txt') == b'SmolOS wrote this on an exFAT volume it did not make' and not v.dirty,
           'on the host: the file SmolOS wrote is there, the volume marked clean')
    with open(photos, 'rb') as f:
        v = Fat32(f, 2048)
        try:
            v.read_file('/bob.txt')
            bobs = True
        except FileNotFoundError:
            bobs = False
        ok(v.read_file('/hello.txt') == b'hello from the host\n' and not bobs, "on the host: PHOTOS unchanged (no file of bob's)")

    open(os.path.join(out, 'checks.txt'), 'w').write('\n'.join(T.lines) + '\n')
    print('test_volumes: %d passed, %d failed' % (T.passed, T.failed))
    return 1 if T.failed else 0


if __name__ == '__main__':
    sys.exit(main())
