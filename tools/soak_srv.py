#!/usr/bin/env python3
"""A long run of the Server Edition under load (tools/soak_srv.py, v5.6).

    python3 tools/soak_srv.py SERVER-IMG OUTDIR [--minutes M] [--smp N] [--mem MIB]

Boots a copy of the image on a 1 GiB disk (C: grown at the first start,
so the swap file is made) with SSH and file sharing on, N cores (default
8) and MIB of memory (default 128: little enough that pages go to the
swap file), and for M minutes (default 30) keeps it busy, round after
round:

  - a 2 MiB file up and back over SFTP and over file sharing (SMB),
    compared;
  - the web admin's /webapi/stats over HTTPS in a loop the whole time;
  - two `memtest hog H 20`, H half the memory (both together more than
    the free memory: the swap file works; the end checks pages went out)
    and a `primes 5000000`, started over SSH, all must end with 0;
  - every fifth round `cpu selftest` (the cores, the TLB shootdown).

After every round the serial console must answer, and at the end the log
must hold no kernel fault, no "[mm] BUG", no "[net] BUG" and no panic;
`mem verify` must say the shared code is unchanged. Writes
OUTDIR/soak.txt; the last line reads "soak: N rounds, 0 failed".
"""
import os, re, shutil, subprocess, sys, tempfile, threading, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import bench_srv as B  # noqa: E402
import test_srv as T  # noqa: E402
from qemu_drive import VM  # noqa: E402
from test_vm import Tty  # noqa: E402

lines = []
bad_rounds = 0


def note(text):
    lines.append(text)
    print(text, flush=True)


