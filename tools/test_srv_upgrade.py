#!/usr/bin/env python3
"""Updating a released Server Edition to this build (tools/test_srv_upgrade.py).

    python3 tools/test_srv_upgrade.py OLD-IMG NEW-SUP OUTDIR

OLD-IMG is a released server's disk image (run_regression.sh's srvupgrade:
versions/server-v5.6/smolos-server-v5.6.img); the test works on a copy
and never changes the release folder. NEW-SUP is this build's update file
(build-server/smolos-*-server.sup). The server is updated the way its
owner would do it:

  1. The old server gets an Administrator account, its network services
     switched on and a file on C:, and starts. On the serial console: its
     version, and `mem` once the services run (its memory at start).
  2. NEW-SUP is uploaded in its web admin (Control Panel > Update &
     Restore: POST /webapi/update, checked by the old server's kernel)
     and installed (/webapi/update/apply); the server restarts.
  3. On the host: the disk's stage2, kernel and app pack are the update
     file's, and the MBR says where the pack is and how long it is.
  4. The new build starts from that disk: every program in its app pack
     is unpacked (as many from LZ4 as the pack holds that way; none is
     corrupt) and shared; `mem` at start is compared with the old
     server's; the web admin signs in over HTTPS and tells the update's
     version; SSH (a command run), file sharing (a listing) and HTTPS
     hosting (a page) work; on the serial console `ver`, programs from the
     pack run (hello_c with arguments, primes), `mem verify` says every
     shared program is as in the pack; the account and the file on C: are
     still there; no kernel fault.

Writes OUTDIR/checks.txt; the last line reads
"test_srv_upgrade: N passed, 0 failed".
"""
import os, re, shutil, ssl, struct, subprocess, sys, tempfile, time, urllib.request, http.client

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from qemu_drive import VM              # noqa: E402
from test_vm import Tty, Web, ssh      # noqa: E402
import test_srv                        # noqa: E402
from test_srv import Shell, fatput, app_lines   # noqa: E402
from fat32 import Fat32                # noqa: E402

passed = failed = 0
lines = []
test_srv.lines = lines                 # (Shell notes what went wrong there)

P_HTTP, P_WEB, P_SSH, P_WWW, P_SMB = 15710, 15711, 15712, 15713, 15714
NIC = ('user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:%d-:5000,hostfwd=tcp:127.0.0.1:%d-:5001,'
       'hostfwd=tcp:127.0.0.1:%d-:22,hostfwd=tcp:127.0.0.1:%d-:443,hostfwd=tcp:127.0.0.1:%d-:445'
       % (P_HTTP, P_WEB, P_SSH, P_WWW, P_SMB))
SERVICES = (('web admin', 'listening on port 5000'), ('web admin HTTPS', 'listening on port 5001'),
            ('SSH', 'listening on port 22'), ('file sharing', 'sharing \\\\'), ('HTTPS hosting', 'listening on port 443'))
KEEP = 'kept across the update\n'


def ok(cond, what, detail=''):
    global passed, failed
    if cond:
        passed += 1
        lines.append('PASS ' + what)
    else:
        failed += 1
        lines.append('FAIL ' + what + (': ' + str(detail)[:400] if detail else ''))
    print(lines[-1], flush=True)


def info(text):
    lines.append('INFO ' + text)
    print(lines[-1], flush=True)


def sup_parts(sup):
    """the update file's stage2, kernel and app pack (tools/mkupdate.py's layout)"""
    s1, s2, kb, pb = struct.unpack_from('<IIII', sup, 80)
    at = 256 + s1
    return sup[at:at + s2], sup[at + s2:at + s2 + kb], sup[at + s2 + kb:at + s2 + kb + pb]


def pack_counts(pack):
    """(programs, how many are stored compressed) in an app pack"""
    count = struct.unpack_from('<I', pack, 8)[0]
    packed = sum(1 for i in range(count) if struct.unpack_from('<I', pack, 24 + 48 * i + 44)[0])
    return count, packed


def boot(img, out, name):
    """the VM with COM1 on a socket; (vm, tty) once every service listens
    (HTTPS needs the random generator fed: network traffic, as the other
    tests do) or 240 s went by"""
    sock = os.path.join(tempfile.mkdtemp(prefix='su'), 'ttyS0.sock')
    vm = VM(img, os.path.join(out, name), serial_sock=sock, nic_spec=NIC)
    vm.start()
    t = Tty(sock)
    vm.wait_serial('listening on port 5000', 180)
    end = time.time() + 240
    while time.time() < end and not all(n in vm.serial() for _, n in SERVICES):
        try:
            urllib.request.urlopen('http://127.0.0.1:%d/webapi/state' % P_HTTP, timeout=2).read()
        except Exception:
            pass
        time.sleep(0.5)
    return vm, t


