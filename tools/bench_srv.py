#!/usr/bin/env python3
"""Performance numbers for the Server Edition (tools/bench_srv.py, v5.6).

    python3 tools/bench_srv.py SERVER-IMG OUTDIR [--smp N]

Boots a copy of the image (an Administrator, SSH and file sharing
switched on) under QEMU without KVM and measures from the host:

  boot_s              power on until the web admin listens
  signin_s            a web admin sign-in over HTTPS (the password check
                      is PBKDF2), median of 5
  webadmin_rps_1      /webapi/stats requests per second, one keep-alive
                      HTTPS connection, for 15 s
  webadmin_rps_4      the same with 4 connections at once
  sftp_up_MBps, sftp_down_MBps       4 MiB over SFTP (C: of the test image is small)
  smb_up_MBps, smb_down_MBps         4 MiB over file sharing (SMB)
  filestation_MBps    the 4 MiB file downloaded in the web admin's File
                      Station (HTTPS)
  primes_ms           `run primes 20000000` (a CPU-bound program), its own timing
  primes4_ms          four of them started one after another over SSH: the
                      slowest one's own timing (primes4_wall_s: until the last ends)
  idle_cpu_pct        host CPU the idle VM uses (percent of one host core), 30 s

Writes OUTDIR/bench.json and OUTDIR/bench.txt. The numbers are for
comparing builds on the same host (QEMU's TCG emulation is far slower
than a real CPU or KVM), not absolute speeds.
"""
import http.client, json, os, re, shutil, ssl, subprocess, sys, tempfile, threading, time, urllib.parse, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from qemu_drive import VM  # noqa: E402

P_SSH, P_SMB, P_HTTP, P_HTTPS = 16422, 16445, 16400, 16401
MB = 4                      # C: of the 16 MiB test image has about 12 MiB free


def https_conn():
    ctx = ssl.create_default_context()
    ctx.check_hostname = False
    ctx.verify_mode = ssl.CERT_NONE
    return http.client.HTTPSConnection('127.0.0.1', P_HTTPS, context=ctx, timeout=120)


HDR = {'Host': '127.0.0.1:%d' % P_HTTPS, 'Origin': 'https://127.0.0.1:%d' % P_HTTPS}


def login():
    c = https_conn()
    c.request('POST', '/webapi/login', urllib.parse.urlencode({'user': 'Oliver', 'password': 'secret'}),
              dict(HDR, **{'Content-Type': 'application/x-www-form-urlencoded'}))
    r = c.getresponse()
    body = r.read()
    c.close()
    cookie = (r.getheader('Set-Cookie') or '').split(';')[0]
    return r.status, cookie, json.loads(body or b'{}').get('csrf', '')


def rps(cookie, seconds, results, i):
    """keep-alive GETs of /webapi/stats for `seconds`"""
    n = 0
    c = https_conn()
    end = time.time() + seconds
    h = dict(HDR, Cookie=cookie, Connection='keep-alive')
    while time.time() < end:
        try:
            c.request('GET', '/webapi/stats', headers=h)
            r = c.getresponse()
            r.read()
            if r.status == 200:
                n += 1
            if (r.getheader('Connection') or '').lower() == 'close':
                c.close()
                c = https_conn()
        except (OSError, http.client.HTTPException):
            c.close()
            c = https_conn()
    c.close()
    results[i] = n