def main():
    global bad_rounds
    img, out = sys.argv[1], sys.argv[2]
    arg = lambda k, d: int(sys.argv[sys.argv.index(k) + 1]) if k in sys.argv else d
    minutes, smp, mem = arg('--minutes', 30), arg('--smp', 8), arg('--mem', 128)
    os.makedirs(out, exist_ok=True)
    simg = os.path.join(out, 'soak.img')
    shutil.copy(img, simg)
    d = os.path.join(out, 'files')
    os.makedirs(d, exist_ok=True)
    B.sh('rm -f idkey idkey.pub; ssh-keygen -q -t ed25519 -N "" -C soak@host -f idkey', d)
    subprocess.run([sys.executable, os.path.join(HERE, 'fatput.py'), simg, '--users', 'Oliver:secret:admin:sharepass1',
                    'system/services.cfg:"icmp=1\\nwebadmin=1\\nssh=1\\nsmb=1\\n"', 'system/grow-c:"yes\\n"',
                    'Users/', 'Users/Oliver/', 'Users/Oliver/.ssh/',
                    'Users/Oliver/.ssh/authorized_keys=' + os.path.join(d, 'idkey.pub')], check=True, stdout=subprocess.DEVNULL)
    os.truncate(simg, 1 << 30)
    nic = ('user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:%d-:22,hostfwd=tcp:127.0.0.1:%d-:445,'
           'hostfwd=tcp:127.0.0.1:%d-:5000,hostfwd=tcp:127.0.0.1:%d-:5001' % (B.P_SSH, B.P_SMB, B.P_HTTP, B.P_HTTPS))
    sock = os.path.join(tempfile.mkdtemp(prefix='sk'), 'ttyS0.sock')
    vm = VM(simg, os.path.join(out, 'vm'), nic_spec=nic, smp=smp, mem=mem, serial_sock=sock)
    vm.start()
    stop = threading.Event()
    counts = {'stats': 0}
    try:
        tty = Tty(sock)
        vm.wait_serial('listening on port 5000', 400)
        t0 = time.time()
        while time.time() - t0 < 400 and not all(n in vm.serial() for n in ('listening on port 5001', 'listening on port 22', 'sharing \\\\')):
            try:
                B.urllib.request.urlopen('http://127.0.0.1:%d/webapi/state' % B.P_HTTP, timeout=2).read()
            except Exception:
                pass
            time.sleep(0.5)
        con = T.Shell(tty, 'Oliver', 'secret')
        con.run('cd \\')
        sl = vm.serial()
        note('INFO %d cores, %d MiB; %s' % (smp, mem, '; '.join(l.strip() for l in sl.splitlines() if '[swap] o' in l or 'C: now fills' in l)))
        st, cookie, _ = B.login()
        if st != 200:
            raise SystemExit('sign-in failed: %d' % st)

        def stats_loop():
            while not stop.is_set():
                got = [0]
                B.rps(cookie, 10, got, 0)
                counts['stats'] += got[0]
        th = threading.Thread(target=stats_loop, daemon=True)
        th.start()
        B.sh('head -c %d /dev/urandom > big.bin' % (2 << 20), d)
        S = ('sftp -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o PasswordAuthentication=no '
             '-o IdentitiesOnly=yes -i idkey -P %d -b - Oliver@127.0.0.1' % B.P_SSH)
        M = 'timeout 900 smbclient -t 300 //127.0.0.1/C -p %d -U Oliver%%sharepass1' % B.P_SMB
        end = time.time() + minutes * 60
        rnd = 0
        while time.time() < end:
            rnd += 1
            fails = []
            pids = [con.start('memtest hog %d 20' % max(48, mem // 2)) for _ in range(2)] + [con.start('primes 5000000')]
            rc, dt, o = B.sh("echo 'put big.bin /Users/Oliver/s.bin' | timeout 900 " + S +
                             " && echo 'get /Users/Oliver/s.bin back.bin' | timeout 900 " + S + ' && cmp big.bin back.bin', d)
            if rc:
                fails.append('sftp')
            rc, dt, o = B.sh(M + ' -c "put big.bin Users\\Oliver\\m.bin; get Users\\Oliver\\m.bin m.back" && cmp big.bin m.back', d)
            if rc or 'NT_STATUS' in o:
                fails.append('smb')
            for pid, name in zip(pids, ('memtest', 'memtest', 'primes')):
                how, _ = con.ended(name, pid, 900)
                if how != 'exited (0)':
                    fails.append('%s pid %d: %s' % (name, pid, how))
            if rnd % 5 == 0:
                got = con.run('cpu selftest', 900)
                if 'selftest passed' not in got or 'WRONG' in got:
                    fails.append('cpu selftest: ' + got[-200:])
            if 'SmolOS' not in con.run('ver'):
                fails.append('the serial console did not answer')
            swap = con.run('swap')
            B.sh('rm -f back.bin m.back', d)
            if fails:
                bad_rounds += 1
            note('%s round %d (%.0f min): %s; %s' % ('FAIL' if fails else 'PASS', rnd, (time.time() - t0) / 60,
                                                       ', '.join(fails) or 'all right', swap.strip()))
        stop.set()
        th.join(30)
        got = con.run('mem verify')
        if 'every program as in the app pack' not in got:
            bad_rounds += 1
            note('FAIL mem verify: ' + got)
        log = con.log(2000) + vm.serial()
        trouble = [l for l in log.splitlines() if 'KERNEL PANIC' in l or '[mm] BUG' in l or '[net] BUG' in l
                   or 'non-critical task' in l or 'fault inside a syscall' in l or ('[exception]' in l and 'CS=0x8' in l)]
        if trouble:
            bad_rounds += 1
            note('FAIL kernel trouble: %s' % trouble[:5])
        note('INFO web admin stats requests answered: %d; %s' % (counts['stats'], con.run('mem').splitlines()[0]))
        # (Phase 7: the first soak never needed the swap file: two hogs of
        # 48 MiB fit into 128 MiB; now they do not, and pages must go out)
        m = re.search(r'pages out (\d+)', con.run('swap'))
        if not m or int(m.group(1)) == 0:
            bad_rounds += 1
            note('FAIL the swap file was never used (%s)' % (m.group(0) if m else 'no swap'))
        con.signout()
    finally:
        stop.set()
        vm.stop()
        if os.path.exists(simg):
            os.remove(simg)
    note('soak: %d rounds, %d failed' % (rnd, bad_rounds))
    with open(os.path.join(out, 'soak.txt'), 'w') as f:
        f.write('\n'.join(lines) + '\n')
    return 0 if bad_rounds == 0 else 1


if __name__ == '__main__':
    sys.exit(main())
