#!/usr/bin/env python3
"""The Server Edition's own test suites (tools/test_srv.py, v5.6).

    python3 tools/test_srv.py SERVER-IMG OUTDIR PART

The owner froze the Desktop Edition at v5.5, so the tests of programs,
files and network services that ran on its desktop run here, on the
Server image, without a desktop: through the serial console (as
Proxmox's serial terminal) and over the network. Programs run without a
window there; what they print goes to the log (the `log` command).

PART is one of
  programs  the C library self-test, arguments, a sieve, `cat`, every
            kind of crash (crashme), system calls made with the direction
            flag set (memtest std), a program that never ends and
            `kill`, `kill` during file-system calls (diskstress), eight
            programs at once, memory back after they end, who may `run`
  mem8g     the same library test and a big sieve with 8 GiB of RAM
  net       SSH (password, key, refused), SFTP and SCP (round trips,
            refused paths), file sharing (SMB, with the fuzzer), the
            web server (HTTP, HTTPS with its fuzzer), programs using the
            network (tcpget, fetch), programs killed in the middle of
            network calls 20 times (sending, in recv, in connect to a
            port that never answers: no connection is left behind),
            time sync against a time server that answers falsely twice
            first
  boot      the compressed kernel: a plain one still starts, damaged
            ones are refused before they run; two programs damaged in the
            app pack (LZ4) are left out and the others run; a pack with
            programs stored both ways (LZ4 and as they are) works
  smp       the cores (v5.6): at 1, 2, 4, 8 and 12 cores, how many run
            (at most 8), `cpu`, `cpu ping`, what the sleeping cores cost
            the host, the 1-core switch (cpu.cfg) across a restart
  mem       memory (v5.6 Phase 6): the server at 64, 96, 128 and 1024 MiB
            of RAM with its four network programs on: which services
            start, the free frames, what each program takes; then (at
            1024 MiB) memtest's modes: pages on first use (stack, .bss),
            code read-only, free() giving memory back, a heap bigger than
            memory refused, shared code unchanged; and the disk cache (a
            file read twice comes from the disk once). Also OUTDIR/mem.json.
  swap      the encrypted swap file (v5.6 Phase 6): a 1 GiB disk (C: grown
            at the first start), 96 MiB of RAM: the file is made and
            nobody may open it; three 32 MiB programs run through it with
            every page right; a page changed in the file ends its program;
            no page is in the file in the clear

Every part boots its own VM. SMOLOS_SMP=N runs them with N cores (the
smp part sets its own).
Writes OUTDIR/checks.txt; the last line reads
"test_srv: N passed, 0 failed" when everything worked.
"""
import hashlib, json, os, re, shutil, socket, subprocess, sys, tempfile, threading, time, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from qemu_drive import VM  # noqa: E402
from test_vm import Tty, ssh  # noqa: E402

passed = failed = 0
lines = []
READY = 'listening on port 5000'           # the web admin: the boot has finished


def ok(cond, what, detail=''):
    global passed, failed
    if cond:
        passed += 1
        lines.append('PASS ' + what)
    else:
        failed += 1
        lines.append('FAIL ' + what + (': ' + str(detail)[:400] if detail else ''))
    print(lines[-1], flush=True)


def fatput(img, *args):
    subprocess.run([sys.executable, os.path.join(HERE, 'fatput.py'), img] + list(args), check=True, stdout=subprocess.DEVNULL)


