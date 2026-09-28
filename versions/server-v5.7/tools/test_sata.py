#!/usr/bin/env python3
"""SATA disks and several drives on the Server Edition (v5.7).

    python3 tools/test_sata.py SERVER-IMG OUTDIR [--quick]

The server image boots on each bus the owner's Proxmox can give it:
  - ide: the IDE primary master (as every release before);
  - sata: an AHCI adapter on the pc machine (Proxmox's "SATA" disks);
  - q35: the q35 machine, whose disks sit on its own AHCI adapter;
each time with a second, empty disk on the same bus. Each boot must: find
both disks, take the right one as the system disk, load the app pack from
it, mount C: and start the web admin, without a kernel fault (files on
SATA volumes: tools/test_volumes.py). Then (v5.7: 48-bit LBA on both buses) a
new server on a 300 GiB disk, IDE and SATA: at its first start C: grows
over the whole disk, past the 128 GiB that 28-bit addresses reach (its
files parked at the disk's end and copied back). And Setup from the
installer CD (build-server's .iso) onto an empty SATA disk: the CD on IDE
and the disk on SATA on the pc machine, and both on q35's AHCI adapter;
the installed server then starts from that disk with an exFAT C:.
Writes OUTDIR/checks.txt.
"""
import glob, hashlib, os, re, shutil, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import qemu_drive  # noqa: E402
from qemu_drive import VM  # noqa: E402

lines = []
fails = 0


def ok(cond, what, extra=''):
    global fails
    lines.append(('PASS ' if cond else 'FAIL ') + what + ('' if cond else '  (' + str(extra)[:300] + ')'))
    print(lines[-1], flush=True)
    if not cond:
        fails += 1


def boot(img, out, bus, extra_disk):
    vm = VM(img, os.path.join(out, bus), mem=1024, disk_bus=bus, disks=[extra_disk])
    vm.start()
    try:
        t0 = time.time()
        vm.wait_serial('[pak]', 90)
        log = vm.serial()
        ok('[disk] the system disk is ' in log, f'{bus}: a system disk was chosen', log[-400:])
        want = 'ide0' if bus == 'ide' else 'sata0'
        ok(f'the system disk is {want}' in log, f'{bus}: the system disk is {want}', [l for l in log.splitlines() if 'system disk' in l])
        ok('programs' in log.split('[pak]')[1].split('\n')[0], f'{bus}: the app pack loaded from the system disk',
           log.split('[pak]')[1].split('\n')[0])
        if bus != 'ide':
            ok('sata1: SATA disk' in log, f'{bus}: the second disk found (sata1)', [l for l in log.splitlines() if 'sata' in l][:6])
        vm.wait_serial('[vfs] C: is', 120)
        log = vm.serial()
        ok('[vfs] C: is FAT32' in log, f'{bus}: C: mounted from the disk', [l for l in log.splitlines() if '[vfs]' in l])
        vm.wait_serial('listening on port 5000', 180)
        ok(True, f'{bus}: the web admin listens (%.0f s after the start)' % (time.time() - t0))
        ok(not any(k in vm.serial() for k in ('KERNEL PANIC', 'panic:', '[fault] kernel', 'double fault')),
           f'{bus}: no kernel fault')
        return vm
    except Exception as e:
        ok(False, f'{bus}: boot', repr(e))
        vm.stop()
        return None


def big_disk(img, out, bus):
    d = os.path.join(out, 'big-' + bus)
    os.makedirs(d, exist_ok=True)
    mine = os.path.join(d, 'big.img')
    shutil.copy(img, mine)
    with open(mine, 'r+b') as f:
        f.truncate(300 << 30)                                  # (sparse)
    vm = VM(mine, d, mem=1024, disk_bus=bus)
    vm.start()
    try:
        vm.wait_serial('C: now fills the disk', 900)
        log = vm.serial()
        m = re.search(r'C: now fills the disk: (\d+) MiB', log)
        mib = int(m.group(1)) if m else 0
        ok(mib > 200000, '%s: a new server on a 300 GiB disk: C: grew to %d MiB (past 128 GiB: 48-bit LBA)' % (bus, mib),
           [l for l in log.splitlines() if '[storage]' in l or '[ata]' in l or '[sata]' in l][-6:])
        vm.wait_serial('listening on port 5000', 300)
        ok(not any(k in vm.serial() for k in ('KERNEL PANIC', 'panic:', '[fault] kernel', 'double fault')), f'{bus} big disk: no kernel fault')
    except Exception as e:
        ok(False, f'{bus}: the 300 GiB disk', repr(e)[:300])
    finally:
        vm.stop()
        os.unlink(mine)


