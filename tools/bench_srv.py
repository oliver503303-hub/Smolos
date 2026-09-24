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

v5.6 Phase 6 (measured by the guest, read on its serial console, where an
Administrator is signed in: `disk stats`, `disk bench`, `cpu`, the log):

  sftp_down2_MBps     the same 4 MiB downloaded over SFTP a second time
  <transfer>_disk_pct   for each transfer above (sftp_up, sftp_down,
                      sftp_down2, smb_up, smb_down, filestation): the share
                      of its time the disk was busy (read, write and flush
                      commands) ...
  <transfer>_core0_pct  ... and the share core 0 was busy (it runs the
                      kernel: the disk's programmed I/O, TCP/IP, every
                      system call)
  sftp_up_writes_32k, smb_up_writes_32k   disk write commands for each
                      32 KiB uploaded (each is followed by a flush)
  spawn_ms            the time core 0 takes to start a program (`run
                      hello_c`, the kernel's own timing), the least of 20
  disk_read1_us       `disk bench`: a raw 1-sector read command
  disk_read128_MBps   `disk bench`: raw reads of 128 sectors a command
  fs_write_32k_ms, fs_read_32k_ms   `disk bench`: a 32 KiB write / read
                      call through the file system
  fs_flush_pct        `disk bench`: the share of the write calls' time in flushes
  pagebench_us        `memtest pagebench`: what a page of heap costs (the
                      break moved, the page touched, the break moved back;
                      the best of five rounds)
  mem_daemons_kib     memory of the network programs (`ps`) after the transfers
  hop_us              a program's move to core 0 for a system call (`cpu`:
                      the average over the whole run; 0 with one core)