def sh(cmd, cwd, timeout=900):
    """a host command: (exit code, seconds, output); all three go to cwd/commands.log"""
    t0 = time.time()
    r = subprocess.run(['bash', '-c', cmd], cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    out = r.stdout.decode('utf-8', 'replace')
    with open(os.path.join(cwd, 'commands.log'), 'a') as f:
        f.write('$ %s\n%s[rc=%d, %.2f s]\n' % (cmd, out[-2000:], r.returncode, time.time() - t0))
    return r.returncode, time.time() - t0, out


def remote(cmd, cwd):
    return sh('timeout 120 sshpass -p secret ssh -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR '
              '-o PubkeyAuthentication=no -p %d Oliver@127.0.0.1 "%s"' % (P_SSH, cmd), cwd)[2].replace('\r', '')


def main():
    img, out = sys.argv[1], sys.argv[2]
    smp = int(sys.argv[sys.argv.index('--smp') + 1]) if '--smp' in sys.argv else None
    os.makedirs(out, exist_ok=True)
    bimg = os.path.join(out, 'bench.img')
    shutil.copy(img, bimg)
    d = os.path.join(out, 'files')
    os.makedirs(d, exist_ok=True)
    # Oliver's home with an SSH key in it (sftp -b allows no password; a
    # home is otherwise made by the setup wizard or a first sign-in)
    sh('rm -f idkey idkey.pub; ssh-keygen -q -t ed25519 -N "" -C bench@host -f idkey', d)
    subprocess.run([sys.executable, os.path.join(HERE, 'fatput.py'), bimg, '--users', 'Oliver:secret:admin:sharepass1',
                    'system/services.cfg:"icmp=1\\nwebadmin=1\\nssh=1\\nsmb=1\\n"',
                    'Users/', 'Users/Oliver/', 'Users/Oliver/.ssh/',
                    'Users/Oliver/.ssh/authorized_keys=' + os.path.join(d, 'idkey.pub')], check=True, stdout=subprocess.DEVNULL)
    nic = ('user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:%d-:22,hostfwd=tcp:127.0.0.1:%d-:445,'
           'hostfwd=tcp:127.0.0.1:%d-:5000,hostfwd=tcp:127.0.0.1:%d-:5001' % (P_SSH, P_SMB, P_HTTP, P_HTTPS))
    vm = VM(bimg, os.path.join(out, 'vm'), nic_spec=nic, smp=smp)
    res = {'smp': vm.smp}
    t0 = time.time()
    vm.start()
    try:
        vm.wait_serial('listening on port 5000', 300)
        res['boot_s'] = round(time.time() - t0, 1)
        # HTTPS starts once the random generator has had enough network input
        while 'listening on port 5001' not in vm.serial() and time.time() - t0 < 400:
            try:
                urllib.request.urlopen('http://127.0.0.1:%d/webapi/state' % P_HTTP, timeout=2).read()
            except Exception:
                pass
            time.sleep(0.3)
        vm.wait_serial('listening on port 22', 120)
        times = []
        for _ in range(5):
            t1 = time.time()
            st, cookie, csrf = login()
            times.append(time.time() - t1)
            if st != 200:
                raise SystemExit('sign-in failed: %d' % st)
        res['signin_s'] = round(sorted(times)[2], 2)
        for k, conns in (('webadmin_rps_1', 1), ('webadmin_rps_4', 4)):
            got = [0] * conns
            th = [threading.Thread(target=rps, args=(cookie, 15, got, i)) for i in range(conns)]
            [t.start() for t in th]
            [t.join() for t in th]
            res[k] = round(sum(got) / 15, 1)

        sh('head -c %d /dev/urandom > big.bin' % (MB << 20), d)
        S = ('sftp -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o PasswordAuthentication=no '
             '-o IdentitiesOnly=yes -i idkey -P %d -b - Oliver@127.0.0.1' % P_SSH)
        rc, dt, o = sh("echo 'put big.bin /Users/Oliver/bench.bin' | timeout 900 " + S, d)
        res['sftp_up_MBps'] = round(MB / dt, 2) if rc == 0 else 0
        rc, dt, o = sh("echo 'get /Users/Oliver/bench.bin back.bin' | timeout 900 " + S + ' && cmp big.bin back.bin', d)
        res['sftp_down_MBps'] = round(MB / dt, 2) if rc == 0 else 0
        vm.wait_serial('sharing \\\\', 120)
        B = 'timeout 900 smbclient -t 300 //127.0.0.1/C -p %d -U Oliver%%sharepass1' % P_SMB   # (slow writes: no 20 s request timeout)
        rc, dt, o = sh(B + ' -c "put big.bin Users\\Oliver\\smb.bin"', d)
        res['smb_up_MBps'] = round(MB / dt, 2) if rc == 0 and 'NT_STATUS' not in o else 0
        rc, dt, o = sh(B + ' -c "get Users\\Oliver\\smb.bin smb.back" && cmp big.bin smb.back', d)
        res['smb_down_MBps'] = round(MB / dt, 2) if rc == 0 else 0
        c = https_conn()
        t1 = time.time()
        c.request('GET', '/webapi/download?path=%2FUsers%2FOliver%2Fbench.bin', headers=dict(HDR, Cookie=cookie))
        r = c.getresponse()
        data = r.read()
        dt = time.time() - t1
        c.close()
        res['filestation_MBps'] = round(MB / dt, 2) if r.status == 200 and len(data) == MB << 20 else 0

        # a CPU-bound program alone, then four at once (their own ms timings)
        def primes_run(n):
            before = remote('log 200', d)
            seen = len(re.findall(r'primes up to 20000000 in (\d+) ms', before))
            t1 = time.time()
            for _ in range(n):
                remote('run primes 20000000', d)
            while time.time() - t1 < 900:
                got = remote('log 200', d)
                ms = re.findall(r'primes up to 20000000 in (\d+) ms', got)
                if len(ms) >= seen + n:
                    return max(int(x) for x in ms[-n:]), time.time() - t1
                time.sleep(2)
            return 0, 0
        res['primes_ms'], _ = primes_run(1)
        res['primes4_ms'], wall = primes_run(4)
        res['primes4_wall_s'] = round(wall, 1)

        # the idle VM: host CPU its QEMU process uses
        c = https_conn()
        c.request('POST', '/webapi/logout', '', dict(HDR, Cookie=cookie, **{'X-CSRF-Token': csrf}))
        c.getresponse().read()
        c.close()
        time.sleep(10)
        tck = os.sysconf('SC_CLK_TCK')

        def cpu():
            f = open('/proc/%d/stat' % vm.proc.pid).read().rsplit(')', 1)[1].split()
            return int(f[11]) + int(f[12])
        a = cpu()
        time.sleep(30)
        res['idle_cpu_pct'] = round((cpu() - a) / tck / 30 * 100, 1)
    finally:
        vm.stop()
    with open(os.path.join(out, 'bench.json'), 'w') as f:
        json.dump(res, f, indent=1)
    txt = '\n'.join('%-18s %s' % (k, v) for k, v in res.items())
    with open(os.path.join(out, 'bench.txt'), 'w') as f:
        f.write(txt + '\n')
    print(txt)


if __name__ == '__main__':
    main()
