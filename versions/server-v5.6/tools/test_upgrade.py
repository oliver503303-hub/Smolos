#!/usr/bin/env python3
"""Upgrading a v5.4 disk to this build with the CD's Repair (tools/test_upgrade.py, v5.5).

    python3 tools/test_upgrade.py OLD-IMG NEW-ISO OUTDIR

v5.4 has no "update" command, so a v5.4 computer is upgraded the way
Setup offers: boot the new CD with the installed disk attached, press a
key, R (repair), accept, ENTER. Repair rewrites the boot code, stage2,
the kernel and the app pack and leaves C: alone.

OLD-IMG is versions/v5.4/smolos-xp-v5.4.img. The test gives it two
accounts and some files, starts v5.4 once (so C: has been used by it),
repairs it with NEW-ISO, starts the result and checks: the new version
boots, the accounts load, every folder and file is the same (size,
contents, time), and a second start is clean. Last, Setup from NEW-ISO
again: a new installation over a C: with files must wait for F (ENTER
alone formats nothing), and ESC leaves everything as it was.

Writes OUTDIR/checks.txt; the last line reads "test_upgrade: N passed, 0 failed".
"""
import os, shutil, subprocess, sys, time

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
from qemu_drive import VM, run_script  # noqa: E402
from test_grow import tree, LBA          # noqa: E402
from fat32 import Fat32                  # noqa: E402

passed = failed = 0
lines = []


def ok(cond, what, detail=''):
    global passed, failed
    if cond:
        passed += 1
        lines.append('PASS ' + what)
    else:
        failed += 1
        lines.append('FAIL ' + what + (': ' + str(detail)[:300] if detail else ''))
    print(lines[-1], flush=True)


REPAIR = '''
wait running Setup 60
sleep 2
shot 40_repair_installed
key spc
sleep 2
shot 41_repair_welcome
type r
sleep 1
shot 42_repair_license
type a
sleep 1
shot 43_repair_disk
key ret
sleep 2
shot 44_repair_copying
wait [setup] complete 240
sleep 1
shot 45_repair_done
'''


GUARD = '''
wait running Setup 60
sleep 2
shot 50_guard_installed
key spc
sleep 2
key ret
sleep 1
type a
sleep 1
shot 51_guard_disk
key ret
sleep 5
shot 52_guard_after_enter
key esc
sleep 2
key esc
wait quit by user 30
'''


def main():
    old, iso, out = sys.argv[1], sys.argv[2], sys.argv[3]
    os.makedirs(out, exist_ok=True)
    img = os.path.join(out, 'upgrade.img')
    shutil.copy(old, img)
    try:
        subprocess.run([sys.executable, os.path.join(TOOLS, 'fatput.py'), img,
                        '--users', 'Oliver:secret:admin,Bob:bobpw:standard'], check=True, stdout=subprocess.DEVNULL)
        t = 1600000000
        with open(img, 'r+b') as f:
            fs = Fat32(f, LBA)
            fs.mkdir('/Documents/keep', mtime=t)
            fs.write_file('/Documents/keep/notes.txt', b'written before the upgrade\n' * 40, mtime=t + 2)
            fs.write_file('/Documents/keep/data.bin', os.urandom(300000), mtime=t + 4)
            fs.write_file('/www/index.html', b'<!doctype html><title>kept</title><p>kept</p>\n', mtime=t + 6)
        # v5.4 uses the disk once
        vm = VM(img, os.path.join(out, 'old'))
        vm.start()
        try:
            vm.wait_serial('[logon] Welcome screen', 120)
            sl = vm.serial()
            ok('v5.4 booting' in sl and '[users] 2 account' in sl, 'the v5.4 disk starts with its two accounts', sl[:300])
            time.sleep(5)                    # (v5.4 has no power button handling: it is switched off)
        finally:
            vm.stop()
        before = tree(img)
        # the new CD: Setup, R
        vm = VM(img, os.path.join(out, 'repair'), extra=['-cdrom', iso, '-boot', 'd'])
        vm.start()
        try:
            run_script(vm, REPAIR.strip().splitlines())
            ok('[setup] complete' in vm.serial(), 'Setup repairs the v5.4 disk from the new CD', vm.serial()[-400:])
        finally:
            with open(os.path.join(out, 'repair-serial.log'), 'w') as f:
                f.write(vm.serial())
            vm.stop()
        after = tree(img)
        missing = sorted(set(before) - set(after))
        diff = sorted(p for p in before if p in after and before[p] != after[p])
        ok(not missing and not diff, 'Repair leaves every folder and file on C: as it was (%d entries)' % len(before),
           'missing %s differ %s' % (missing[:5], diff[:5]))
        for n in (1, 2):
            vm = VM(img, os.path.join(out, 'new%d' % n))
            vm.start()
            try:
                vm.wait_serial('[logon] Welcome screen', 120)
                sl = vm.serial()
                ok('v5.5 booting' in sl, 'start %d: the new version boots' % n, sl[:200])
                ok('[users] 2 account' in sl and '[pak] ' in sl and 'corrupt' not in sl and '[fault]' not in sl,
                   'start %d: the accounts and the programs load' % n, sl[:1500])
                vm.cmd('system_powerdown')
                t0 = time.time()
                while vm.proc.poll() is None and time.time() - t0 < 60:
                    time.sleep(0.3)
                ok(vm.proc.poll() is not None and '[power] the disk is idle' in vm.serial(),
                   'start %d: the power button shuts it down cleanly' % n, vm.serial()[-300:])
            finally:
                with open(os.path.join(out, 'new%d-serial.log' % n), 'w') as f:
                    f.write(vm.serial())
                vm.stop()
        final = tree(img)
        diff = sorted(p for p in before if before[p] != final.get(p))
        ok(not diff, 'after two starts of the new version the old files are unchanged', diff[:5])
        # Setup again with this disk: a new installation must ask for F
        # before it formats a C: with files (ENTER alone does nothing)
        vm = VM(img, os.path.join(out, 'guard'), extra=['-cdrom', iso, '-boot', 'd'])
        vm.start()
        try:
            run_script(vm, GUARD.strip().splitlines())
            sl = vm.serial()
            ok('[setup] complete' not in sl and 'quit by user' in sl,
               'installing over a C: with files needs F; ENTER alone formats nothing', sl[-400:])
        finally:
            with open(os.path.join(out, 'guard-serial.log'), 'w') as f:
                f.write(vm.serial())
            vm.stop()
        diff = sorted(p for p in before if before[p] != tree(img).get(p))
        ok(not diff, 'the files are still there after leaving Setup', diff[:5])
    except Exception as e:
        import traceback
        traceback.print_exc()
        ok(False, 'the upgrade test ran to its end', repr(e))
    lines.append('test_upgrade: %d passed, %d failed' % (passed, failed))
    print(lines[-1])
    with open(os.path.join(out, 'checks.txt'), 'w') as f:
        f.write('\n'.join(lines) + '\n')
    return 0 if failed == 0 else 1


if __name__ == '__main__':
    sys.exit(main())