def mem_numbers(text):
    """`mem`: {kernel, free, cache, programs (MiB), shared (KiB), per program KiB}
    (server-v5.6's has no "virtual machines" yet)"""
    r = {}
    m = re.search(r'free (\d+) MiB, disk cache (\d+) MiB, programs (\d+) MiB, (?:virtual machines \d+ MiB, )?kernel (\d+) MiB', text)
    if m:
        r.update(free=int(m.group(1)), cache=int(m.group(2)), programs=int(m.group(3)), kernel=int(m.group(4)))
    m = re.search(r'shared code: (\d+) KiB', text)
    if m:
        r['shared'] = int(m.group(1))
    r['each'] = dict((n, int(k)) for n, k in re.findall(r'^\s*\d+\s+(\S+)\s+(\d+) KiB\s+\d+ KiB\s+\d+ KiB', text, re.M))
    return r


def trouble(text):
    return [l for l in text.splitlines()
            if 'KERNEL PANIC' in l or 'non-critical task' in l or 'fault inside a syscall' in l or 'double fault' in l
            or '[net] BUG' in l or ('[exception]' in l and 'CS=0x8' in l)]


def main():
    if len(sys.argv) != 4:
        print(__doc__)
        return 2
    old_img, sup_path, out = sys.argv[1], sys.argv[2], sys.argv[3]
    os.makedirs(out, exist_ok=True)
    sup = open(sup_path, 'rb').read()
    stage2, kernel, pack = sup_parts(sup)
    count, packed = pack_counts(pack)
    version = sup[32:48].rstrip(b'\0').decode()
    info('%s: SmolOS %s, kernel %d bytes, app pack %d bytes (%d programs, %d of them LZ4-compressed)'
         % (os.path.basename(sup_path), version, len(kernel), len(pack), count, packed))
    img = os.path.join(out, 'upgrade.img')
    shutil.copy(old_img, img)
    fatput(img, '--users', 'Oliver:secret:admin:sharepass1', 'system/services.cfg:"icmp=1\\nwebadmin=1\\nssh=1\\nsmb=1\\nhttps=1\\n"',
           'keep.txt:"%s"' % KEEP.replace('\n', '\\n'))

    # 1-2. the old server, then the update through its web admin
    vm, t = boot(img, out, 'old')
    old = {}
    try:
        sl = vm.serial()
        banner = re.search(r'=== SmolOS .* booting \(build [^)]*\) ===', sl)
        info('the old server: %s' % (banner.group(0) if banner else '?'))
        info('its app pack: %s' % '; '.join(l.strip() for l in sl.splitlines() if l.startswith('[pak]')))
        ok(all(n in sl for _, n in SERVICES), 'the old server starts with its network services on',
           [w for w, n in SERVICES if n not in sl])
        sh = Shell(t, 'Oliver', 'secret')
        info('old ver: %s' % sh.run('ver').strip())
        got = sh.run('mem')
        old = mem_numbers(got)
        info('old mem: %s' % ' | '.join(l.strip() for l in got.splitlines() if l.strip()))
        sh.signout()
        w = Web(P_WEB)
        ok(w.login('Oliver', 'secret'), 'signed in to the old server\'s web admin (HTTPS)')
        st, j = w.req('POST', '/webapi/update', sup, 'application/octet-stream')
        ok(st == 200 and j.get('ok') and j.get('version') == version,
           'the old server\'s kernel checks the update file and accepts it', (st, j))
        st, j = w.req('POST', '/webapi/update/apply', '')
        ok(st == 200 and j.get('ok'), 'the old server installs it', (st, j))
        t0 = time.time()
        while vm.proc.poll() is None and time.time() - t0 < 120:
            time.sleep(0.3)
        sl = vm.serial()
        ok(vm.proc.poll() is not None and '[update] installed SmolOS server ' + version in sl
           and '[power] the disk is idle: restarting' in sl, 'installed, then a clean restart', sl[-600:])
        ok(not trouble(sl), 'no kernel fault on the old server', trouble(sl)[:4])
    finally:
        vm.stop()

    # 3. the disk holds the update's parts
    with open(img, 'rb') as f:
        disk = f.read(6144 * 512)
    ok(disk[4 * 512:4 * 512 + len(stage2)] == stage2 and disk[68 * 512:68 * 512 + len(kernel)] == kernel
       and disk[2048 * 512:2048 * 512 + len(pack)] == pack,
       'the disk holds the update file\'s stage2, kernel and app pack')
    off, ln = struct.unpack_from('<II', disk, 438)
    ok(off == 2048 * 512 and ln == len(pack), 'the MBR points at the new app pack (%d bytes)' % ln, (off, ln))

    # 4. the new build
    vm, t = boot(img, out, 'new')
    try:
        sl = vm.serial()
        banner = re.search(r'=== SmolOS .* booting \(build [^)]*\) ===', sl)
        info('the new server: %s' % (banner.group(0) if banner else '?'))
        paks = [l.strip() for l in sl.splitlines() if l.startswith('[pak]')]
        info('its app pack: %s' % '; '.join(paks))
        want = '[pak] shared code: %d programs on page boundaries' % count
        lz = ', %d of them unpacked from' % packed
        ok(any(l.startswith(want) and (lz in l if packed else '(LZ4)' not in l) for l in paks) and 'corrupt' not in sl,
           'the new kernel unpacks every program of the new pack (%d, %d from LZ4) and shares them' % (count, packed), paks)
        up = [w for w, n in SERVICES if n in sl]
        ok(len(up) == len(SERVICES), 'the new build starts every network service: %s' % ', '.join(up),
           [w for w, n in SERVICES if n not in sl])
        # its memory at start, taken as the old server's was: before anything used it
        sh = Shell(t, 'Oliver', 'secret')
        got = sh.run('mem')
        new = mem_numbers(got)
        info('new mem: %s' % ' | '.join(l.strip() for l in got.splitlines() if l.strip()))
        ok(new.get('shared', 0) > 0, 'shared code: %s KiB' % new.get('shared'), got)
        if old.get('kernel') is not None and new.get('kernel') is not None:
            info('memory at start, the old server -> this build: kernel %d -> %d MiB, programs %d -> %d MiB, '
                 'shared code %s -> %s KiB; the network services (KiB): %s'
                 % (old['kernel'], new['kernel'], old['programs'], new['programs'], old.get('shared'), new.get('shared'),
                    ', '.join('%s %s -> %s' % (n, old['each'].get(n), new['each'].get(n))
                              for n in ('webadmind', 'sshd', 'smbd', 'httpsd'))))
            ok(new['kernel'] <= old['kernel'] + 1 and new['programs'] <= old['programs'] + 1,
               'no big increase in memory at start (the kernel\'s and the programs\' within 1 MiB of the old server\'s)', (old, new))
        w = Web(P_WEB)
        ok(w.login('Oliver', 'secret'), 'the web admin signs in over HTTPS (the account survived)')
        st, j = w.req('GET', '/webapi/info')
        ok(st == 200 and j.get('version') == version, 'the web admin tells the version: %s' % j.get('version'), (st, j))
        got = ssh(P_SSH, 'Oliver', 'secret', 'ver')
        ok('SmolOS' in got and version in got, 'SSH: a command runs (%s)' % got.strip()[:80], got)
        r = subprocess.run('timeout 60 smbclient //127.0.0.1/C -p %d -U Oliver%%sharepass1 -c ls 2>&1' % P_SMB,
                           shell=True, stdout=subprocess.PIPE)
        got = r.stdout.decode('utf-8', 'replace')
        ok('keep.txt' in got, 'file sharing: C: is listed, keep.txt in it', got[-300:])
        try:
            c = http.client.HTTPSConnection('127.0.0.1', P_WWW, context=ssl._create_unverified_context(), timeout=30)
            c.request('GET', '/')
            code = c.getresponse().status
        except Exception as e:  # noqa: BLE001
            code = repr(e)
        ok(code in (200, 404), 'HTTPS hosting answers a page (%s)' % code)
        got = sh.run('ver')
        ok('SmolOS' in got, 'the serial console: %s' % got.strip())
        sh.run('cd \\')
        pid = sh.start('hello_c upgraded "two words"')
        how, got = sh.ended('hello_c', pid)
        said = app_lines(got, 'hello_c')
        ok(how == 'exited (0)' and 'Hello from a C program on SmolOS!' in said and '  argv[2] = "two words" (9 chars)' in said,
           'a program from the new pack runs: hello_c with its arguments (%s)' % how, said)
        pid = sh.start('primes 200000')
        how, got = sh.ended('primes', pid)
        ok(how == 'exited (0)' and any(l.startswith('17984 primes up to 200000') for l in app_lines(got, 'primes')),
           'primes 200000: 17984 primes', app_lines(got, 'primes')[-2:])
        got = sh.run('mem verify')
        ok('every program as in the app pack' in got, 'mem verify: every shared program is as in the app pack', got)
        bad = trouble(sh.log(300) + vm.serial())
        ok(not bad, 'no kernel fault on the new build', bad[:4])
        sh.signout()
    finally:
        vm.stop()
    with open(img, 'rb') as f:
        kept = Fat32(f, 6144).read_file('/keep.txt')
    ok(kept == KEEP.encode(), 'the file on C: is still there, unchanged', kept)
    os.remove(img)
    return 0


if __name__ == '__main__':
    try:
        main()
    except Exception as e:  # a wait that never matched, a dead socket...
        import traceback
        traceback.print_exc()
        ok(False, 'test_srv_upgrade', repr(e))
    lines.append('test_srv_upgrade: %d passed, %d failed' % (passed, failed))
    print(lines[-1])
    out = sys.argv[3] if len(sys.argv) == 4 else '.'
    with open(os.path.join(out, 'checks.txt'), 'w') as f:
        f.write('\n'.join(lines) + '\n')
    sys.exit(0 if failed == 0 and passed > 0 else 1)