def host(cmd, cwd, timeout=600):
    """a host command (bash); its output, also appended to cwd/host.log"""
    r = subprocess.run(['bash', '-c', cmd], cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    out = r.stdout.decode('utf-8', 'replace')
    with open(os.path.join(cwd, 'host.log'), 'a') as f:
        f.write('$ %s\n%s[rc=%d]\n' % (cmd, out, r.returncode))
    return out


PROMPT = re.compile(r'(?:^|\n)[^\r\n]*@[^\r\n]* C:[^\r\n]*> $')


class Shell:
    """an Administrator signed in on the serial console"""

    def __init__(self, t, user, pw):
        self.t = t
        t.quiet_for(1)
        t.send('\r')
        t.expect('login: ', 30)
        t.send(user + '\r')
        t.expect('Password: ', 15)
        t.send(pw + '\r')
        got = t.expect('> ', 30)
        if 'Type \'help\'' not in got:
            raise RuntimeError('sign-in on the serial console failed: %r' % got[-300:])

    def run(self, cmd, timeout=60):
        """one command; its output (without the echoed command line)"""
        with self.t.lock:
            self.t.buf = ''
        self.t.send(cmd + '\r')
        end = time.time() + timeout
        while True:
            with self.t.lock:
                b = self.t.buf.replace('\r', '')
                m = PROMPT.search(b)
                if m:
                    self.t.buf = ''
                    out = b[:m.start()]
                    nl = out.find('\n')
                    return out[nl + 1:] if nl >= 0 else ''
            if time.time() > end:
                raise TimeoutError('no prompt after %r; got %r' % (cmd, b[-400:]))
            time.sleep(0.05)

    def log(self, n=150):
        return self.run('log %d' % n, 60)

    def log_wait(self, needle, timeout=60, n=150):
        """the log (its last n lines) once it shows needle (a string or a regex)"""
        end = time.time() + timeout
        while True:
            got = self.log(n)
            if (needle.search(got) if hasattr(needle, 'search') else needle in got):
                return got
            if time.time() > end:
                return got
            time.sleep(1)

    def start(self, cmdline):
        """`run` a program; its pid (0 if it did not start: the answer and
        the log's end are noted)"""
        got = self.run('run ' + cmdline)
        m = re.search(r'started \S+ \(pid (\d+)\)', got)
        if not m:
            lines.append('INFO run %s: %r; log: %r' % (cmdline, got[-200:], self.log(30)[-1500:]))
            print(lines[-1], flush=True)
        return int(m.group(1)) if m else 0

    def ended(self, name, pid, timeout=120):
        """wait until the program ended; (how, the log)"""
        pat = re.compile(r"'%s' pid=%d (exited \(-?\d+\)|terminated: [^\n]*|killed[^\n]*)" % (re.escape(name), pid))
        got = self.log_wait(pat, timeout)
        m = pat.search(got)
        if not m:
            lines.append('INFO %s pid %d did not end within %d s; log: %r' % (name, pid, timeout, got[-2000:]))
            print(lines[-1], flush=True)
        return (m.group(1) if m else ''), got

    def free_frames(self):
        m = re.search(r'free=(\d+)\s+total=(\d+)', self.run('free'))
        return (int(m.group(1)), int(m.group(2))) if m else (0, 0)

    def signout(self):
        self.t.send('exit\r')
        self.t.expect('Signed out.', 15)


def ssh_banner(port, timeout):
    """the SSH server on that forwarded port sends its banner"""
    end = time.time() + timeout
    while time.time() < end:
        try:
            with socket.create_connection(('127.0.0.1', port), timeout=3) as c:
                c.settimeout(3)
                if c.recv(64).startswith(b'SSH-2.0-'):
                    return True
        except OSError:
            pass
        time.sleep(0.5)
    return False


def app_lines(logtext, name):
    """what a program printed (its lines in the log, the tag removed)"""
    tag = '[app %s] ' % name
    return [l.split(tag, 1)[1] for l in logtext.splitlines() if tag in l]


def boot(img, out, name, users, services, nic=None, mem=1024, smp=None, fresh=True):
    """a copy of the image with accounts and services.cfg (fresh=False:
    the copy made before, as it was left); the VM with COM1 on a socket;
    (vm, tty, image) once the web admin listens"""
    simg = os.path.join(out, name + '.img')
    if fresh:
        shutil.copy(img, simg)
        fatput(simg, '--users', users, 'system/services.cfg:"%s"' % services)
    d = tempfile.mkdtemp(prefix='st')
    sock = os.path.join(d, 'ttyS0.sock')
    vm = VM(simg, os.path.join(out, name + ('' if fresh else '-again')), serial_sock=sock, mem=mem,
            nic_spec=nic or 'user,model=virtio-net-pci', smp=smp)
    vm.start()
    t = Tty(sock)
    vm.wait_serial(READY, 180)
    return vm, t, simg


def no_kernel_trouble(sh, vm, what):
    got = sh.log(200)
    bad = [l for l in (got + vm.serial()).splitlines()
           if 'KERNEL PANIC' in l or 'non-critical task' in l or 'fault inside a syscall' in l or 'double fault' in l
           or '[net] BUG' in l
           or ('[exception]' in l and 'CS=0x8' in l)]
    ok(not bad, 'no kernel fault (%s)' % what, bad[:4])


# ----------------------------------------------------------------------
# programs
# ----------------------------------------------------------------------
def part_programs(img, out):
    port = 16222
    vm, t, simg = boot(img, out, 'programs', 'Oliver:secret:admin,Bob:bobpw:standard',
                       'icmp=1\\nwebadmin=1\\nssh=1\\n',
                       nic='user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:%d-:22' % port)
    try:
        sh = Shell(t, 'Oliver', 'secret')
        ok(True, 'an Administrator signs in on the serial console')
        got = sh.run('run list')
        ok(all(p in got for p in ('libctest', 'hello_c', 'primes', 'crashme', 'diskstress', 'cat')),
           'run list names the programs (crashme too)', got)
        free0, total = sh.free_frames()
        ok(free0 > 0, 'free: %d of %d frames free' % (free0, total))
        sh.run('cd \\')

        # the C library self-test (files in C:\, the working folder)
        pid = sh.start('libctest')
        ok(pid > 0, 'run libctest starts it (pid %d)' % pid)
        how, got = sh.ended('libctest', pid)
        out_l = app_lines(got, 'libctest')
        ok(how == 'exited (0)', 'libctest ends with exit code 0', how or got[-500:])
        ok(any(re.search(r'\d+ passed, 0 failed: ALL PASS', l) for l in out_l), 'libctest: every check passes',
           [l for l in out_l if 'passed' in l or 'FAIL' in l])
        ok(sum(1 for l in out_l if re.match(r'\S+/\S+\s+PASS$', l)) == 5, 'libctest prints its five groups as PASS', out_l[:10])
        ok(not any(l.startswith('[libctest] [libctest]') for l in out_l),
           'stderr goes to the log once (not twice)', [l for l in out_l if 'passed' in l])

        # arguments, a quoted argument, no stdin (end of file at once)
        pid = sh.start('hello_c one "two words" three')
        how, got = sh.ended('hello_c', pid)
        out_l = app_lines(got, 'hello_c')
        ok('Hello from a C program on SmolOS!' in out_l, 'hello_c prints without a window', out_l)
        ok('pid %d, 3 arguments' % pid in out_l and '  argv[2] = "two words" (9 chars)' in out_l,
           'hello_c gets three arguments, the quoted one whole', out_l)
        ok(how == 'exited (0)' and not any('Nice to meet you' in l for l in out_l),
           'reading stdin without a console: end of file, the program goes on and ends', (how, out_l[-2:]))

        # a long computation with the heap
        pid = sh.start('primes 200000')
        how, got = sh.ended('primes', pid)
        ok(how == 'exited (0)' and any(l.startswith('17984 primes up to 200000, largest 199999') for l in app_lines(got, 'primes')),
           'primes 200000: 17984 primes', app_lines(got, 'primes')[-3:])

        # cat with a file the shell wrote
        sh.run('write srvtest.txt hello from the serial console')
        pid = sh.start('cat -n srvtest.txt')
        how, got = sh.ended('cat', pid)
        ok(how == 'exited (0)' and any(l.strip() == '1  hello from the serial console' for l in app_lines(got, 'cat')),
           'cat -n prints the file', app_lines(got, 'cat'))

        # every kind of crash: the program ends, the server does not
        for mode, why in (('null', 'Page Fault'), ('div0', 'Divide'), ('stack', 'Page Fault'), ('kernel', 'Page Fault'),
                          ('priv', 'General Protection'), ('ud', 'Invalid Opcode')):
            pid = sh.start('crashme ' + mode)
            how, got = sh.ended('crashme', pid, 60)
            ok(how.startswith('terminated') and why.lower() in how.lower(), 'crashme %s: ended by the kernel (%s)' % (mode, how), got[-600:])
        pid = sh.start('crashme badptr')
        how, got = sh.ended('crashme', pid, 60)
        ok(how == 'exited (0)' and any('the kernel refused the pointer' in l for l in app_lines(got, 'crashme')),
           'crashme badptr: the system call refuses a kernel pointer, the program goes on', (how, app_lines(got, 'crashme')[-2:]))
        pid = sh.start('crashme exit 7')
        how, got = sh.ended('crashme', pid, 60)
        ok(how == 'exited (7)', 'an exit code reaches the log (7)', how)
        ok('SmolOS' in sh.run('ver'), 'the serial console still answers after the crashes')
        # v5.6 Phase 6: system calls made with the direction flag set (a
        # program's `std`): the kernel clears it on entry, so its copies run
        # forwards (SYS_STATS wrote below the program's buffer before)
        pid = sh.start('memtest std')
        how, got = sh.ended('memtest', pid, 60)
        said = app_lines(got, 'memtest')
        ok(how == 'exited (0)' and any('4 of 4 system calls right with DF=1' in l for l in said),
           'memtest std: read, write, stat and stats made with DF=1 give right answers', (how, said))

        # a program that never ends: ps shows it, kill ends it
        pid = sh.start('crashme loop')
        time.sleep(3)
        got = sh.run('ps')
        ok(re.search(r'^\s*%d\s+crashme\s+Oliver' % pid, got, re.M) is not None, 'ps shows the looping program as Oliver\'s', got)
        got = sh.run('kill %d' % pid)
        ok('ending it' in got, 'kill %d' % pid, got)
        how, got = sh.ended('crashme', pid, 60)
        ok(how.startswith('killed'), 'the looping program is ended (%s)' % how, got[-300:])
        time.sleep(2)
        ok(re.search(r'^\s*%d\s+crashme' % pid, sh.run('ps'), re.M) is None, 'ps no longer shows it')

        # kill during file-system calls, at different moments
        for delay in (0.5, 1.5, 3):
            pid = sh.start('diskstress')
            time.sleep(delay)
            got = sh.run('kill %d' % pid)
            how, lg = sh.ended('diskstress', pid, 60)
            # killed at once, or (inside a file-system call) when the call returns: exit code -9
            ok('ending it' in got and (how.startswith('killed') or how == 'exited (-9)'),
               'diskstress killed after %.1f s (%s)' % (delay, how), lg[-300:])
        sh.run('write after.txt the file system still works')
        ok('the file system still works' in sh.run('cat after.txt'), 'the file system works after the kills')
        pid = sh.start('diskstress 12')
        how, got = sh.ended('diskstress', pid, 180)
        ok(how == 'exited (0)' and 'done' in app_lines(got, 'diskstress'), 'diskstress 12 rounds: every byte read back', how)

        # a program with a window (a game): refused a window, it ends
        pid = sh.start('tetris')
        how, got = sh.ended('tetris', pid, 60)
        ok(pid > 0 and how == 'exited (0)', 'a program with a window starts and ends by itself (no desktop)', (pid, how))

        # eight programs at once
        pids = [sh.start('primes 300000') for _ in range(6)] + [sh.start('hello_c at-once'), sh.start('diskstress 3')]
        ok(all(pids), 'eight programs started at once', pids)
        t0 = time.time()
        names = ['primes'] * 6 + ['hello_c', 'diskstress']
        while True:
            got = sh.log(200)
            done = sum(1 for p, name in zip(pids, names) if re.search(r"'%s' pid=%d exited \(0\)" % (name, p), got))
            if done == 8 or time.time() - t0 > 300:
                break
            time.sleep(2)
        ok(done == 8, 'all eight end with exit code 0 (%.0f s)' % (time.time() - t0), got[-800:])
        ok(sum(1 for l in app_lines(got, 'primes') if l.startswith('25997 primes up to 300000')) == 6,
           'each of the six sieves finds 25997 primes', app_lines(got, 'primes')[-8:])
        time.sleep(3)
        free1, _ = sh.free_frames()
        ok(free1 >= free0 - 256, 'the memory comes back after the programs ended (%d -> %d frames free)' % (free0, free1))

        # who may run programs from where
        ok('not available over the network' in sh.run('open srvtest.txt'), 'open (a desktop window) is refused on the serial console')
        ok(ssh_banner(port, 120), 'SSH answers (switched on in services.cfg)')
        got = ssh(port, 'Oliver', 'secret', 'run hello_c via-ssh')
        ok('started hello_c' in got and 'output goes to the log' in got, 'an Administrator runs a program over SSH', got)
        m = re.search(r'pid (\d+)', got)
        how, lg = sh.ended('hello_c', int(m.group(1)) if m else -1, 60)
        ok(any('argv[1] = "via-ssh"' in l for l in app_lines(lg, 'hello_c')), 'its output is in the log', app_lines(lg, 'hello_c')[-4:])
        got = ssh(port, 'Bob', 'bobpw', 'run hello_c')
        ok('Access is denied' in got and 'started' not in got, 'a Standard user may not run programs over SSH', got)
        got = ssh(port, 'Oliver', 'secret', 'run Paint')
        ok('not available' in got or 'unknown app' in got or 'started paint' in got.lower(), 'run Paint over SSH does not open a desktop window', got)
        no_kernel_trouble(sh, vm, 'programs')
        sh.signout()
    finally:
        vm.stop()


# ----------------------------------------------------------------------
# mem8g
# ----------------------------------------------------------------------
def part_mem8g(img, out):
    port = 16522
    vm, t, simg = boot(img, out, 'mem8g', 'Oliver:secret:admin', 'icmp=1\\nwebadmin=1\\nssh=1\\n', mem=8192,
                       nic='user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:%d-:22' % port)
    try:
        sh = Shell(t, 'Oliver', 'secret')
        free0, total = sh.free_frames()
        ok(total > 1900000, '8 GiB of RAM seen (%d frames)' % total, sh.run('free'))
        sh.run('cd \\')
        pid = sh.start('libctest')
        how, got = sh.ended('libctest', pid)
        ok(how == 'exited (0)' and any(re.search(r'passed, 0 failed: ALL PASS', l) for l in app_lines(got, 'libctest')),
           'libctest passes with 8 GiB', (how, app_lines(got, 'libctest')[-3:]))
        pid = sh.start('primes 20000000')
        how, got = sh.ended('primes', pid, 300)
        ok(how == 'exited (0)' and any(l.startswith('1270607 primes up to 20000000') for l in app_lines(got, 'primes')),
           'primes 20000000 (a 20 MB block): 1270607 primes', (how, app_lines(got, 'primes')[-2:]))
        time.sleep(2)
        free1, _ = sh.free_frames()
        ok(free1 >= free0 - 256, 'the 20 MB come back (%d -> %d frames free)' % (free0, free1))
        # v5.6: a program started from a process (sshd), its memory above
        # 1 GiB: its arguments arrive, and sshd is left intact
        ok(ssh_banner(port, 120), 'SSH answers')
        for i in range(3):
            got = ssh(port, 'Oliver', 'secret', 'run hello_c eight-gig-%d' % i)
            m = re.search(r'pid (\d+)', got)
            how, lg = sh.ended('hello_c', int(m.group(1)) if m else -1, 60)
            ok(any('argv[1] = "eight-gig-%d"' % i in l for l in app_lines(lg, 'hello_c')),
               'run over SSH with 8 GiB (%d): the program gets its argument' % i, (got, app_lines(lg, 'hello_c')[-3:]))
        got = ssh(port, 'Oliver', 'secret', 'ver')
        ok('SmolOS' in got, 'sshd still works after starting them', got)
        no_kernel_trouble(sh, vm, 'mem8g')
        sh.signout()
    finally:
        vm.stop()


# ----------------------------------------------------------------------
# net
# ----------------------------------------------------------------------
SSHO = '-o StrictHostKeyChecking=no -o UserKnownHostsFile=known -o LogLevel=ERROR'
NB_PAT = bytes(range(251)) * 263           # netbench's bytes: byte i of a stream is i % 251


def netstat_rows(sh):
    """netstat's rows (listeners and connections), sorted"""
    return sorted(l.strip() for l in sh.run('netstat').splitlines() if l.strip().startswith('tcp'))


def netstat_settled(sh, timeout=60):
    """netstat once no connection is opening or closing any more"""
    busy = ('SYN_', 'FIN_WAIT', 'CLOSING', 'LAST_ACK', 'TIME_WAIT', 'CLOSE_WAIT')
    end = time.time() + timeout
    while True:
        rows = netstat_rows(sh)
        if not any(b in r for r in rows for b in busy) or time.time() > end:
            return rows
        time.sleep(1)


def kill_loop(sh, rounds, p_nb, p_hold, p_black):
    """v5.6: programs killed in the middle of their network calls, `rounds`
    times each: netbench sending (source), tcpget waiting in recv() for a
    server that keeps quiet, tcpget waiting in connect() for a port that
    never answers (SYN_SENT). Every connection must go away: netstat is
    back to what it was before. The netbench streams are checked byte by
    byte up to where they were cut."""
    stop = threading.Event()
    held = []                                   # the quiet server's connections that sent a request
    socks = []

    def hold_srv(ls):                           # reads until the other side closes, answers nothing
        while not stop.is_set():
            try:
                c, _ = ls.accept()
            except socket.timeout:
                continue
            except OSError:
                return

            def drain(c=c):
                c.settimeout(120)
                seen = False
                try:
                    while True:
                        b = c.recv(4096)
                        if not b:
                            break
                        if not seen:
                            held.append(1)
                            seen = True
                except OSError:
                    pass
                c.close()
            threading.Thread(target=drain, daemon=True).start()
    ls = socket.socket()
    ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ls.bind(('127.0.0.1', p_hold))
    ls.listen(8)
    ls.settimeout(1)
    socks.append(ls)
    threading.Thread(target=hold_srv, args=(ls,), daemon=True).start()
    # a port that never answers: a listener whose queue is full (one
    # connection nobody takes); the host drops every further SYN, so
    # QEMU never completes the VM's connection
    bh = socket.socket()
    bh.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    bh.bind(('127.0.0.1', p_black))
    bh.listen(0)
    socks.append(bh)
    for _ in range(2):
        f = socket.socket()
        f.setblocking(False)
        f.connect_ex(('127.0.0.1', p_black))
        socks.append(f)
    time.sleep(0.5)

    base = netstat_settled(sh)
    streams = []                                # netbench source: (bytes received, all as sent)
    nb_ok = hold_ok = syn_ok = killed = 0
    t0 = time.time()
    for i in range(rounds):
        # netbench source, killed after 256 KiB
        pid = sh.start('netbench source 7000 64')
        mid = threading.Event()
        res = [0, True]

        def reader(res=res, mid=mid):
            end = time.time() + 60
            while time.time() < end:
                try:
                    s = socket.create_connection(('127.0.0.1', p_nb), timeout=10)
                except OSError:
                    time.sleep(0.3)
                    continue
                s.settimeout(60)
                try:
                    while True:
                        b = s.recv(65536)
                        if not b:
                            break
                        o = res[0] % 251
                        res[1] = res[1] and b == NB_PAT[o:o + len(b)]
                        res[0] += len(b)
                        if res[0] >= 256 << 10:
                            mid.set()
                except OSError:
                    pass
                s.close()
                if res[0]:
                    break
                time.sleep(0.3)                 # nothing listened yet: again
            mid.set()
        rt = threading.Thread(target=reader, daemon=True)
        rt.start()
        mid.wait(90)
        nb_ok += res[0] >= 256 << 10
        sh.run('kill %d' % pid)
        how, _ = sh.ended('netbench', pid, 60)
        killed += how.startswith(('killed', 'exited (-9)'))
        # tcpget in recv(): its request arrived, no answer comes
        n = len(held)
        pid = sh.start('tcpget 10.0.2.2 %d /' % p_hold)
        end = time.time() + 60
        while len(held) == n and time.time() < end:
            time.sleep(0.2)
        hold_ok += len(held) > n
        time.sleep(0.3)
        sh.run('kill %d' % pid)
        how, _ = sh.ended('tcpget', pid, 60)
        killed += how.startswith(('killed', 'exited (-9)'))
        # tcpget in connect(): SYN_SENT to the port that never answers
        pid = sh.start('tcpget 10.0.2.2 %d /' % p_black)
        end = time.time() + 30
        seen = False
        while not seen and time.time() < end:
            seen = any('10.0.2.2:%d  SYN_SENT' % p_black in r for r in netstat_rows(sh))
        syn_ok += seen
        sh.run('kill %d' % pid)
        how, _ = sh.ended('tcpget', pid, 60)
        killed += how.startswith(('killed', 'exited (-9)'))
        rt.join(120)
        streams.append(tuple(res))
    lines.append('INFO kill loop: %d rounds in %.0f s; netbench streams cut at %s KiB' %
                 (rounds, time.time() - t0, [s[0] >> 10 for s in streams]))
    print(lines[-1], flush=True)
    ok(nb_ok == rounds and hold_ok == rounds and syn_ok == rounds,
       'kill loop: each program was in the middle of its call (sending %d, in recv %d, in SYN_SENT %d of %d)'
       % (nb_ok, hold_ok, syn_ok, rounds))
    ok(killed == 3 * rounds, 'kill loop: all %d programs ended by the kill (%d)' % (3 * rounds, killed))
    ok(all(s[1] for s in streams), 'kill loop: every netbench stream arrived as sent, up to where it was cut',
       [s for s in streams if not s[1]])
    after = netstat_settled(sh)
    ok(after == base, 'kill loop: netstat is back to what it was (%d rows)' % len(base), (base, after))
    stop.set()
    for s in socks:
        s.close()


def part_net(img, out):
    P_SSH, P_SMB, P_HTTP, P_HTTPS, P_HOST, P_NTP = 16322, 16345, 16380, 16343, 16390, 16123
    P_NB, P_HOLD, P_BLACK = 16370, 16391, 16392    # netbench in the VM (port 7000); a quiet server; a port that never answers
    d = os.path.join(out, 'net')
    os.makedirs(d, exist_ok=True)
    hd = os.path.join(d, 'host')
    os.makedirs(hd, exist_ok=True)
    with open(os.path.join(hd, 'big.bin'), 'wb') as f:
        f.write(os.urandom(2000000))
    with open(os.path.join(hd, 'hello.txt'), 'w') as f:
        f.write('hello from the host\n')
    hp = subprocess.Popen([sys.executable, '-m', 'http.server', str(P_HOST), '--bind', '127.0.0.1'], cwd=hd,
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    np_ = subprocess.Popen([sys.executable, os.path.join(HERE, 'ntpserver.py'), str(P_NTP), '--forge'],
                           stdout=open(os.path.join(d, 'ntp.log'), 'w'), stderr=subprocess.STDOUT)
    nic = ('user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:%d-:22,hostfwd=tcp:127.0.0.1:%d-:445,'
           'hostfwd=tcp:127.0.0.1:%d-:80,hostfwd=tcp:127.0.0.1:%d-:443,hostfwd=tcp:127.0.0.1:%d-:7000'
           % (P_SSH, P_SMB, P_HTTP, P_HTTPS, P_NB))
    vm, t, simg = boot(img, out, 'net', 'Oliver:secret:admin:sharepass1,Bob:bobpw:standard:bobshare1',
                       'icmp=1\\nwebadmin=1\\n', nic=nic)
    try:
        sh = Shell(t, 'Oliver', 'secret')
        S = 'sshpass -p %s ssh ' + SSHO + ' -o PubkeyAuthentication=no -p %d %s@127.0.0.1 %s'

        # --- SSH
        got = host('timeout 20 ' + S % ('secret', P_SSH, 'Oliver', 'ver') + '; echo "rc=$?"', d)
        ok('rc=0' not in got, 'SSH is off by default: no answer', got[-200:])
        got = sh.run('services ssh on')
        lg = sh.log_wait('listening on port 22', 120)
        ok('listening on port 22' in lg, 'services ssh on: sshd listens', got)
        got = host('timeout 60 ' + S % ('secret', P_SSH, 'Oliver', 'ver'), d)
        ok('SmolOS' in got, 'SSH with a password runs a command', got[-300:])
        got = host('timeout 60 ' + S % ('wrong', P_SSH, 'Oliver', 'ver') + '; echo "rc=$?"', d)
        ok('SmolOS' not in got and 'rc=0' not in got, 'a wrong password is refused', got[-200:])
        got = host('rm -f idkey idkey.pub; ssh-keygen -q -t ed25519 -N "" -C test@host -f idkey; '
                   'timeout 60 ' + S % ('secret', P_SSH, 'Oliver', '"mkdir \\Users\\Oliver\\.ssh"') + '; '
                   'timeout 60 ' + S % ('secret', P_SSH, 'Oliver', '"write \\Users\\Oliver\\.ssh\\authorized_keys $(cat idkey.pub)"') + '; '
                   'timeout 60 ssh ' + SSHO + ' -o PasswordAuthentication=no -o IdentitiesOnly=yes -i idkey -p %d Oliver@127.0.0.1 "echo logged in with a key"' % P_SSH, d)
        ok('logged in with a key' in got, 'SSH with a key (authorized_keys in the home folder)', got[-300:])
        got = host('(sleep 3; printf "mkdir remote\\r"; sleep 2; printf "cd remote\\r"; sleep 2; printf "write hello.txt typed over ssh\\r"; '
                   'sleep 2; printf "dir\\r"; sleep 2; printf "exit\\r"; sleep 2) | timeout 90 sshpass -p secret ssh -tt ' + SSHO +
                   ' -o PubkeyAuthentication=no -p %d Oliver@127.0.0.1 2>&1 | tr -d "\\r" | tail -12' % P_SSH, d)
        ok('hello.txt' in got, 'an interactive SSH session (mkdir, cd, write, dir)', got[-400:])

        # --- SFTP and SCP
        K = '-o PasswordAuthentication=no -o IdentitiesOnly=yes -i idkey'
        host('head -c 3000000 /dev/urandom > big.bin; head -c 1 /dev/urandom > one.bin; : > empty.bin; mkdir -p tree/sub; '
             'echo a > tree/a.txt; head -c 70000 /dev/urandom > tree/sub/b.bin', d)
        got = host("printf 'mkdir /incoming\\nput big.bin /incoming/big.bin\\nput one.bin /incoming/one.bin\\nput empty.bin /incoming/empty.bin\\n"
                   "put -r tree /incoming/tree\\nls -l /incoming\\nget /incoming/big.bin big.back\\nget -r /incoming/tree tree.back\\n"
                   "rename /incoming/one.bin /incoming/renamed.bin\\n' > batch1; timeout 300 sftp " + SSHO + ' ' + K +
                   ' -P %d -b batch1 Oliver@127.0.0.1 > sftp1.txt 2>&1; echo "sftp rc=$?"; '
                   'cmp big.bin big.back && cmp tree/sub/b.bin tree.back/sub/b.bin && echo "sftp round trip OK"' % P_SSH, d, 400)
        ok('sftp rc=0' in got and 'sftp round trip OK' in got, 'SFTP: 3 MB and a folder tree up and back', got[-300:])
        got = host('for c in "get /system/users.cfg x1" "put one.bin /system/users.cfg" "get ../system/users.cfg x2" '
                   '"get C:/system/users.cfg x3"; do echo "$c" | timeout 60 sftp ' + SSHO + ' ' + K +
                   ' -P %d -b - Oliver@127.0.0.1 > r.txt 2>&1; echo "refused($c): rc=$?"; done; '
                   'ls x1 x2 x3 2>/dev/null | wc -l | sed "s/^/leaked files: /"' % P_SSH, d)
        ok('leaked files: 0' in got and got.count('rc=1') >= 4, 'SFTP refuses C:\\system (four ways)', got[-400:])
        scp = 'timeout 300 scp %s %s -P %d' % (SSHO, K, P_SSH)
        got = host(scp + ' big.bin Oliver@127.0.0.1:/incoming/scp.bin && ' +
                   scp + ' Oliver@127.0.0.1:/incoming/scp.bin scp.back && '
                   'cmp big.bin scp.back && echo "scp round trip OK"; ' +
                   scp + ' -O -r tree Oliver@127.0.0.1:/incoming/otree && ' +
                   scp + ' -O -r Oliver@127.0.0.1:/incoming/otree otree.back && '
                   'cmp tree/sub/b.bin otree.back/sub/b.bin && echo "scp -O round trip OK"', d, 700)
        ok('scp round trip OK' in got and 'scp -O round trip OK' in got, 'SCP (SFTP and the old protocol, -r)', got[-300:])

        # --- file sharing
        got = sh.run('services smb on')
        lg = sh.log_wait('sharing \\\\', 120)
        ok('sharing \\\\' in lg, 'services smb on: file sharing starts', got)
        got = host('head -c 400000 /dev/urandom > up.bin; timeout 120 smbclient //127.0.0.1/C -p %d -U Oliver%%sharepass1 '
                   '-c "put up.bin Users\\Oliver\\up.bin; get Users\\Oliver\\up.bin down.bin" 2>&1 | tail -2; '
                   'cmp up.bin down.bin && echo "smb round trip OK"' % P_SMB, d)
        ok('smb round trip OK' in got, 'SMB: 400 KB up and back', got[-300:])
        got = host('timeout 60 smbclient //127.0.0.1/C -p %d -U Oliver%%wrongpass1 -c ls 2>&1 | tail -1' % P_SMB, d)
        ok('LOGON_FAILURE' in got or 'failed' in got.lower(), 'SMB: a wrong sharing password is refused', got)
        got = host('timeout 60 smbclient //127.0.0.1/C -p %d -U Bob%%bobshare1 -c "put up.bin Users\\Oliver\\bob.bin" 2>&1 | tail -1; '
                   'timeout 60 smbclient //127.0.0.1/C -p %d -U Oliver%%sharepass1 -c "ls Users\\Oliver\\*" 2>&1 | grep -c bob.bin' % (P_SMB, P_SMB), d)
        # refused either way: Bob cannot even see Oliver's folder (path not found)
        ok(('ACCESS_DENIED' in got or 'NOT_FOUND' in got) and got.strip().endswith('0'), "SMB: Bob may not write into Oliver's folder", got)
        cp = os.path.join(d, 'fuzz_smbd.py')
        shutil.copy(os.path.join(HERE, 'fuzz_smbd.py'), cp)
        got = host('timeout 600 python3 fuzz_smbd.py 127.0.0.1 %d Oliver sharepass1 100 2>&1 | tail -4' % P_SMB, d, 700)
        ok('FAIL' not in got and 'Traceback' not in got, 'the SMB fuzzer (100 rounds) finds nothing', got[-300:])
        got = host('timeout 60 smbclient //127.0.0.1/C -p %d -U Oliver%%sharepass1 -c ls 2>&1 | tail -1' % P_SMB, d)
        ok('blocks' in got, 'file sharing still answers after the fuzzer', got)

        # --- the web server
        got = sh.run('services http on')
        time.sleep(2)
        got = host('curl -s -m 10 -o index.html -w "home %%{http_code}\\n" http://127.0.0.1:%d/; '
                   'curl -s -m 10 -o /dev/null -w "missing %%{http_code}\\n" http://127.0.0.1:%d/missing.html; '
                   'curl -s -m 10 -o /dev/null -w "escape %%{http_code}\\n" --path-as-is "http://127.0.0.1:%d/../system/users.cfg"'
                   % (P_HTTP, P_HTTP, P_HTTP), d)
        ok('home 200' in got and 'missing 404' in got and 'escape 200' not in got, 'HTTP: the home page, a 404, no way out of C:\\www', got)
        sh.run('services https on')
        lg = sh.log_wait('listening on port 443', 180)
        ok('listening on port 443' in lg, 'services https on: HTTPS listens')
        got = host('curl -sk -m 20 -o home.html -w "https home %%{http_code}\\n" https://127.0.0.1:%d/; '
                   'echo | timeout 10 openssl s_client -connect 127.0.0.1:%d -tls1_2 2>/dev/null | grep -E "Protocol|Cipher is"; '
                   'echo | timeout 10 openssl s_client -connect 127.0.0.1:%d -tls1_1 2>&1 | grep -cE "Cipher is \\(NONE\\)|no protocols"'
                   % (P_HTTPS, P_HTTPS, P_HTTPS), d)
        ok('https home 200' in got and 'TLSv1.2' in got, 'HTTPS: the home page over TLS 1.2', got)
        got = host('timeout 900 python3 %s/fuzz_httpsd.py 127.0.0.1 %d 30 > fuzz.txt 2>&1; tail -3 fuzz.txt' % (HERE, P_HTTPS), d, 1000)
        ok('all phases passed' in got, 'the HTTPS fuzzer finds nothing', got[-300:])
        got = host('curl -sk -m 20 -o /dev/null -w "after fuzz %%{http_code}\\n" https://127.0.0.1:%d/' % P_HTTPS, d)
        ok('after fuzz 200' in got, 'HTTPS still answers after the fuzzer', got)
        sh.run('services http off')
        sh.run('services https off')
        time.sleep(3)
        got = host('curl -s -m 5 -o /dev/null http://127.0.0.1:%d/; echo "http rc=$?"; '
                   'curl -sk -m 5 -o /dev/null https://127.0.0.1:%d/; echo "https rc=$?"' % (P_HTTP, P_HTTPS), d)
        ok('http rc=0' not in got and 'https rc=0' not in got, 'switched off: no answer on 80 and 443', got)

        # --- programs using the network
        pid = sh.start('tcpget 10.0.2.2 %d /hello.txt' % P_HOST)
        how, lg = sh.ended('tcpget', pid, 60)
        ok(any('hello from the host' in l for l in app_lines(lg, 'tcpget')), 'tcpget: a program reads a web page over TCP', app_lines(lg, 'tcpget')[-4:])
        pid = sh.start('fetch http://10.0.2.2:%d/big.bin \\Users\\Oliver\\big.bin' % P_HOST)
        how, lg = sh.ended('fetch', pid, 240)
        ok(how == 'exited (0)', 'fetch: 2 MB downloaded by a program', (how, app_lines(lg, 'fetch')[-3:]))
        got = host("echo 'get /Users/Oliver/big.bin fetched.bin' | timeout 120 sftp " + SSHO + ' ' + K +
                   ' -P %d -b - Oliver@127.0.0.1 > /dev/null 2>&1; cmp host/big.bin fetched.bin && echo "fetched file OK"' % P_SSH, d, 200)
        ok('fetched file OK' in got, 'the fetched file is whole (read back over SFTP)', got)

        # --- v5.6: kills in the middle of network calls leave no connection behind
        kill_loop(sh, 20, P_NB, P_HOLD, P_BLACK)

        # --- time sync (the time server answers falsely twice first)
        sh.run('services ntpserver 10.0.2.2:%d' % P_NTP)
        sh.run('services ntp on')
        lg = sh.log_wait('clock set from', 90, 200)
        ok('clock set from' in lg and not re.search(r'-> 203[12]-', lg), 'NTP: the clock is set from the real answer only',
           [l for l in lg.splitlines() if 'ntp' in l.lower() or 'clock' in l][-6:])

        sh.run('services ssh off')
        sh.run('services smb off')
        sh.run('services ntp off')
        got = sh.run('services')
        ok('ssh' in got.lower(), 'services lists the switches', got[-400:])
        # v5.6 Phase 4: with 2+ cores the network ran on core 1 only
        smp = int(os.environ.get('SMOLOS_SMP', '1') or 1)
        got = sh.run('cpu')
        if smp >= 2:
            m = re.search(r'network: on core 1; (\d+) moves through its gates; network code off its core: (\d+)', got)
            ok('[net] the network runs on core 1' in vm.serial() and m and m.group(2) == '0',
               '%d cores: the network ran on core 1 only (%s moves through its gates)' % (smp, m.group(1) if m else '?'), got)
        else:
            ok('network: on core 0' in got, '1 core: the network on core 0 (as v5.5)', got)
        no_kernel_trouble(sh, vm, 'net')
        sh.signout()
    finally:
        vm.stop()
        hp.kill()
        np_.kill()


# ----------------------------------------------------------------------
# boot: the compressed kernel (v5.6, scripts/lz4k.py)
# ----------------------------------------------------------------------
KERNEL_BYTE = 34816                         # LBA 68: where stage2 finds the kernel


def part_boot(img, out):
    import struct, zlib
    sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'scripts'))
    import lz4k
    raw_path = os.path.join(os.path.dirname(img), 'kernel.raw')
    with open(img, 'rb') as f:
        f.seek(KERNEL_BYTE)
        head = f.read(40)
        size = struct.unpack_from('<I', head, 20)[0]
        f.seek(KERNEL_BYTE)
        packed = f.read(size)
    ok(head[:8] == b'SMOLKERN' and struct.unpack_from('<I', head, 8)[0] == 2, 'the image carries a compressed kernel (version 2)')
    raw = lz4k.unpack(packed)
    ok(os.path.exists(raw_path) and open(raw_path, 'rb').read() == raw, 'it unpacks to kernel.raw of the build')

    def fixcrc(k):
        k = bytearray(k)
        struct.pack_into('<I', k, 32, 0)
        struct.pack_into('<I', k, 32, zlib.crc32(bytes(k)) & 0xFFFFFFFF)
        return bytes(k)

    def boot_with(name, kernel, want, timeout=120):
        bimg = os.path.join(out, name + '.img')
        shutil.copy(img, bimg)
        with open(bimg, 'r+b') as f:
            f.seek(KERNEL_BYTE)
            f.write(kernel)
        vm = VM(bimg, os.path.join(out, name), nic=False)
        vm.start()
        try:
            end = time.time() + timeout
            while time.time() < end and want not in vm.serial():
                time.sleep(0.5)
            time.sleep(1)
            return vm.serial()
        finally:
            vm.stop()
            if want == 'stage2 panic':
                # a panic we asked for: kept apart from the logs the test
                # runner checks for kernel faults
                os.replace(vm.serial_path, os.path.join(out, name, 'expected-stage2-panic.log'))

    # a plain (version-1) kernel: v5.5's, the one a disk updated from v5.5
    # may hold next to the new stage2 (the build's own kernel has outgrown
    # the plain load window, 575 KiB: that is why v5.6 packs it)
    lines.append('INFO the build\'s plain kernel: %d KiB (a plain kernel may have at most 575 KiB)' % (len(raw) // 1024))
    print(lines[-1], flush=True)
    old = os.path.join(os.path.dirname(HERE), 'versions', 'server-v5.5', 'smolos-server-v5.5.img')
    with open(old, 'rb') as f:
        f.seek(KERNEL_BYTE)
        oh = f.read(40)
        f.seek(KERNEL_BYTE)
        plain = f.read(struct.unpack_from('<I', oh, 20)[0])
    ok(oh[:8] == b'SMOLKERN' and struct.unpack_from('<I', oh, 8)[0] == 1, "v5.5's kernel is a plain one (version 1)")
    sl = boot_with('plain', plain, 'SmolOS Server v', 180)
    ok('booting (build' in sl, "the new stage2 still starts a plain (version-1) kernel (v5.5's)", sl[-300:])
    bad = bytearray(packed)
    bad[len(bad) // 2] ^= 0x5A                  # inside the LZ4 block, CRC made to match
    sl = boot_with('badblock', fixcrc(bad), 'stage2 panic', 60)
    ok('the compressed kernel does not unpack' in sl and 'booting' not in sl,
       'a damaged compressed kernel (its CRC right) is refused before it runs', sl[-300:])
    big = bytearray(packed)
    struct.pack_into('<I', big, 36, 64 << 20)   # a plain size far past the start of BSS
    sl = boot_with('toobig', fixcrc(big), 'stage2 panic', 60)
    ok('the compressed kernel does not unpack' in sl and 'booting' not in sl,
       'a compressed kernel claiming a 64 MiB image is refused', sl[-300:])
    bad = bytearray(packed)
    bad[len(bad) // 3] ^= 0x01                  # CRC left as it was
    sl = boot_with('badcrc', bytes(bad), 'stage2 panic', 60)
    ok('checksum mismatch' in sl and 'booting' not in sl, 'a damaged kernel file (CRC wrong) is refused', sl[-300:])
    boot_badprog(img, out)
    boot_mixedpack(img, out)


def boot_badprog(img, out):
    """the app pack's programs are stored LZ4-compressed (after v5.6): two
    damaged in a copy of the image, with every CRC-32 over the stored bytes
    made to match (as a pack made by hand could be): hello_c's block one
    byte short, the CRC-32 of primes' unpacked bytes changed. Both are left
    out, the others run"""
    import struct, zlib
    pimg = os.path.join(out, 'badprog.img')
    shutil.copy(img, pimg)
    fatput(pimg, '--users', 'Oliver:secret:admin', 'system/services.cfg:"icmp=1\\nwebadmin=1\\n"')
    with open(pimg, 'r+b') as f:
        at, ln = struct.unpack_from('<II', f.read(512), 438)
        f.seek(at)
        pak = bytearray(f.read(ln))
        count = struct.unpack_from('<I', pak, 8)[0]
        hit = []
        for i in range(count):
            e = 24 + 48 * i
            name = bytes(pak[e:e + 32]).rstrip(b'\0').decode()
            off, size, _, pad = struct.unpack_from('<IIII', pak, e + 32)
            if name not in ('hello_c', 'primes') or not pad:
                continue
            if name == 'hello_c':
                size -= 1
                struct.pack_into('<I', pak, e + 36, size)
            else:
                pak[off + 1] ^= 0x5A
            struct.pack_into('<I', pak, e + 40, zlib.crc32(bytes(pak[off:off + size])) & 0xFFFFFFFF)
            hit.append(name)
        struct.pack_into('<I', pak, 16, zlib.crc32(bytes(pak[24:])) & 0xFFFFFFFF)
        f.seek(at)
        f.write(pak)
    ok(sorted(hit) == ['hello_c', 'primes'], 'hello_c and primes are stored compressed (damaged for the test)', hit)
    sock = os.path.join(tempfile.mkdtemp(prefix='st'), 'ttyS0.sock')
    vm = VM(pimg, os.path.join(out, 'badprog'), serial_sock=sock)
    vm.start()
    t = Tty(sock)
    try:
        vm.wait_serial(READY, 180)
        sl = vm.serial()
        paks = [l for l in sl.splitlines() if l.startswith('[pak]')]
        ok("[pak] 'hello_c' is corrupt" in sl and "[pak] 'primes' is corrupt" in sl and 'pack at offset' not in sl
           and any(l.startswith('[pak] shared code: %d programs' % (count - 2)) for l in paks),
           'two programs that do not unpack as the pack says are left out; the other %d are shared' % (count - 2), paks)
        sh = Shell(t, 'Oliver', 'secret')
        got = sh.run('run hello_c')
        ok('unknown app' in got, 'a program left out does not start', got)
        pid = sh.start('cat C:\\VERSION.TXT')
        how, _ = sh.ended('cat', pid)
        ok(how == 'exited (0)', 'the other programs run (the web admin, cat: %s)' % how)
        got = sh.run('mem verify')
        ok('every program as in the app pack' in got, 'mem verify: the programs that run are as in the pack', got)
        sh.signout()
    finally:
        vm.stop()
    os.remove(pimg)


def mixed_pack(pak):
    """the app pack again with every other compressed program stored as it
    is (pad 0), laid out as tools/mkpak.py does; (the pack, how many are
    stored as they are)"""
    import struct, zlib
    sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'scripts'))
    import lz4k
    count = struct.unpack_from('<I', pak, 8)[0]
    items = []
    for i in range(count):
        e = 24 + 48 * i
        off, size, _, pad = struct.unpack_from('<IIII', pak, e + 32)
        blob = pak[off:off + size]
        if pad and i % 2:
            blob, pad = lz4k.decompress(blob[4:]), 0
        items.append((pak[e:e + 32], blob, pad))
    start = (24 + 48 * count + 15) & ~15
    ents = blobs = b''
    for name, blob, pad in items:
        ents += name + struct.pack('<IIII', start + len(blobs), len(blob), zlib.crc32(blob) & 0xFFFFFFFF, pad)
        blobs += blob + b'\0' * ((-len(blob)) & 15)
    body = ents.ljust(start - 24, b'\0') + blobs
    return (b'SMOLPAK1' + struct.pack('<IIII', count, 24 + len(body), zlib.crc32(body) & 0xFFFFFFFF, 0) + body,
            sum(1 for _, _, pad in items if not pad))


def boot_mixedpack(img, out):
    """a pack with programs stored both ways: every other one as it is, as
    mkpak.py stores a program that would not get smaller (and as packs
    before the compression were); both kinds are found, shared and run"""
    import struct
    mimg = os.path.join(out, 'mixedpack.img')
    shutil.copy(img, mimg)
    fatput(mimg, '--users', 'Oliver:secret:admin', 'system/services.cfg:"icmp=1\\nwebadmin=1\\n"')
    with open(mimg, 'r+b') as f:
        at, ln = struct.unpack_from('<II', f.read(512), 438)
        f.seek(at)
        pak, plain = mixed_pack(f.read(ln))
        count = struct.unpack_from('<I', pak, 8)[0]
        f.seek(at)
        f.write(pak)
        f.seek(442)
        f.write(struct.pack('<I', len(pak)))
    ok(0 < plain < count and len(pak) <= (6144 - 2048) * 512,
       'a pack with %d of its %d programs stored as they are (%d bytes)' % (plain, count, len(pak)))
    sock = os.path.join(tempfile.mkdtemp(prefix='st'), 'ttyS0.sock')
    vm = VM(mimg, os.path.join(out, 'mixedpack'), serial_sock=sock)
    vm.start()
    t = Tty(sock)
    try:
        vm.wait_serial(READY, 180)
        sl = vm.serial()
        paks = [l for l in sl.splitlines() if l.startswith('[pak]')]
        ok(any(l.startswith('[pak] shared code: %d programs on page boundaries' % count)
               and ', %d of them unpacked from' % (count - plain) in l for l in paks) and 'corrupt' not in sl,
           'every program is shared, %d of them unpacked and %d copied as they are' % (count - plain, plain), paks)
        sh = Shell(t, 'Oliver', 'secret')
        sh.run('cd \\')
        for prog in ('hello_c mixed', 'cat VERSION.TXT', 'primes 1000', 'wc VERSION.TXT'):
            pid = sh.start(prog)
            how, _ = sh.ended(prog.split()[0], pid)
            ok(how == 'exited (0)', 'from the mixed pack: %s (%s)' % (prog, how))
        got = sh.run('mem verify')
        ok('every program as in the app pack' in got, 'mem verify: both kinds are as in the pack', got)
        sh.signout()
    finally:
        vm.stop()
    os.remove(mimg)


# ----------------------------------------------------------------------
# smp: the cores start (v5.6 Phase 1): 1, 2, 4, 8 and 12 of them
# ----------------------------------------------------------------------
def qemu_cpu_s(vm):
    """CPU seconds the VM's QEMU process has used so far"""
    f = open('/proc/%d/stat' % vm.proc.pid).read().rsplit(')', 1)[1].split()
    return (int(f[11]) + int(f[12])) / os.sysconf('SC_CLK_TCK')


def part_smp(img, out):
    for n in (1, 2, 4, 8, 12):
        run = min(n, 8)
        vm, t, simg = boot(img, out, 'smp%d' % n, 'Oliver:secret:admin', 'icmp=1\\nwebadmin=1\\n', smp=n)
        try:
            sl = vm.serial()
            if n == 1:
                ok('[smp] one core' in sl and 'started (APIC' not in sl, '1 core: nothing else starts (as v5.5)',
                   [l for l in sl.splitlines() if '[smp]' in l])
            else:
                ok('[smp] %d cores running' % run in sl and sl.count('started (APIC id') == run - 1,
                   '%d cores: the other %d start' % (n, run - 1), [l for l in sl.splitlines() if '[smp]' in l])
            if n > 8:
                ok('(at most 8 are used)' in sl, '12 cores: only 8 are used, the log says so')
            sh = Shell(t, 'Oliver', 'secret')
            # v5.6 Phase 3: the password hash (this sign-in) ran on another core
            hc = re.findall(r'\[users\] password hashes run on core (\d+)', sh.log(200))
            ok(hc and (int(hc[0]) >= 1 if run > 1 else hc[0] == '0'),
               '%d cores: the password hash ran on core %s' % (run, hc[0] if hc else '?'), hc)
            got = sh.run('cpu')
            ok('%d core%s in this machine, %d running' % (n, '' if n == 1 else 's', run) in got, 'cpu: %d in the machine, %d running' % (n, run), got)
            got = sh.run('cpu ping', 90)
            ok(got.count('woke up and answered') == run - 1 and 'NO ANSWER' not in got,
               'cpu ping: every other core answers (%d)' % (run - 1) if run > 1 else 'cpu ping with one core', got)
            if run > 1:
                got = sh.run('cpu ping', 90)
                ok(got.count('woke up and answered') == run - 1, 'cpu ping again', got)
            # v5.6 Phase 2: the scheduler across the cores (moves, sleep,
            # block and wake from core 0, a spinning task ended from core
            # 0, the log from every core)
            got = sh.run('cpu selftest', 300)
            ok('selftest passed' in got and 'WRONG' not in got, '%d cores: cpu selftest' % run, got)
            m = re.search(r'(\d+) moves by \d+ tasks between \d+ cores? in (\d+) ms', got)
            if m:
                lines.append('INFO %d cores: %s moves in %s ms' % (run, m.group(1), m.group(2)))
                print(lines[-1], flush=True)
            # v5.6 Phase 6: a program's page moved 1000 times while it reads
            # it on another core (the TLB shootdown): never the old frame
            m = re.search(r'a page moved (\d+) times while a program read it([^\n]*)', got)
            ok(m and m.group(1) == '1000' and m.group(2).endswith(': ok') and (run == 1 or ' on core ' in m.group(2)),
               '%d cores: a page moved 1000 times under a program%s, it never read the old frame' % (run, ' on another core' if run > 1 else ''),
               m.group(0) if m else got)
            if m:
                lines.append('INFO %d cores: %s' % (run, m.group(0).strip()))
                print(lines[-1], flush=True)
            # (signed in on the serial console, the log stays in memory: `log`)
            logged = [l for l in sh.log(200).splitlines() if 'selftest: mover' in l]
            ok(len(logged) == 18 and all(re.search(r'^\[smp\] selftest: mover \d, round \d000, on core \d$', l.strip('\r ')) for l in logged),
               'the log from every core: 18 whole lines', logged[:20])
            ok(sh.run('cpu selftest', 300).count('selftest passed') == 1, '%d cores: cpu selftest again' % run)
            got = sh.run('cpu')
            # v5.6 Phase 4: the network's own core
            if run > 1:
                ok('[net] the network runs on core 1' in vm.serial() and 'network: on core 1' in got
                   and re.search(r'network code off its core: 0\b', got) is not None,
                   '%d cores: the network runs on core 1, nothing of it elsewhere' % run, [l for l in got.splitlines() if 'network' in l])
                # the I/O APIC: the card's interrupts to core 1, the timer's to core 0
                sl = vm.serial()
                nic = re.search(r'\[ioapic\] IRQ (\d+) -> pin \d+ \((?:edge|level), active \w+\) to core 1: the network card', sl)
                irqs = re.search(r'interrupts \(I/O APIC\): (.*)', got)
                c1 = re.search(r'core 1((?: \d+:\d+)*)', irqs.group(1)) if irqs else None
                c0 = re.search(r'core 0((?: \d+:\d+)*)', irqs.group(1)) if irqs else None
                nic_on_1 = nic and c1 and re.search(r' %s:[1-9]' % nic.group(1), c1.group(1))
                pit_on_0 = c0 and re.search(r' 0:[1-9]', c0.group(1))
                ok('the devices\' interrupts go through it now' in sl and nic and nic_on_1 and pit_on_0,
                   '%d cores: the I/O APIC sends the network card\'s interrupts (IRQ %s) to core 1, the timer\'s to core 0'
                   % (run, nic.group(1) if nic else '?'), ([l for l in sl.splitlines() if '[ioapic]' in l], irqs.group(0) if irqs else got))
            else:
                ok('[net] the network runs' not in vm.serial() and 'network: on core 0' in got, '1 core: the network on core 0', got)
                ok('[ioapic]' not in vm.serial() and 'interrupts: the 8259 PIC' in got, '1 core: the 8259 PIC, as v5.5', got)
            # v5.6 Phase 5: modes and roles (the plan's table), the web admin's home
            cfg = dict(l.strip().split('=', 1) for l in sh.run('cpu config').splitlines() if '=' in l)
            want_web = {1: 0, 2: 1, 3: 1}.get(run, 2)
            modes = [cfg.get('core%d_mode' % k) for k in range(run)]
            ok(cfg.get('running') == str(run) and cfg.get('usable') == str(run) and cfg.get('reserved') == '0'
               and modes[0] == 'kernel' and (run < 2 or (modes[1] == 'kernel' and cfg.get('net_core') == '1'))
               and all(m == 'shared' for m in modes[2:]) and cfg.get('role_webadmind') == str(want_web),
               '%d cores: cpu config: core 0 kernel%s, the web admin\'s home core %d' % (run, ', core 1 the network, the rest shared' if run > 1 else '', want_web),
               {k: v for k, v in cfg.items() if k.startswith(('running', 'usable', 'reserved', 'net_core', 'core', 'role_'))})
            homes = dict((m.group(2), int(m.group(3))) for m in re.finditer(r'^\s*(\d+)\s+(\S+)\s+(\d+)\s*$', sh.run('cpu programs'), re.M))
            ok(homes.get('webadmind') == want_web, '%d cores: webadmind runs from core %d (its role)' % (run, want_web), homes)
            per = re.findall(r'core (\d+)\s+APIC id \d+.*busy (\d+)\.\d% since the start, (\d+) switches', got)
            ok(len(per) == run and all(int(sw) > 0 for _, _, sw in per),
               'cpu: every core counts its switches and busy time (%s)' % ', '.join('core %s %s%%' % (c, b) for c, b, _ in per), got)
            # v5.6 Phase 3: programs run on the other cores; their system
            # calls and faults are dealt with on core 0
            sh.run('cd \\')
            pid = sh.start('primes 50000000')     # (long enough to be seen at work: 2-5 s)
            on, got = [], ''
            # (its first moments are system calls on core 0, clearing its
            # memory: look a few times; with one core, that core runs the
            # shell while `cpu` answers)
            # (Phase 7: its first seconds are mostly page faults, dealt with on
            # core 0: look for up to about 12 s)
            for _ in range(30 if run > 1 else 1):
                time.sleep(0.4)
                got = sh.run('cpu')
                on = re.findall(r'core (\d+)\s+APIC id \d+.*now: p:primes', got)
                if on:
                    break
            if run > 1:
                ok(pid and on and int(on[0]) >= 1 and (run < 3 or on[0] != '1'),
                   '%d cores: a program runs on a core other than 0%s (core %s)' % (run, ' and 1' if run >= 3 else '', on[0] if on else '?'), got)
            how, log = sh.ended('primes', pid, 300)
            solo = [int(x) for x in re.findall(r'primes up to 50000000 in (\d+) ms', log)]
            ok(how == 'exited (0)' and solo, '%d cores: primes 50000000 alone ends (%s ms)' % (run, solo[-1] if solo else '?'), how)
            # several at once, each on its own core (seen in `cpu` while they run).
            # Phase 4: from 3 cores on, core 1 is the network's and takes no programs
            prog_cores = run - 1 if run <= 2 else run - 2
            k = min(max(prog_cores, 1), 3)
            pids = [sh.start('primes 50000000') for _ in range(k)]
            t0 = time.time()
            seen = set()
            # (Phase 7: while they touch their memory for the first time they
            # wait for core 0, which answers `cpu` meanwhile: look until each
            # was seen, at most about 15 s)
            for i in range(24 if run > 1 else 4):
                time.sleep(0.6)
                seen |= set(int(x) for x in re.findall(r'core (\d+)\s+APIC id \d+.*now: p:primes', sh.run('cpu')))
                if run > 1 and len(seen) >= k and i >= 3:
                    break
            hows = [sh.ended('primes', p, 900)[0] for p in pids]
            wall = time.time() - t0
            log = sh.log(200)
            at = log.find("spawned 'primes' pid=%d " % pids[0]) if pids[0] else -1
            ms = [int(x) for x in re.findall(r'primes up to 50000000 in (\d+) ms', log[at:])] if at >= 0 else []
            lines.append('INFO %d cores: primes 50M alone %s ms; %d x primes 50M at once: %s ms each, %.1f s in all; seen on cores %s'
                         % (run, solo[-1] if solo else '?', k, ms, wall, sorted(seen)))
            print(lines[-1], flush=True)
            ok(all(pids) and all(h == 'exited (0)' for h in hows) and len(ms) == k,
               '%d cores: %d programs at once, each ends with its answer' % (run, k), (hows, ms))
            if run > 1:
                ok(len(seen) >= k and 0 not in seen and (run < 3 or 1 not in seen),
                   '%d cores: the %d programs ran on %d different cores, none on core 0%s (%s)'
                   % (run, k, len(seen), ' or the network\'s core 1' if run >= 3 else '', sorted(seen)), sorted(seen))
            if run >= 4:
                # more programs than cores: a core that runs dry takes over
                # one waiting for a busy core (work stealing)
                before = sum(int(x) for x in re.findall(r'took over (\d+)', sh.run('cpu')))
                m = min(2 * prog_cores + 1, 9)    # (the log shows 200 lines: about 16 a program)
                pids = [sh.start('primes 20000000') for _ in range(m)]
                hows = [sh.ended('primes', p, 900)[0] for p in pids]
                after = sum(int(x) for x in re.findall(r'took over (\d+)', sh.run('cpu')))
                log = sh.log(200)
                at = log.find("spawned 'primes' pid=%d " % pids[0]) if pids[0] else -1
                right = len(re.findall(r'1270607 primes up to 20000000', log[at:])) if at >= 0 else 0
                ok(all(pids) and all(h == 'exited (0)' for h in hows) and right >= m and after > before,
                   '%d cores: %d programs on %d cores all end right; idle cores took over %d waiting ones'
                   % (run, m, prog_cores, after - before), (hows, right, before, after))
            if run >= 4:
                # v5.6 Phase 5: a pin applies at once, and a pinned program is not borrowed
                cfg = dict(l.strip().split('=', 1) for l in sh.run('cpu config').splitlines() if '=' in l)
                k = int(cfg.get('role_webadmind', '2'))           # a shared core other than the programs' core
                pid = sh.start('primes 50000000')
                time.sleep(0.5)
                got = sh.run('cpu pin primes %d' % k)
                seen, stayed = [], True
                for _ in range(12):
                    time.sleep(0.4)
                    seen += re.findall(r'core (\d+)\s+APIC id \d+.*now: p:primes', sh.run('cpu'))
                on_k = [c for c in seen if c == str(k)]
                after = seen[seen.index(str(k)):] if on_k else []
                ok('saved' in got and on_k and all(c == str(k) for c in after),
                   '%d cores: cpu pin primes %d: it moves there at once and stays (seen on %s)' % (run, k, seen), (got, seen))
                ok('saved' in sh.run('cpu pin primes off'), 'cpu pin primes off')
                sh.run('kill %d' % pid)
                sh.ended('primes', pid, 60)
                bad = [sh.run(c) for c in ('cpu pin primes 0', 'cpu pin primes 1', 'cpu set reserve=1 cores=abc')]
                ok(all('Nothing was changed' in b for b in bad), '%d cores: pins to core 0 or the network\'s core, and a bad value, change nothing' % run, bad)
                ok('pin.' not in sh.run('type C:\\system\\cpu.cfg') and 'reserve' not in sh.run('type C:\\system\\cpu.cfg'),
                   'cpu.cfg keeps no pin and no reserve after that')
            pid = sh.start('crashme null')
            how, log = sh.ended('crashme', pid, 60)
            where = re.findall(r'\[exception\] vec=14 \(Page fault\) err=0x\w+ on core (\d+)', log)
            ok(how == 'terminated: Page fault' and where and (int(where[-1]) >= 1 if run > 1 else where[-1] == '0'),
               '%d cores: a program that crashes on %s is ended, the system goes on' % (run, 'another core' if run > 1 else 'core 0'), (how, where))
            pid = sh.start('crashme loop')
            spun = []
            for _ in range(8 if run > 1 else 1):        # (it shares its core with the network's task at 2 cores)
                time.sleep(0.5)
                got = sh.run('cpu')
                spun = re.findall(r'core (\d+)\s+APIC id \d+.*now: p:crashme', got)
                if spun:
                    break
            got = sh.run('kill %d' % pid)
            how, _ = sh.ended('crashme', pid, 60)
            reaped = "reaped 'crashme' pid=%d" % pid in sh.log_wait("reaped 'crashme' pid=%d" % pid, 30)
            gone = 'p:crashme' not in sh.run('cpu')
            ok('ending it' in got and how.startswith(('killed', 'exited (-9)')) and reaped and gone
               and (run == 1 or (spun and int(spun[0]) >= 1)),
               '%d cores: a program spinning on core %s is killed from core 0, reaped, and no core runs it'
               % (run, spun[0] if spun else '?'), (got, how, reaped, gone))
            # the sleeping cores cost the host little: QEMU's CPU time while idle
            time.sleep(5)
            a = qemu_cpu_s(vm)
            time.sleep(20)
            used = (qemu_cpu_s(vm) - a) / 20 * 100
            lines.append('INFO %d cores: the idle VM used %.0f%% of a host core' % (n, used))
            print(lines[-1], flush=True)
            ok(used < 60, '%d cores idle: the VM uses %.0f%% of a host core (sleeping cores cost little)' % (n, used),
               '' if used < 60 else sh.run('cpu'))     # (what the cores do then)
            no_kernel_trouble(sh, vm, '%d cores' % n)
            if n == 4:
                # the 1-core switch, and back
                got = sh.run('cpu cores 1')
                ok('saved' in got, 'cpu cores 1 (from the next start)', got)
                sh.signout()
                vm.stop()
                vm, t, _ = boot(img, out, 'smp4', '', '', smp=4, fresh=False)
                sl = vm.serial()
                ok('cpu.cfg: cores=1' in sl and 'started (APIC' not in sl, 'after a restart with cores=1: one core runs', [l for l in sl.splitlines() if '[smp]' in l])
                sh = Shell(t, 'Oliver', 'secret')
                ok('4 cores in this machine, 1 running' in sh.run('cpu'), 'cpu shows 1 of 4 running')
                ok('saved' in sh.run('cpu cores all'), 'cpu cores all')
                sh.signout()
                vm.stop()
                vm, t, _ = boot(img, out, 'smp4', '', '', smp=4, fresh=False)
                ok('[smp] 4 cores running' in vm.serial(), 'after a restart with cores=all: 4 cores again')
                sh = Shell(t, 'Oliver', 'secret')
                got = sh.run('cpu cores 9')
                ok('Nothing was changed' in got and '1 to 8, or all' in got, 'cpu cores 9 is refused (1 to 8, or all)', got)
                # v5.6 Phase 4: net=0 keeps the network on core 0 (and the cores setting stays)
                ok('saved' in sh.run('cpu net off'), 'cpu net off (from the next start)')
                sh.signout()
                vm.stop()
                vm, t, _ = boot(img, out, 'smp4', '', '', smp=4, fresh=False)
                sl = vm.serial()
                sh = Shell(t, 'Oliver', 'secret')
                got = sh.run('cpu')
                ok('[smp] 4 cores running' in sl and 'cpu.cfg: net=0, the network stays on core 0' in sl and 'network: on core 0' in got,
                   'after a restart with net=0: 4 cores, the network on core 0', [l for l in (sl + got).splitlines() if 'net' in l][:6])
                ok('saved' in sh.run('cpu net on'), 'cpu net on')
                # ioapic=off: the 8259 PIC again; the network still on core 1
                ok('saved' in sh.run('cpu ioapic off'), 'cpu ioapic off (from the next start)')
                sh.signout()
                vm.stop()
                vm, t, _ = boot(img, out, 'smp4', '', '', smp=4, fresh=False)
                sl = vm.serial()
                sh = Shell(t, 'Oliver', 'secret')
                got = sh.run('cpu')
                ok('ioapic=off, the devices\' interrupts stay on the 8259 PIC' in sl and 'the network runs on core 1' in sl
                   and 'interrupts: the 8259 PIC' in got and re.search(r'network code off its core: 0\b', got) is not None,
                   'after a restart with ioapic=off: the 8259 PIC, the network on core 1', [l for l in (sl + got).splitlines() if 'ioapic' in l or 'network' in l or 'interrupts' in l][:6])
                ok('saved' in sh.run('cpu ioapic on'), 'cpu ioapic on')
                # v5.6 Phase 5: a core kept free for virtual machines
                ok('saved' in sh.run('cpu reserve 1'), 'cpu reserve 1 (from the next start)')
                sh.signout()
                vm.stop()
                vm, t, _ = boot(img, out, 'smp4', '', '', smp=4, fresh=False)
                sh = Shell(t, 'Oliver', 'secret')
                cfg = dict(l.strip().split('=', 1) for l in sh.run('cpu config').splitlines() if '=' in l)
                ok(cfg.get('usable') == '3' and cfg.get('reserved') == '1' and cfg.get('core3_mode') == 'reserved' and cfg.get('role_programs') == '2',
                   'after a restart with reserve=1: core 3 kept free, programs on core 2', cfg)
                pids = [sh.start('primes 50000000') for _ in range(2)]
                seen = set()
                # (v5.6 Phase 6: a new program first spends a while on core 0
                # getting its pages; sample until it is seen computing, 20 s at most)
                for i in range(40):
                    time.sleep(0.5)
                    seen |= set(re.findall(r'core (\d+)\s+APIC id \d+.*now: p:primes', sh.run('cpu')))
                    if seen and i >= 5:
                        break
                for p in pids:
                    sh.ended('primes', p, 300)
                ok(seen and '3' not in seen and '0' not in seen and '1' not in seen, 'the core kept free runs no programs (seen on %s)' % sorted(seen), sorted(seen))
                ok('saved' in sh.run('cpu reserve 0'), 'cpu reserve 0')
            sh.signout()
        finally:
            vm.stop()


# ----------------------------------------------------------------------
# mem: memory (v5.6 Phase 6; written before Phase 6 changes anything, so
# it records how things are now: the later steps tighten its checks)
# ----------------------------------------------------------------------
MEM_SIZES = (64, 96, 128, 1024)
MEM_SERVICES = (('web admin', 'listening on port 5000'), ('web admin HTTPS', 'listening on port 5001'),
                ('SSH', 'listening on port 22'), ('file sharing', 'sharing \\\\'), ('HTTPS hosting', 'listening on port 443'))


def info(text):
    lines.append('INFO ' + text)
    print(lines[-1], flush=True)


def mem_boot(img, out, mem):
    """a copy of the image with the four network programs on (web admin,
    SSH, file sharing, HTTPS hosting), at `mem` MiB of RAM; (vm, tty,
    seconds until every service listened, or 240 s went by)"""
    name = 'mem%d' % mem
    simg = os.path.join(out, name + '.img')
    shutil.copy(img, simg)
    # (big.bin: 2 MiB for the disk cache's check, mem_cache)
    big = os.path.join(out, 'big.bin')
    if not os.path.exists(big):
        with open(big, 'wb') as f:
            f.write(os.urandom(2 << 20))
    fatput(simg, '--users', 'Oliver:secret:admin:sharepass1', 'system/services.cfg:"icmp=1\\nwebadmin=1\\nssh=1\\nsmb=1\\nhttps=1\\n"',
           'big.bin=' + big)
    sock = os.path.join(tempfile.mkdtemp(prefix='st'), 'ttyS0.sock')
    port = 16680
    vm = VM(simg, os.path.join(out, name), serial_sock=sock, mem=mem,
            nic_spec='user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:%d-:5000' % port)
    t0 = time.time()
    vm.start()
    t = Tty(sock)
    # HTTPS starts once the random generator has had enough input: network
    # traffic (as tools/bench_srv.py does)
    end = time.time() + 240
    while time.time() < end and not all(n in vm.serial() for _, n in MEM_SERVICES):
        try:
            urllib.request.urlopen('http://127.0.0.1:%d/webapi/state' % port, timeout=2).read()
        except Exception:
            pass
        time.sleep(0.5)
    return vm, t, time.time() - t0


def memtest(sh, args, timeout=300):
    """run memtest with these arguments; (how it ended, what it printed, the log)"""
    pid = sh.start('memtest ' + args)
    how, got = sh.ended('memtest', pid, timeout)
    at = got.find("spawned 'memtest' pid=%d " % pid)
    return how, app_lines(got[at:] if at >= 0 else '', 'memtest'), got


def mem_modes(sh, res):
    """memtest's modes as they behave now (Phase 6 step 0)"""
    sh.run('cd \\')
    how, said, _ = memtest(sh, 'hog 32 5')
    ok(how == 'exited (0)' and any('every page right' in l for l in said), 'memtest hog 32: 32 MiB filled and checked for 5 s', (how, said[-3:]))
    how, said, _ = memtest(sh, 'touch 16')
    ok(how == 'exited (0)' and any('every page right' in l for l in said), 'memtest touch 16: a word in every page, all read back', (how, said[-2:]))
    if said:
        info(said[-1])
    how, said, _ = memtest(sh, 'stack')
    m = re.search(r'stack: (\d+) KiB of the stack used, every frame right', ' '.join(said))
    ok(how == 'exited (0)' and m and int(m.group(1)) >= 240, 'memtest stack: %s KiB of the 256 KiB stack used and checked' % (m.group(1) if m else '?'), (how, said))
    how, said, _ = memtest(sh, 'bss')
    ok(how == 'exited (0)' and any('all zero at the start, the pattern came back right' in l for l in said), 'memtest bss: 1 MiB of .bss zero, then filled', (how, said))
    how, said, got = memtest(sh, 'pastbrk', 60)
    err = re.findall(r'\[exception\] vec=14 \(Page fault\) err=(0x\w+)', got)
    ok(how == 'terminated: Page fault' and err and err[-1] == '0x6', 'memtest pastbrk: a write past the heap ends the program (err=%s)' % (err[-1] if err else '?'), (how, said))
    how, said, _ = memtest(sh, 'pagebench')
    ok(how == 'exited (0)' and any('us a page in all' in l for l in said), 'memtest pagebench (1024 pages) ends', (how, said))
    for l in said:
        if 'in all' in l:
            info(l)
            res['pagebench'] = l
    how, said, got = memtest(sh, 'writetext', 60)
    err = re.findall(r'\[exception\] vec=14 \(Page fault\) err=(0x\w+)', got)
    # v5.6 Phase 6: code is the app pack's pages, read-only
    ok(how == 'terminated: Page fault' and err and err[-1] == '0x7', 'memtest writetext: a write into its own code ends it (err=%s)' % (err[-1] if err else '?'), (how, said))
    res['writetext'] = how
    how, said, _ = memtest(sh, 'readtext', 60)
    ok(how == 'exited (0)' and any('gave -1' in l for l in said) and any('the next file call works' in l for l in said),
       'memtest readtext: read() into its own code is refused, the next file call works', (how, said))
    info('; '.join(l for l in said if 'gave' in l) or 'memtest readtext: no read() result')
    how, said, _ = memtest(sh, 'std', 60)
    # (Phase 6 step 1: the kernel clears the direction flag on entry)
    ok(how == 'exited (0)' and any('4 of 4 system calls right with DF=1' in l for l in said) and 'SmolOS' in sh.run('ver'),
       'memtest std: system calls with DF=1 give right answers, 4 of 4 (%s)' % how, (how, said))
    res['std'] = said
    # hold: the free frames before, while it holds 32 MiB, after its free() (still running), after it ended
    f0, _ = sh.free_frames()
    pid = sh.start('memtest hold 32 8')
    got = sh.log_wait("hold: 32 MiB in use (pid %d)" % pid, 120)
    f1, _ = sh.free_frames()
    got = sh.log_wait("hold: 32 MiB freed, still running", 60)
    f2, _ = sh.free_frames()
    how, got = sh.ended('memtest', pid, 120)
    time.sleep(2)
    f3, _ = sh.free_frames()
    info('memtest hold 32: frames free before %d, holding %d, after free() while still running %d, after it ended %d' % (f0, f1, f2, f3))
    res['hold'] = [f0, f1, f2, f3]
    ok(how == 'exited (0)' and f1 <= f0 - 8192 and f3 >= f0 - 256, 'memtest hold 32: the 32 MiB are taken, and back when it ends', (how, f0, f1, f2, f3))
    # v5.6 Phase 6: free() gives the memory back while the program still runs
    ok(f2 >= f0 - 512, 'memtest hold 32: its free() gave the 32 MiB back while it still ran', (f0, f1, f2, f3))
    got = sh.run('mem')
    m = re.search(r'shared code: (\d+) KiB', got)
    ok(m and int(m.group(1)) > 0 and 'every program as in the app pack' in sh.run('mem verify'),
       'shared code: programs run from the app pack\'s own pages, and those are unchanged (mem verify)', got)


def mem_cache(sh, res):
    """v5.6 Phase 6: the disk cache: a file read twice is read from the disk once"""
    def disk_read_secs():
        m = re.search(r'read\s+\d+ commands, (\d+) sectors', sh.run('disk stats'))
        return int(m.group(1)) if m else -1
    got = sh.run('cache drop')
    ok('forgot' in got, 'cache drop (an Administrator)', got)
    rounds = []
    for _ in range(2):
        d0 = disk_read_secs()
        pid = sh.start('wc C:\\big.bin')
        how, log = sh.ended('wc', pid, 300)
        rounds.append((how, disk_read_secs() - d0))
    info('the disk cache: big.bin (2 MiB) read twice: %d, then %d sectors from the disk' % (rounds[0][1], rounds[1][1]))
    res['cache_reads'] = rounds
    ok(rounds[0][0] == 'exited (0)' and rounds[1][0] == 'exited (0)' and rounds[0][1] >= 4000 and rounds[1][1] < 100,
       'the disk cache: the second read of a 2 MiB file comes from memory (%d sectors from the disk)' % rounds[1][1], rounds)
    got = sh.run('cache')
    ok('from the cache' in got, 'cache: what the cache holds and how often it helped', got)


def part_mem(img, out):
    res = {}
    for mem in MEM_SIZES:
        vm, t, secs = mem_boot(img, out, mem)
        try:
            sl = vm.serial()
            up = [what for what, needle in MEM_SERVICES if needle in sl]
            sh = Shell(t, 'Oliver', 'secret')
            free, total = sh.free_frames()
            progs = dict((n, int(k)) for n, k in re.findall(r'^\s*\d+\s+(\S+)\s+\S+\s+(\d+) KiB', sh.run('ps'), re.M))
            spawn = dict((n, [int(f), int(us)]) for n, f, us in re.findall(r"spawned '(\S+)' pid=\d+ .*frames=(\d+) in (\d+) us", sl))
            r = res[mem] = {'boot_s': round(secs, 1), 'started': up, 'free_frames': free, 'total_frames': total,
                            'programs_kib': progs, 'spawn_frames_us': spawn}
            info('%d MiB: %s started (%.0f s); %d of %d frames free (%.1f MiB); programs (KiB): %s; their start (frames, us): %s'
                 % (mem, ', '.join(up) or 'nothing', secs, free, total, free / 256.0,
                    ', '.join('%s %d' % kv for kv in sorted(progs.items())), ', '.join('%s %d %d' % (n, f, us) for n, (f, us) in sorted(spawn.items()))))
            ok(len(up) == len(MEM_SERVICES), '%d MiB: every network service starts' % mem, [w for w, _ in MEM_SERVICES if w not in up])
            ok(total > 0 and free > 0, '%d MiB: free answers (%d of %d frames free)' % (mem, free, total))
            if mem == MEM_SIZES[0]:
                # v5.6 Phase 6: memory is promised: a heap bigger than memory
                # (and no swap here) is refused, malloc returns NULL, nothing else ends
                sh.run('cd \\')
                how, said, got = memtest(sh, 'hog 200', 120)
                ok(how == 'exited (2)' and 'the heap may not grow' in got,
                   '%d MiB: memtest hog 200 is refused (malloc returns NULL), the program ends by itself' % mem, (how, said[-2:]))
                ok('SmolOS' in sh.run('ver'), '%d MiB: the system goes on after the refusal' % mem)
            if mem == MEM_SIZES[-1]:
                mem_modes(sh, r)
                mem_cache(sh, r)
                for c in ('disk stats', 'cpu'):
                    for l in sh.run(c).splitlines():
                        if l.strip():
                            info('%s: %s' % (c, l.strip()))
            no_kernel_trouble(sh, vm, '%d MiB' % mem)
            sh.signout()
        finally:
            vm.stop()
    with open(os.path.join(out, 'mem.json'), 'w') as f:
        json.dump(res, f, indent=1)


SWAP_MARK = b'SMOLMEMTESTPAGE!'       # the start of every page memtest hog fills


def part_swap(img, out):
    """v5.6 Phase 6: the encrypted swap file, on a 1 GiB disk (C: grown at
    the first start) with 96 MiB of memory"""
    simg = os.path.join(out, 'swap.img')
    shutil.copy(img, simg)
    fatput(simg, '--users', 'Oliver:secret:admin', 'system/services.cfg:"icmp=1\\nwebadmin=1\\n"', 'system/grow-c:"yes\\n"')
    marks0 = open(simg, 'rb').read().count(SWAP_MARK)      # (memtest's own copy of it, in the app pack)
    os.truncate(simg, 1 << 30)
    sock = os.path.join(tempfile.mkdtemp(prefix='st'), 'ttyS0.sock')
    port = 16690
    vm = VM(simg, os.path.join(out, 'swap'), serial_sock=sock, mem=96,
            nic_spec='user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:%d-:5000' % port)
    vm.start()
    t = Tty(sock)
    try:
        # (the key waits for the random generator: network input helps)
        end = time.time() + 300
        while time.time() < end and '[swap] o' not in vm.serial():
            try:
                urllib.request.urlopen('http://127.0.0.1:%d/webapi/state' % port, timeout=2).read()
            except Exception:
                pass
            time.sleep(0.5)
        sl = vm.serial()
        ok('[swap] on: ' in sl, 'swap: on, in C:\\system\\swapfile, encrypted',
           [l for l in sl.splitlines() if '[swap]' in l or '[storage]' in l])
        sh = Shell(t, 'Oliver', 'secret')
        sh.run('cd \\')
        got = sh.run('type C:\\system\\swapfile') + sh.run('del C:\\system\\swapfile')
        ok(got.lower().count('denied') == 2, 'nobody may read or delete the swap file (not even an Administrator)', got)
        # three programs that need more than the memory: their pages go
        # out and come back, and every page stays right
        pids = [sh.start('memtest hog 32 30') for _ in range(3)]
        hows = [sh.ended('memtest', pid, 900)[0] for pid in pids]
        got = sh.run('swap')
        m = re.search(r'pages out (\d+), back in (\d+)', got)
        info('3 x memtest hog 32 in 96 MiB: %s; %s' % (hows, got))
        ok(all(h == 'exited (0)' for h in hows) and m and int(m.group(1)) > 1000 and int(m.group(2)) > 100,
           '3 x 32 MiB in 96 MiB: pages went out to the swap file and came back, every page right', (hows, got))
        # a page changed in the file: its program ends, the other goes on
        p1, p2 = sh.start('memtest hog 48 90'), sh.start('memtest hog 48 90')
        out1 = 0
        end = time.time() + 120
        while time.time() < end and not out1:
            time.sleep(3)
            mm = re.search(r'^\s*%d\s+memtest\s+\d+ KiB\s+(\d+) KiB' % p1, sh.run('mem'), re.M)
            out1 = int(mm.group(1)) if mm else 0
        got = sh.run('swap tamper %d' % p1)
        ok('were changed' in got, 'swap tamper: its pages in the swap file changed (a test)', (out1, got))
        how1, log1 = sh.ended('memtest', p1, 600)
        how2, _ = sh.ended('memtest', p2, 900)
        ok(how1.startswith(('killed', 'exited (-9)')) and ("a page of 'memtest' pid=%d came back damaged" % p1) in log1,
           'a page changed in the swap file is found out: its program is ended (%s)' % how1, (how1, [l for l in log1.splitlines() if '[swap]' in l][-3:]))
        ok(how2 == 'exited (0)', 'the other program goes on, every page right (%s)' % how2)
        no_kernel_trouble(sh, vm, 'swap')
        sh.signout()
    finally:
        vm.stop()
    marks = open(simg, 'rb').read().count(SWAP_MARK)
    ok(marks == marks0, 'the swap file holds no page in the clear (memtest\'s mark: %d in the disk image, as before)' % marks, (marks0, marks))
    os.remove(simg)


PARTS = {'programs': part_programs, 'mem8g': part_mem8g, 'net': part_net, 'boot': part_boot, 'smp': part_smp, 'mem': part_mem,
         'swap': part_swap}


def main():
    img, out, part = sys.argv[1], sys.argv[2], sys.argv[3]
    os.makedirs(out, exist_ok=True)
    try:
        PARTS[part](img, out)
    except Exception as e:  # a wait that never matched, a dead socket...
        import traceback
        traceback.print_exc()
        ok(False, part, repr(e))
    lines.append('test_srv: %d passed, %d failed' % (passed, failed))
    print(lines[-1])
    with open(os.path.join(out, 'checks.txt'), 'w') as f:
        f.write('\n'.join(lines) + '\n')
    return 0 if failed == 0 else 1


if __name__ == '__main__':
    sys.exit(main())