Writes OUTDIR/bench.json and OUTDIR/bench.txt. The numbers are for
comparing builds on the same host (QEMU's TCG emulation is far slower
than a real CPU or KVM), not absolute speeds.
"""
import http.client, json, os, re, shutil, ssl, subprocess, sys, tempfile, threading, time, urllib.parse, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from qemu_drive import VM  # noqa: E402
from test_vm import Tty  # noqa: E402
from test_srv import Shell  # noqa: E402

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


# v5.6 Phase 6: the guest's own counters, on the serial console
def counters(con):
    """what the disk did and how busy core 0 was, so far (`disk stats`: ms)"""
    got = con.run('disk stats')
    c = {}
    for k in ('read', 'write', 'flush'):
        m = re.search(r'%s\s+(\d+) commands, .*?(\d+) ms in all' % k, got)
        c[k], c[k + '_ms'] = (int(m.group(1)), int(m.group(2))) if m else (0, 0)
    m = re.search(r'core 0 .*?busy (\d+) ms, idle (\d+) ms', got)
    c['busy_ms'], c['idle_ms'] = (int(m.group(1)), int(m.group(2))) if m else (0, 0)
    return c


def shares(res, key, c0, c1):
    """the disk's and core 0's share of the time between two readings"""
    wall = c1['busy_ms'] + c1['idle_ms'] - c0['busy_ms'] - c0['idle_ms']
    disk = sum(c1[k + '_ms'] - c0[k + '_ms'] for k in ('read', 'write', 'flush'))
    res[key + '_disk_pct'] = round(100.0 * disk / wall, 1) if wall > 0 else 0
    res[key + '_core0_pct'] = round(100.0 * (c1['busy_ms'] - c0['busy_ms']) / wall, 1) if wall > 0 else 0


def disk_bench(con, res, d):
    got = con.run('disk bench', 900)
    with open(os.path.join(d, 'disk-bench.txt'), 'w') as f:
        f.write(got)
    m = re.search(r'1 sector  a command: +\d+ commands, (\d+) us each', got)
    res['disk_read1_us'] = int(m.group(1)) if m else 0
    m = re.search(r'128 sectors a command: +\d+ commands, \d+ us each, ([\d.]+) MB/s', got)
    res['disk_read128_MBps'] = float(m.group(1)) if m else 0
    m = re.search(r'write: \d+ calls, ([\d.]+) ms each, .*flushes (\d+)%', got)
    res['fs_write_32k_ms'], res['fs_flush_pct'] = (float(m.group(1)), int(m.group(2))) if m else (0, 0)
    m = re.search(r'read: \d+ calls, ([\d.]+) ms each', got)
    res['fs_read_32k_ms'] = float(m.group(1)) if m else 0


def spawn_times(con, n=20):
    """ms core 0 took to start hello_c (the kernel's own timing), the least
    of n (other tasks that get core 0 meanwhile only add to it)"""
    ms = []
    for _ in range(n):
        pid = con.start('hello_c')
        how, got = con.ended('hello_c', pid, 60)
        m = re.search(r"spawned 'hello_c' pid=%d .* in (\d+) us" % pid, got)
        if m:
            ms.append(int(m.group(1)) / 1000.0)
    return round(min(ms), 2) if ms else 0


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
    # v5.6 Phase 6: COM1 on a socket (the serial console reads the guest's counters)
    sock = os.path.join(tempfile.mkdtemp(prefix='sb'), 'ttyS0.sock')
    vm = VM(bimg, os.path.join(out, 'vm'), nic_spec=nic, smp=smp, serial_sock=sock)
    res = {'smp': vm.smp}
    t0 = time.time()
    vm.start()
    try:
        tty = Tty(sock)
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
        vm.wait_serial('sharing \\\\', 120)
        # (from its sign-in prompt on, the serial console keeps the kernel log off the port)
        con = Shell(tty, 'Oliver', 'secret')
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

        # v5.6 Phase 6: the disk alone, a program's start, a page of heap
        disk_bench(con, res, d)
        con.run('cd \\')
        res['spawn_ms'] = spawn_times(con)
        pid = con.start('memtest pagebench')
        how, got = con.ended('memtest', pid, 300)
        m = re.search(r'pagebench: \d+ pages .* ([\d.]+) us a page in all', got)
        res['pagebench_us'] = float(m.group(1)) if m else 0

        sh('head -c %d /dev/urandom > big.bin' % (MB << 20), d)
        S = ('sftp -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o PasswordAuthentication=no '
             '-o IdentitiesOnly=yes -i idkey -P %d -b - Oliver@127.0.0.1' % P_SSH)
        c0 = counters(con)
        rc, dt, o = sh("echo 'put big.bin /Users/Oliver/bench.bin' | timeout 900 " + S, d)
        res['sftp_up_MBps'] = round(MB / dt, 2) if rc == 0 else 0
        c1 = counters(con)
        shares(res, 'sftp_up', c0, c1)
        res['sftp_up_writes_32k'] = round((c1['write'] - c0['write']) / (MB * 32.0), 1)
        for key in ('sftp_down', 'sftp_down2'):          # the second time: the same file again
            c0 = counters(con)
            rc, dt, o = sh("echo 'get /Users/Oliver/bench.bin back.bin' | timeout 900 " + S + ' && cmp big.bin back.bin', d)
            res[key + '_MBps'] = round(MB / dt, 2) if rc == 0 else 0
            shares(res, key, c0, counters(con))
            sh('rm -f back.bin', d)
        B ='timeout 900 smbclient -t 300 //127.0.0.1/C -p %d -U Oliver%%sharepass1' % P_SMB   # (slow writes: no 20 s request timeout)
        c0 = counters(con)
        rc, dt, o = sh(B + ' -c "put big.bin Users\\Oliver\\smb.bin"', d)
        res['smb_up_MBps'] = round(MB / dt, 2) if rc == 0 and 'NT_STATUS' not in o else 0
        c1 = counters(con)
        shares(res, 'smb_up', c0, c1)
        res['smb_up_writes_32k'] = round((c1['write'] - c0['write']) / (MB * 32.0), 1)
        c0 = counters(con)
        rc, dt, o = sh(B + ' -c "get Users\\Oliver\\smb.bin smb.back" && cmp big.bin smb.back', d)
        res['smb_down_MBps'] = round(MB / dt, 2) if rc == 0 else 0
        shares(res, 'smb_down', c0, counters(con))
        c0 = counters(con)
        c = https_conn()
        t1 = time.time()
        c.request('GET', '/webapi/download?path=%2FUsers%2FOliver%2Fbench.bin', headers=dict(HDR, Cookie=cookie))
        r = c.getresponse()
        data = r.read()
        dt = time.time() - t1
        c.close()
        res['filestation_MBps'] = round(MB / dt, 2) if r.status == 200 and len(data) == MB << 20 else 0
        shares(res, 'filestation', c0, counters(con))
        res['mem_daemons_kib'] = sum(int(k) for n, k in re.findall(r'^\s*\d+\s+(\S+)\s+\S+\s+(\d+) KiB', con.run('ps'), re.M)
                                     if n in ('webadmind', 'sshd', 'smbd', 'httpsd'))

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
        m = re.search(r'hops to core 0 \(system calls, faults\): \d+, (\d+) us each', con.run('cpu'))
        res['hop_us'] = int(m.group(1)) if m else 0
        con.signout()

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