def install(iso, out, bus):
    """Setup from the CD onto an empty disk on BUS (sata: the CD on IDE, the
    disk on an AHCI adapter; q35: both on q35's AHCI adapter), then the
    installed server starts from that disk"""
    d = os.path.join(out, 'install-' + bus)
    os.makedirs(d, exist_ok=True)
    disk = os.path.join(d, 'disk.img')
    with open(disk, 'wb') as f:
        f.truncate(96 << 20)
    vm = VM(disk, os.path.join(d, 'setup'), mem=1024, disk_bus=bus, extra=['-cdrom', iso, '-boot', 'd'])
    vm.start()
    try:
        with open(os.path.join(HERE, 'qemu_install.txt')) as f:
            qemu_drive.run_script(vm, f.read().splitlines())
        ok('[setup] complete' in vm.serial(), f'{bus}: Setup from the CD installs onto an empty SATA disk', vm.serial()[-400:])
    except Exception as e:
        ok(False, f'{bus}: Setup from the CD', repr(e)[:300])
    finally:
        vm.stop()
    with open(disk, 'rb') as f:
        mbr = f.read(512)
        f.seek(6144 * 512)
        bs = f.read(512)
    ok(mbr[450] == 0x07 and bs[3:11] == b'EXFAT   ', f'{bus}: the installed C: is exFAT', (hex(mbr[450]), bs[3:11]))
    vm = VM(disk, os.path.join(d, 'start'), mem=1024, disk_bus=bus)
    vm.start()
    try:
        vm.wait_serial('listening on port 5000', 180)
        log = vm.serial()
        ok('the system disk is sata0' in log and '[vfs] C: is exFAT on the SATA disk' in log,
           f'{bus}: the installed server starts from the SATA disk, C: exFAT',
           [l for l in log.splitlines() if 'system disk' in l or '[vfs]' in l])
        ok('first start: set this server up in a web browser' in log, f'{bus}: it waits to be set up in a web browser', log[-400:])
        ok(not any(k in log for k in ('KERNEL PANIC', 'panic:', '[fault] kernel', 'double fault')), f'{bus} install: no kernel fault')
    except Exception as e:
        ok(False, f'{bus}: the installed server', repr(e)[:300])
    finally:
        vm.stop()


def main():
    img, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    for bus in ('ide', 'sata', 'q35'):
        d = os.path.join(out, bus)
        os.makedirs(d, exist_ok=True)
        mine = os.path.join(d, 'sys.img')
        shutil.copy(img, mine)
        extra = os.path.join(d, 'data.img')
        with open(extra, 'wb') as f:
            f.truncate(64 << 20)
        vm = boot(mine, out, bus, extra)
        if vm:
            vm.stop()
    if '--quick' not in sys.argv:
        for bus in ('ide', 'sata'):
            big_disk(img, out, bus)
    isos = sorted(glob.glob(os.path.join(os.path.dirname(os.path.abspath(img)), 'smolos-*-server.iso')))
    if isos:
        for bus in ('sata', 'q35'):
            install(isos[-1], out, bus)
    else:
        ok(False, 'the installer CD next to the image (smolos-*-server.iso)', os.path.dirname(os.path.abspath(img)))
    open(os.path.join(out, 'checks.txt'), 'w').write('\n'.join(lines) + '\n')
    n = len(lines)
    print('test_sata: %d passed, %d failed' % (n - fails, fails))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
