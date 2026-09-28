#!/usr/bin/env python3
"""VM integration test for the Server edition (tools/test_vm.py, v5.5).

    python3 tools/test_vm.py IMG OUTDIR
    python3 tools/test_vm.py DESKTOP-IMG OUTDIR desktop

Boots IMG the way Proxmox does (virtio-serial with the QEMU guest agent
port "org.qemu.guest_agent.0", an ACPI machine) and checks, as the
hypervisor would:

  1. the guest agent answers guest-sync-delimited, guest-ping,
     guest-info, guest-get-osinfo, guest-get-host-name,
     guest-network-get-interfaces (the address Proxmox shows),
     guest-get-time, guest-get-timezone, guest-get-fsinfo,
     guest-get-vcpus, guest-get-users, guest-fsfreeze-* (backups),
     guest-fstrim; an unknown command gets CommandNotFound; broken
     JSON gets an error and the agent keeps working;
  2. guest-shutdown turns the VM off cleanly (QEMU exits).

A second boot checks the ACPI power button: QMP system_powerdown (what
Proxmox's "Shutdown" sends without an agent) must power the VM off.
A third signs in on the serial console (COM1 on a socket, as Proxmox's
serial terminal): who may sign in, commands, history, line editing, the
kernel log kept off the port, signing out. A fourth boots without any
serial port (Proxmox's default) and checks the web admin answers. The
next two install an update file through the web admin (with a kernel
whose boot banner says "BUILD") and start it. The next three install
the server from its CD onto an empty disk and start it (the last time
with the CD left in). The last runs it with its disk on VirtIO Block,
which SmolOS does not drive (v5.7 drives IDE and SATA): C: is in memory,
and the VM screen and the setup page say so.

With "desktop" the image is the Desktop Edition's (build/smolos.img):
the guest agent (on and off) and the power button as above, then an
update file installed with the Terminal's "update" command (over SSH)
and started with "restart".

Writes OUTDIR/checks.txt; the last line reads
"test_vm: N passed, 0 failed" when everything worked.
"""
import json, os, socket, sys, tempfile, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from qemu_drive import VM  # noqa: E402

passed = failed = 0
lines = []
DESKTOP = False                           # the Desktop Edition's image (argument 3)
READY = 'listening on port 5000'          # the boot has finished (desktop: the Welcome screen)


def smolos_version():
    """the version the build carries (include/smolos/version.h)"""
    top = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    for line in open(os.path.join(top, 'include', 'smolos', 'version.h')):
        if line.startswith('#define SMOLOS_VERSION_STR'):
            return line.split('"')[1]
    raise SystemExit('no SMOLOS_VERSION_STR in version.h')


VER = smolos_version()


def ok(cond, what, detail=''):
    global passed, failed
    if cond:
        passed += 1
        lines.append('PASS ' + what)
    else:
        failed += 1
        lines.append('FAIL ' + what + (': ' + str(detail)[:300] if detail else ''))
    print(lines[-1], flush=True)


class Agent:
    """A minimal QEMU guest agent client, as Proxmox's qm agent uses it."""

    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        for _ in range(100):
            try:
                self.s.connect(path)
                break
            except (FileNotFoundError, ConnectionRefusedError):
                time.sleep(0.1)
        self.s.settimeout(10)
        self.buf = b''

    def send_raw(self, data):
        self.s.sendall(data)

    def read_json(self, timeout=10):
        end = time.time() + timeout
        while True:
            # one JSON document per line
            nl = self.buf.find(b'\n')
            if nl >= 0:
                line, self.buf = self.buf[:nl], self.buf[nl + 1:]
                line = line.strip(b'\xff \r')
                if line:
                    return json.loads(line)
                continue
            if time.time() > end:
                raise TimeoutError('no answer from the guest agent')
            self.s.settimeout(max(0.1, end - time.time()))
            try:
                d = self.s.recv(65536)
            except socket.timeout:
                continue
            if not d:
                raise EOFError('the guest agent socket closed')
            self.buf += d

    def sync(self, ident):
        # guest-sync-delimited: the answer comes after a 0xFF byte, which
        # also tells us everything older in the stream can be dropped
        self.send_raw(b'\xff' + json.dumps({'execute': 'guest-sync-delimited',
                                             'arguments': {'id': ident}}).encode() + b'\n')
        end = time.time() + 15
        while time.time() < end:
            i = self.buf.find(b'\xff')
            if i >= 0:
                self.buf = self.buf[i + 1:]
                r = self.read_json(max(0.5, end - time.time()))
                if r.get('return') == ident:
                    return True
                continue
            try:
                d = self.s.recv(65536)
            except socket.timeout:
                continue
            if not d:
                raise EOFError('the guest agent socket closed')
            self.buf += d
        return False

    def call(self, name, args=None, timeout=10):
        msg = {'execute': name}
        if args is not None:
            msg['arguments'] = args
        self.send_raw(json.dumps(msg).encode() + b'\n')
        return self.read_json(timeout)


def agent_boot(img, out):
    d = tempfile.mkdtemp(prefix='sg')
    sock = os.path.join(d, 'qga.sock')
    vm = VM(img, os.path.join(out, 'agent'), extra=[
        '-chardev', f'socket,path={sock},server=on,wait=off,id=qga0',
        '-device', 'virtio-serial-pci',
        '-device', 'virtserialport,chardev=qga0,name=org.qemu.guest_agent.0'])
    vm.start()
    try:
        vm.wait_serial('[qga] guest agent', 90)
        ok(True, 'the guest agent found its virtio-serial port')
        a = Agent(sock)
        ok(a.sync(4242), 'guest-sync-delimited answers with the id')
        r = a.call('guest-ping')
        ok(r == {'return': {}}, 'guest-ping', r)
        r = a.call('guest-info')
        cmds = {c.get('name') for c in r.get('return', {}).get('supported_commands', [])}
        ok('version' in r.get('return', {}) and {'guest-ping', 'guest-shutdown',
                                                 'guest-network-get-interfaces'} <= cmds,
           'guest-info lists the version and commands', r)
        r = a.call('guest-get-osinfo')
        oi = r.get('return', {})
        ok(oi.get('id') == 'smolos' and 'SmolOS' in oi.get('pretty-name', '')
           and oi.get('machine') == 'x86_64', 'guest-get-osinfo', r)
        ok(('Desktop Edition' in oi.get('pretty-name', '')) == DESKTOP
           and ('Server' in oi.get('pretty-name', '')) != DESKTOP, 'guest-get-osinfo names this edition', r)
        r = a.call('guest-get-host-name')
        ok(isinstance(r.get('return', {}).get('host-name'), str)
           and r['return']['host-name'] != '', 'guest-get-host-name', r)
        # the address Proxmox shows in the VM summary
        r = a.call('guest-network-get-interfaces')
        addrs = []
        for itf in r.get('return', []):
            for ad in itf.get('ip-addresses', []):
                addrs.append((itf.get('name'), ad.get('ip-address-type'),
                              ad.get('ip-address'), ad.get('prefix')))
        ok(any(t == 'ipv4' and a_ == '10.0.2.15' and p == 24 for _, t, a_, p in addrs),
           'guest-network-get-interfaces shows 10.0.2.15/24', r)
        ok(any(t == 'ipv4' and a_ == '127.0.0.1' for _, t, a_, p in addrs),
           'guest-network-get-interfaces shows the loopback', r)
        hw = [i.get('hardware-address', '') for i in r.get('return', [])]
        ok(any(len(h) == 17 and h.count(':') == 5 and h != '00:00:00:00:00:00' for h in hw),
           'the network card has its MAC address', r)
        r = a.call('guest-get-time')
        t = r.get('return')
        ok(isinstance(t, int) and abs(t / 1e9 - time.time()) < 36 * 3600,
           'guest-get-time is nanoseconds near now', r)
        r = a.call('guest-get-timezone')
        ok(isinstance(r.get('return', {}).get('offset'), int), 'guest-get-timezone', r)
        r = a.call('guest-get-fsinfo')
        fs = r.get('return', [])
        ok(isinstance(fs, list) and fs and fs[0].get('type') == 'vfat'
           and fs[0].get('total-bytes', 0) > 0, 'guest-get-fsinfo shows C:', r)
        r = a.call('guest-get-vcpus')
        ok(r.get('return') and r['return'][0].get('online') is True, 'guest-get-vcpus', r)
        if not DESKTOP:
            # v5.6: every core of the VM, the ones started (at most 8) online
            cpus = r.get('return') or []
            ok(len(cpus) == vm.smp and sum(1 for c in cpus if c.get('online')) == min(vm.smp, 8),
               'guest-get-vcpus lists the VM\'s %d cores, %d online' % (vm.smp, min(vm.smp, 8)), r)
        r = a.call('guest-get-users')
        ok(isinstance(r.get('return'), list), 'guest-get-users', r)
        # what a Proxmox backup does around its snapshot
        r = a.call('guest-fsfreeze-status')
        ok(r.get('return') == 'thawed', 'guest-fsfreeze-status', r)
        r = a.call('guest-fsfreeze-freeze')
        ok(r.get('return') == 1 and '[qga] C: frozen for a backup' in vm.serial(), 'guest-fsfreeze-freeze freezes C:', r)
        r = a.call('guest-fsfreeze-status')
        ok(r.get('return') == 'frozen', 'guest-fsfreeze-status while frozen', r)
        # (before v5.5 a second freeze hung the agent, and C: stayed frozen)
        r = a.call('guest-fsfreeze-freeze')
        ok(r.get('error', {}).get('class') == 'GenericError' and a.call('guest-fsfreeze-status').get('return') == 'frozen',
           'a second freeze is refused and the agent keeps answering', r)
        r = a.call('guest-get-fsinfo')
        ok(r.get('return') and r['return'][0].get('total-bytes', 0) > 0, 'guest-get-fsinfo answers while frozen (no deadlock)', r)
        r = a.call('guest-fsfreeze-thaw')
        ok(r.get('return') == 1 and a.call('guest-fsfreeze-status').get('return') == 'thawed', 'guest-fsfreeze-thaw', r)
        # a freeze without a thaw ends by itself after 60 s
        a.call('guest-fsfreeze-freeze')
        vm.wait_serial('thawed after 60 s without a thaw', 75)
        ok(a.call('guest-fsfreeze-status').get('return') == 'thawed', 'a forgotten freeze is thawed after 60 s')
        # a shutdown while frozen still stops the services cleanly
        a.call('guest-fsfreeze-freeze')
        ok(a.call('guest-fsfreeze-status').get('return') == 'frozen', 'frozen again (for the shutdown below)')
        r = a.call('guest-fstrim')
        ok('return' in r, 'guest-fstrim', r)
        r = a.call('guest-exec', {'path': '/bin/sh'})
        ok(r.get('error', {}).get('class') == 'CommandNotFound',
           'guest-exec is not offered (CommandNotFound)', r)
        r = a.call('no-such-command')
        ok(r.get('error', {}).get('class') == 'CommandNotFound',
           'an unknown command gets CommandNotFound', r)
        # rubbish must not stop the agent
        a.send_raw(b'{"execute": ' + b'x' * 3000 + b'\n')
        a.send_raw(b'\x00\x01\x02 not json at all }}}\n')
        a.send_raw(b'{"execute": "guest-ping", "arguments": {"a": "\\u00' + b'\n')
        ok(a.sync(777), 'the agent still syncs after broken JSON')
        r = a.call('guest-ping')
        ok(r == {'return': {}}, 'guest-ping after broken JSON', r)
        # a long burst, as polling does
        good = 0
        for i in range(50):
            if a.call('guest-ping') == {'return': {}}:
                good += 1
        ok(good == 50, '50 pings in a row', good)
        ok('[fault]' not in vm.serial() and 'panic' not in vm.serial().lower(),
           'no kernel fault while the agent worked')
        # the hypervisor's "Shutdown" with the agent: no answer, the VM goes off
        a.send_raw(json.dumps({'execute': 'guest-shutdown'}).encode() + b'\n')
        t0 = time.time()
        while vm.proc.poll() is None and time.time() - t0 < 60:
            time.sleep(0.2)
        ok(vm.proc.poll() is not None, 'guest-shutdown powers the VM off',
           vm.serial()[-400:])
        ok('shutting down' in vm.serial().lower() or 'power' in vm.serial().lower(),
           'the shutdown was the clean one', vm.serial()[-400:])
        ok('[qga] C: thawed' in vm.serial() and '[power] the disk is idle' in vm.serial(),
           'the freeze was lifted before the shutdown finished', vm.serial()[-400:])
    finally:
        with open(os.path.join(out, 'agent-serial.log'), 'w') as f:
            f.write(vm.serial())
        vm.stop()


def agent_off_boot(img, out):
    """services.cfg with qga=0 (Hardware & Power's switch): no answer"""
    import shutil, subprocess
    oimg = os.path.join(out, 'agent-off.img')
    shutil.copy(img, oimg)
    subprocess.run([sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'fatput.py'), oimg, 'system/',
                    'system/services.cfg:"icmp=1\\nwebadmin=1\\nqga=0\\n"' if not DESKTOP else
                    'system/services.cfg:"icmp=1\\nqga=0\\n"'], check=True, stdout=subprocess.DEVNULL)
    d = tempfile.mkdtemp(prefix='sg')
    sock = os.path.join(d, 'qga.sock')
    vm = VM(oimg, os.path.join(out, 'agent-off'), extra=[
        '-chardev', f'socket,path={sock},server=on,wait=off,id=qga0',
        '-device', 'virtio-serial-pci',
        '-device', 'virtserialport,chardev=qga0,name=org.qemu.guest_agent.0'])
    vm.start()
    try:
        vm.wait_serial('[qga] guest agent', 90)
        a = Agent(sock)
        a.send_raw(b'\xff' + json.dumps({'execute': 'guest-sync-delimited', 'arguments': {'id': 5}}).encode() + b'\n')
        a.s.settimeout(1)
        got = b''
        t0 = time.time()
        while time.time() - t0 < 6:
            try:
                got += a.s.recv(4096)
            except socket.timeout:
                pass
        ok(got == b'' and 'qga=0' not in vm.serial(), 'the guest agent switched off does not answer', got[:100])
    finally:
        vm.stop()


def button_boot(img, out):
    vm = VM(img, os.path.join(out, 'button'))
    vm.start()
    try:
        vm.wait_serial('[acpi] power button ready', 90)
        ok(True, 'the ACPI power button is ready')
        vm.wait_serial(READY, 60)
        time.sleep(2)
        vm.cmd('system_powerdown')
        t0 = time.time()
        while vm.proc.poll() is None and time.time() - t0 < 60:
            time.sleep(0.2)
        ok(vm.proc.poll() is not None, 'system_powerdown (the power button) powers the VM off',
           vm.serial()[-400:])
        ok('power button was pressed' in vm.serial(), 'the guest saw the button press')
    finally:
        with open(os.path.join(out, 'button-serial.log'), 'w') as f:
            f.write(vm.serial())
        vm.stop()


class Tty:
    """The other end of COM1 (what Proxmox's serial terminal is)."""

    def __init__(self, path):
        import threading
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        for _ in range(100):
            try:
                self.s.connect(path)
                break
            except (FileNotFoundError, ConnectionRefusedError):
                time.sleep(0.1)
        self.buf = ''
        self.lock = threading.Lock()
        # read all the time: QEMU sends each byte the UART writes as its own
        # packet, and an unread socket fills after a few hundred of them
        threading.Thread(target=self._reader, daemon=True).start()

    def _reader(self):
        while True:
            try:
                d = self.s.recv(65536)
            except OSError:
                return
            if not d:
                return
            with self.lock:
                self.buf += d.decode('utf-8', 'replace')

    def send(self, text):
        self.s.sendall(text.encode('latin-1'))

    def expect(self, needle, timeout=15):
        """wait until needle arrives; returns (and drops) everything up to it"""
        end = time.time() + timeout
        while True:
            with self.lock:
                i = self.buf.find(needle)
                if i >= 0:
                    got, self.buf = self.buf[:i + len(needle)], self.buf[i + len(needle):]
                    return got
                tail = self.buf[-300:]
            if time.time() > end:
                raise TimeoutError('serial console: no %r in %r' % (needle, tail))
            time.sleep(0.05)

    def drop(self):
        with self.lock:
            self.buf = ''

    def quiet_for(self, secs):
        """what arrives within secs"""
        time.sleep(secs)
        with self.lock:
            got, self.buf = self.buf, ''
        return got


def serial_boot(img, out):
    import shutil, subprocess
    simg = os.path.join(out, 'serial.img')
    shutil.copy(img, simg)
    # Oliver: an Administrator; Bob: a standard user; Nopw: an Administrator without a password
    subprocess.run([sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'fatput.py'), simg,
                    '--users', 'Oliver:secret:admin,Bob:bobpw:standard,Nopw::admin',
                    'system/services.cfg:"icmp=1\\nwebadmin=1\\nssh=1\\n"'], check=True,
                   stdout=subprocess.DEVNULL)
    d = tempfile.mkdtemp(prefix='ss')
    sock = os.path.join(d, 'ttyS0.sock')
    vm = VM(simg, os.path.join(out, 'serial'), serial_sock=sock,
            nic_spec='user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:15522-:22,hostfwd=tcp:127.0.0.1:15523-:5000')
    vm.start()
    try:
        t = Tty(sock)
        vm.wait_serial('[console] serial console on COM1', 90)
        ok(True, 'the serial console is offered on COM1')
        vm.wait_serial('listening on port 5000', 60)
        t.quiet_for(1)
        t.send('\r')
        got = t.expect('login: ')
        ok('Sign in with an Administrator account' in got and 'SmolOS Server' in got,
           'Enter shows the banner and the sign-in prompt', got)
        # a wrong password, a standard user, an account without a password
        for name, pw, what in (('Oliver', 'wrong', 'a wrong password'), ('Bob', 'bobpw', 'a standard user'),
                               ('Nopw', '', 'an account without a password')):
            t.send(name + '\r')
            t.expect('Password: ')
            t.send(pw + '\r')
            got = t.expect('login: ', 20)
            ok('Login incorrect' in got and pw not in got.replace('Password', '') if pw else 'Login incorrect' in got,
               'refused: ' + what, got)
        t.send('Oliver\r')
        t.expect('Password: ')
        t.send('secret\r')
        got = t.expect('> ', 20)
        P = 'C:\\Users\\Oliver> '        # the prompt
        ok('Oliver@' in got and 'secret' not in got, 'an Administrator signs in (the password is not echoed)', got)
        ok('C:\\Users\\Oliver>' in got, 'the session starts in the home folder', got)
        t.send('ver\r')
        got = t.expect(P)
        ok('SmolOS' in got, 'ver runs', got)
        t.send('whoami\r')
        got = t.expect(P)
        ok('Oliver' in got, 'whoami: the commands run as Oliver', got)
        t.send('mkdir serialtest\r')
        t.expect(P)
        t.send('dir\r')
        got = t.expect(P)
        ok('serialtest' in got, 'mkdir and dir work in the home folder', got)
        # the up arrow brings the last command back
        t.send('\x1b[A')
        time.sleep(0.5)
        t.send('\r')
        got = t.expect(P)
        ok('serialtest' in got, 'the up arrow recalls the last command', got)
        # Ctrl-C drops a half-typed line; Ctrl-U erases it
        t.send('abc\x03')
        got = t.expect(P)
        ok('^C' in got, 'Ctrl-C drops the line', got)
        t.send('xyz\x15ver\r')
        got = t.expect(P)
        ok('SmolOS' in got and 'not found' not in got.lower(), 'Ctrl-U erases the line', got)
        # a restarted service must get its port back (before v5.5 the
        # headless server never reaped the old program: its socket stayed)
        def banner(timeout):
            end = time.time() + timeout
            while time.time() < end:
                try:
                    with socket.create_connection(('127.0.0.1', 15522), timeout=3) as c:
                        c.settimeout(3)
                        if c.recv(64).startswith(b'SSH-2.0-'):
                            return True
                except OSError:
                    pass
                time.sleep(0.5)
            return False
        def webadmin(timeout):
            import urllib.request
            end = time.time() + timeout
            while time.time() < end:
                try:
                    if urllib.request.urlopen('http://127.0.0.1:15523/webapi/state', timeout=3).status == 200:
                        return True
                except Exception:
                    pass
                time.sleep(0.5)
            return False
        ok(banner(90), 'SSH answers (switched on in services.cfg)')
        t.send('services restart ssh\r')
        got = t.expect(P, 20)
        t0 = time.time()
        ok('restarted' in got and banner(15), 'services restart ssh: SSH answers again (%.0f s)' % (time.time() - t0), got[-200:])
        # restarting the web admin logs lines ([services], [proc]...): they
        # must not run through the session, but be kept in memory
        t.send('services restart webadmin\r')
        got = t.expect(P, 20)
        ok('restarted' in got, 'services restart webadmin (as an Administrator)', got)
        t0 = time.time()
        ok(webadmin(15), 'the web admin answers again after its restart (%.0f s)' % (time.time() - t0))
        time.sleep(3)
        sl = vm.serial()
        i = sl.rfind('Type \'help\'')
        ok(i > 0 and '[services]' not in sl[i:] and '[proc]' not in sl[i:],
           'no kernel log lines on the port during the session', sl[i:][-400:])
        t.send('log 200\r')
        got = t.expect(P, 20)
        ok('Oliver signed in on the serial console' in got and "failed sign-in for 'Bob'" in got
           and 'webadmind' in got, 'the sign-ins and the restart are in the kernel log', got[-600:])
        # the unknown command that used to freeze the shell (ksnprintf)
        t.send('y' * 120 + '\r')
        got = t.expect(P, 20)
        ok('unknown command: yyy' in got, 'a long unknown command answers (it froze every shell before)', got[-200:])
        # a long line and rubbish do not break it
        t.send('x' * 600 + '\r')
        got = t.expect(P)
        ok(True, 'a 600-character line is cut, not fatal')
        t.send('\x00\x01\x02\xfe\x1b[99~\x1bOZ\r')
        got = t.expect(P)
        ok(True, 'control bytes and odd escapes are ignored')
        t.send('exit\r')
        got = t.expect('Signed out.')
        ok(True, 'exit signs out')
        time.sleep(1)
        t.send('ver\r')
        got = t.quiet_for(2)
        ok('SmolOS 5' not in got and 'login: ' in got, 'after signing out commands need a new sign-in', got)
        t.send('\x04')
        time.sleep(1)
        # Control Panel's switch, here from the console itself: the session ends
        t.drop()
        t.send('\r')
        t.expect('login: ')
        t.send('Oliver\r')
        t.expect('Password: ')
        t.send('secret\r')
        t.expect(P, 20)
        # the previous session's commands are not recallable
        t.drop()
        t.send('\x1b[A')
        time.sleep(0.5)
        got = t.quiet_for(1)
        ok('ver' not in got and 'serialtest' not in got, 'a new session starts with an empty history', got)
        t.send('\x15')
        t.send('services serial off\r')
        got = t.expect('The serial console was turned off.', 20)
        ok('saved' in got, 'services serial off: the session ends', got[-200:])
        time.sleep(0.5)
        t.drop()
        t.send('\r')
        got = t.quiet_for(2)
        ok('login:' not in got, 'switched off: Enter shows no sign-in prompt', got)
        ok('[fault]' not in vm.serial() and 'panic' not in vm.serial().lower(), 'no kernel fault on the serial console')
    finally:
        vm.stop()


def noserial_boot(img, out):
    """a Proxmox VM has no serial port unless one is added: the boot must not wait for it"""
    import urllib.request
    vm = VM(img, os.path.join(out, 'noserial'), serial_none=True,
            nic_spec='user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:15500-:5000')
    vm.start()
    try:
        body = ''
        t0 = time.time()
        while time.time() - t0 < 120:
            try:
                body = urllib.request.urlopen('http://127.0.0.1:15500/webapi/state', timeout=3).read().decode()
                break
            except Exception:
                time.sleep(1)
        ok('"name"' in body or 'setup' in body, 'without a serial port the server boots and answers on port 5000', body[:200])
    finally:
        vm.stop()


def patched_kernel(path):
    """the kernel with its boot banner changed to "(BUILD ...)" and its
    CRC fixed: a kernel that is valid and visibly different. v5.6: a
    compressed kernel (version 2, scripts/lz4k.py) is unpacked, patched
    and packed again."""
    import struct, zlib
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'scripts'))
    import lz4k
    k = bytearray(open(path, 'rb').read())
    packed = struct.unpack_from('<I', k, 8)[0] == 2
    if packed:
        k = bytearray(lz4k.unpack(bytes(k)))
    i = k.find(b'booting (build ')
    if i < 0:
        raise ValueError('no boot banner in ' + path)
    k[i:i + 15] = b'booting (BUILD '
    struct.pack_into('<I', k, 32, 0)
    struct.pack_into('<I', k, 32, zlib.crc32(bytes(k)) & 0xFFFFFFFF)
    return lz4k.pack(bytes(k)) if packed else bytes(k)


class Web:
    """the web admin over HTTPS, as the browser uses it (cookie + CSRF)"""

    def __init__(self, port):
        import ssl
        self.port = port
        self.ctx = ssl.create_default_context()
        self.ctx.check_hostname = False
        self.ctx.verify_mode = ssl.CERT_NONE     # the server's own self-signed certificate
        self.cookie = self.csrf = ''

    def req(self, method, path, body=None, ctype='application/x-www-form-urlencoded', timeout=120):
        import http.client
        c = http.client.HTTPSConnection('127.0.0.1', self.port, context=self.ctx, timeout=timeout)
        hd = {'Host': '127.0.0.1:%d' % self.port, 'Origin': 'https://127.0.0.1:%d' % self.port}
        if self.cookie:
            hd['Cookie'] = self.cookie
        if self.csrf:
            hd['X-CSRF-Token'] = self.csrf
        if body is not None:
            hd['Content-Type'] = ctype
        c.request(method, path, body=body, headers=hd)
        r = c.getresponse()
        data = r.read()
        sc = r.getheader('Set-Cookie')
        if sc:
            self.cookie = sc.split(';')[0]
        c.close()
        try:
            j = json.loads(data or b'{}')
        except ValueError:
            j = {}
        return r.status, j

    def login(self, user, pw):
        import urllib.parse
        st, j = self.req('POST', '/webapi/login', urllib.parse.urlencode({'user': user, 'password': pw}))
        self.csrf = j.get('csrf', '')
        return st == 200 and self.csrf


def update_boot(img, out):
    """install an update file through the web admin, as in Control Panel >
    Update & Restore, and start the new version"""
    import shutil, subprocess, urllib.request
    top = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    sys.path.insert(0, os.path.join(top, 'tools'))
    import mkupdate
    b = os.path.join(top, 'build-server')
    rd = lambda n: open(os.path.join(b, n), 'rb').read()
    sup = mkupdate.build('server', VER, 'test', rd('boot.bin'), rd('stage2.bin'),
                         patched_kernel(os.path.join(b, 'kernel.bin')), rd('apps.pak'))
    uimg = os.path.join(out, 'update.img')
    shutil.copy(img, uimg)
    subprocess.run([sys.executable, os.path.join(top, 'tools', 'fatput.py'), uimg, '--users', 'Oliver:secret:admin'],
                   check=True, stdout=subprocess.DEVNULL)
    nic = 'user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:15510-:5000,hostfwd=tcp:127.0.0.1:15511-:5001'
    vm = VM(uimg, os.path.join(out, 'update1'), nic_spec=nic)
    vm.start()
    try:
        vm.wait_serial('listening on port 5000', 90)
        # HTTPS starts once the random generator has enough entropy (network
        # interrupts): ask the plain port until it does
        t0 = time.time()
        while 'listening on port 5001' not in vm.serial() and time.time() - t0 < 120:
            try:
                urllib.request.urlopen('http://127.0.0.1:15510/webapi/state', timeout=2).read()
            except Exception:
                pass
            time.sleep(0.3)
        ok('listening on port 5001' in vm.serial(), 'HTTPS is up (for the upload)')
        w = Web(15511)
        ok(w.login('Oliver', 'secret'), 'signed in to the web admin')
        # v5.5 security check: a line break in what someone types (here a
        # sign-in name) cannot make a log line of its own (a forged event)
        Web(15511).login('zz\n[auth] FORGED-7731 accepted', 'wrong-password')
        time.sleep(2.5)
        sl = vm.serial()
        ok('FORGED-7731' in sl and not any(l.startswith('[auth] FORGED') for l in sl.splitlines()),
           'a sign-in name with a line break stays on one line of the log', [l for l in sl.splitlines() if 'FORGED' in l])
        st, j = w.req('GET', '/webapi/log?limit=400&q=FORGED')
        ents = j.get('entries', [])
        ok(st == 200 and ents and not any(e[2] == 'auth' and e[3].startswith('FORGED') for e in ents),
           'the Log Center shows no forged "[auth]" entry', ents[:4])
        bad = bytearray(sup)
        bad[len(bad) // 3] ^= 0x10
        st, j = w.req('POST', '/webapi/update', bytes(bad), 'application/octet-stream')
        ok(st == 422 and 'damaged' in j.get('error', ''), 'a damaged update file is refused by the kernel', (st, j))
        st, j = w.req('POST', '/webapi/update', sup, 'application/octet-stream')
        ok(st == 200 and j.get('ok') and j.get('build') == 'test' and j.get('version') == VER, 'the update file is uploaded and checked', (st, j))
        st, j = w.req('POST', '/webapi/update/apply', '')
        ok(st == 200 and j.get('ok'), 'the update is installed', (st, j))
        # the server restarts (QEMU runs with -no-reboot: it exits)
        t0 = time.time()
        while vm.proc.poll() is None and time.time() - t0 < 90:
            time.sleep(0.3)
        ok(vm.proc.poll() is not None, 'the server restarted after installing', vm.serial()[-300:])
        ok('[update] installed SmolOS server ' + VER in vm.serial() and '[power] the disk is idle: restarting' in vm.serial(),
           'installed, then a clean restart', vm.serial()[-600:])
    finally:
        with open(os.path.join(out, 'update1-serial.log'), 'w') as f:
            f.write(vm.serial())
        vm.stop()
    vm = VM(uimg, os.path.join(out, 'update2'), nic_spec=nic)
    vm.start()
    try:
        vm.wait_serial('listening on port 5000', 90)
        sl = vm.serial()
        ok('booting (BUILD ' in sl, 'the new kernel starts', sl[:300])
        ok('[pak] ' in sl and 'programs' in sl and 'corrupt' not in sl, 'the programs load', sl[:1500])
        ok('[users] 1 account' in sl, 'the accounts and files are still there', sl[:1500])
        body = urllib.request.urlopen('http://127.0.0.1:15510/webapi/state', timeout=5).read().decode()
        ok('"setup":true' in body.replace(' ', '') or '"setup_done":true' in body.replace(' ', '') or 'Oliver' in body or '"name"' in body,
           'the web admin answers after the update', body[:200])
    finally:
        with open(os.path.join(out, 'update2-serial.log'), 'w') as f:
            f.write(vm.serial())
        vm.stop()


def iso_install_boot(img, out):
    """Setup from the Server edition's CD onto an empty IDE disk (as for
    a Proxmox VM made from the ISO); the installed server starts and
    waits to be set up in a web browser"""
    import glob, struct, urllib.request
    import qemu_drive
    top = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    iso = sorted(glob.glob(os.path.join(top, 'build-server', 'smolos-*-server.iso')))[-1]
    disk = os.path.join(out, 'iso-install.img')
    with open(disk, 'wb') as f:
        f.truncate(96 * 1024 * 1024)
    vm = VM(disk, os.path.join(out, 'install1'), extra=['-cdrom', iso, '-boot', 'd'])
    vm.start()
    try:
        with open(os.path.join(top, 'tools', 'qemu_install.txt')) as f:
            qemu_drive.run_script(vm, f.read().splitlines())
        ok('[setup] complete' in vm.serial(), 'Setup from the Server CD installs onto an empty disk', vm.serial()[-400:])
    finally:
        with open(os.path.join(out, 'install1-serial.log'), 'w') as f:
            f.write(vm.serial())
        vm.stop()
    with open(disk, 'rb') as f:
        mbr = f.read(512)
    start, count = struct.unpack_from('<II', mbr, 454)
    # v5.7: Setup formats C: exFAT (type 07h; FAT32, 0Ch, only when exFAT cannot be made)
    ok(mbr[450] == 0x07 and start == 6144 and start + count == 96 * 2048,
       'C: is exFAT from LBA 6144 to the end of the disk', (hex(mbr[450]), start, count))
    with open(disk, 'rb') as f:
        f.seek(6144 * 512)
        bs = f.read(512)
    ok(bs[3:11] == b'EXFAT   ', 'the partition holds an exFAT volume', bs[3:11])
    part = os.path.join(out, 'iso-c.img')
    with open(disk, 'rb') as f, open(part, 'wb') as g:
        f.seek(6144 * 512)
        g.write(f.read())
    import subprocess
    r = subprocess.run(['fsck.exfat', '-n', part], capture_output=True, text=True)
    ok(r.returncode == 0, 'fsck.exfat finds the installed C: clean', (r.stdout + r.stderr)[-300:])
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import exfat
    with open(part, 'rb') as f:
        v = exfat.ExFat(f, 0)
        ok(b'firstboot=1' in v.read_file('/system/setup.cfg') and not v.dirty, "Setup's files are on it, the volume marked clean", v.listdir('/'))
    os.unlink(part)
    port = 15540
    vm = VM(disk, os.path.join(out, 'install2'), nic_spec='user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:%d-:5000' % port)
    vm.start()
    try:
        vm.wait_serial('listening on port 5000', 120)
        sl = vm.serial()
        ok('first start: set this server up in a web browser' in sl and '[storage] growing' not in sl,
           'the installed server starts and waits to be set up', sl[-600:])
        body = ''
        t0 = time.time()
        while time.time() - t0 < 60 and not body:
            try:
                body = urllib.request.urlopen('http://127.0.0.1:%d/webapi/state' % port, timeout=3).read().decode()
            except Exception:
                time.sleep(1)
        j = json.loads(body or '{}')
        ok(j.get('setup') == 0 and j.get('name', '').lower() == 'smolos',
           'the web admin offers the setup wizard, as smolos(.local)', body[:300])
        ok(j.get('ramdisk') == 0, 'the web admin knows C: is on the disk (no warning)', body[:300])
    finally:
        with open(os.path.join(out, 'install2-serial.log'), 'w') as f:
            f.write(vm.serial())
        vm.stop()
    # the CD left in and first in the boot order: Setup sees the installed
    # server and starts it after 10 s (before v5.5 it never saw it)
    vm = VM(disk, os.path.join(out, 'install3'), extra=['-cdrom', iso, '-boot', 'd'])
    vm.start()
    try:
        vm.wait_serial('listening on port 5000', 150)
        ok('[setup] skipped (booting the installed system)' in vm.serial(),
           'with the CD left in, the installed server starts after 10 s', vm.serial()[-600:])
    finally:
        with open(os.path.join(out, 'install3-serial.log'), 'w') as f:
            f.write(vm.serial())
        vm.stop()


def nodisk_boot(img, out):
    """no disk SmolOS can drive: C: is in memory. v5.7 drives IDE and SATA
    (q35's disks too); a VirtIO Block disk (like SCSI) it does not: the
    BIOS starts from it, then the kernel finds no disk. The programs come
    from the disk too, so only the VM screen can warn (and the log).
    Started from the CD without installing and without a disk, the programs
    come from the CD: the setup page must warn as well"""
    import glob, shutil, subprocess, urllib.request
    import qemu_drive
    top = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    nimg = os.path.join(out, 'nodisk.img')
    shutil.copy(img, nimg)
    vm = VM(None, os.path.join(out, 'nodisk'), extra=['-drive', 'format=raw,file=%s,if=virtio' % nimg])
    vm.start()
    try:
        vm.wait_serial('[console] no disk: C: is in memory', 120)
        ok('[vfs] no FAT32 or exFAT volume: C: is a RAM disk' in vm.serial(), 'a VirtIO Block disk: no disk found, C: is a RAM disk; the screen warns (log line)', vm.serial()[-500:])
        time.sleep(2)
        vm.shot('nodisk-vm-screen')
    finally:
        with open(os.path.join(out, 'nodisk-serial.log'), 'w') as f:
            f.write(vm.serial())
        vm.stop()
    # the CD, no disk at all: Setup, ESC, the system runs from the CD
    iso = sorted(glob.glob(os.path.join(top, 'build-server', 'smolos-*-server.iso')))[-1]
    port = 15550
    vm = VM(None, os.path.join(out, 'nodisk-cd'), extra=['-cdrom', iso, '-boot', 'd'],
            nic_spec='user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:%d-:5000' % port)
    vm.start()
    try:
        qemu_drive.run_script(vm, ['wait running Setup 60', 'sleep 2', 'key esc', 'wait quit by user 30'])
        vm.wait_serial('listening on port 5000', 120)
        body = ''
        t0 = time.time()
        while time.time() - t0 < 60 and not body:
            try:
                body = urllib.request.urlopen('http://127.0.0.1:%d/webapi/state' % port, timeout=3).read().decode()
            except Exception:
                time.sleep(1)
        ok(json.loads(body or '{}').get('ramdisk') == 1, 'from the CD without a disk: the web admin reports C: in memory', body[:300])
        env = dict(os.environ)
        env['NODE_PATH'] = subprocess.run(['npm', 'root', '-g'], capture_output=True, text=True).stdout.strip()
        r = subprocess.run(['node', os.path.join(top, 'tools', 'nodisk_ui_check.js'), out, 'http://127.0.0.1:%d' % port],
                           capture_output=True, text=True, env=env, timeout=180)
        with open(os.path.join(out, 'nodisk_ui.txt'), 'w') as f:
            f.write(r.stdout + r.stderr)
        ok(r.returncode == 0 and 'nodisk_ui_check:' in r.stdout, 'the setup page warns before setup (Chromium)', r.stdout[-400:])
    finally:
        with open(os.path.join(out, 'nodisk-cd-serial.log'), 'w') as f:
            f.write(vm.serial())
        vm.stop()

def ssh(port, user, pw, command, timeout=90):
    """one command in the Remote Shell (the Terminal's commands)"""
    import subprocess
    r = subprocess.run(['timeout', str(timeout), 'sshpass', '-p', pw, 'ssh', '-o', 'StrictHostKeyChecking=no',
                        '-o', 'UserKnownHostsFile=/dev/null', '-o', 'PubkeyAuthentication=no', '-o', 'LogLevel=ERROR',
                        '-p', str(port), user + '@127.0.0.1', command],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    return r.stdout.decode('utf-8', 'replace').replace('\r', '')


def desktop_update_boot(img, out):
    """the Desktop Edition: an update file installed with the Terminal's
    "update" command (over SSH, as an Administrator) and started with
    "restart" """
    import shutil, subprocess
    top = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    sys.path.insert(0, os.path.join(top, 'tools'))
    import mkupdate
    rd = lambda d, n: open(os.path.join(top, d, n), 'rb').read()
    sup = mkupdate.build('xp', VER, 'test', rd('build', 'boot.bin'), rd('build', 'stage2.bin'),
                         patched_kernel(os.path.join(top, 'build', 'kernel.bin')), rd('build', 'apps.pak'))
    bad = bytearray(sup)
    bad[len(bad) // 3] ^= 0x10
    tmp = tempfile.mkdtemp(prefix='du')
    files = {'update.sup': sup, 'bad.sup': bytes(bad)}
    srv = os.path.join(top, 'build-server')
    if os.path.exists(os.path.join(srv, 'kernel.bin')):
        files['server.sup'] = mkupdate.build('server', VER, 'test', rd('build-server', 'boot.bin'), rd('build-server', 'stage2.bin'),
                                             rd('build-server', 'kernel.bin'), rd('build-server', 'apps.pak'))
    for n, data in files.items():
        with open(os.path.join(tmp, n), 'wb') as f:
            f.write(data)
    uimg = os.path.join(out, 'update-desktop.img')
    shutil.copy(img, uimg)
    subprocess.run([sys.executable, os.path.join(top, 'tools', 'fatput.py'), uimg,
                    '--users', 'Oliver:secret:admin,Bob:bobpw:standard',
                    'system/services.cfg:"icmp=1\\nssh=1\\n"'] +
                   ['system/%s=%s' % (n, os.path.join(tmp, n)) for n in files],
                   check=True, stdout=subprocess.DEVNULL)
    port = 15530
    nic = 'user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:%d-:22' % port
    vm = VM(uimg, os.path.join(out, 'dupdate1'), nic_spec=nic)
    vm.start()
    try:
        vm.wait_serial(READY, 90)
        t0 = time.time()
        got = ''
        while time.time() - t0 < 120 and 'installed=' not in got:
            got = ssh(port, 'Oliver', 'secret', 'update check', 30)
            if 'installed=' not in got:
                time.sleep(2)
        ok('ok=1' in got and 'edition=xp' in got and 'build=test' in got and 'version=' + VER in got,
           'update check: the file is whole and for this edition', got)
        got = ssh(port, 'Bob', 'bobpw', 'update apply')
        ok('ok=0' in got and 'Administrator' in got, 'a Standard user cannot install an update', got)
        got = ssh(port, 'Oliver', 'secret', 'update check \\system\\bad.sup')
        ok('ok=0' in got and 'damaged' in got, 'a damaged update file is refused', got)
        if 'server.sup' in files:
            got = ssh(port, 'Oliver', 'secret', 'update apply \\system\\server.sup')
            ok('ok=0' in got and 'another edition' in got and '[update] installing' not in vm.serial(),
               "the Server edition's update file is refused (nothing written)", got)
        got = ssh(port, 'Oliver', 'secret', 'update apply')
        ok('ok=1' in got and 'The update is installed' in got, 'update apply installs it', got)
        ok('[update] installed SmolOS xp ' + VER in vm.serial(), 'the kernel log says so', vm.serial()[-400:])
        got = ssh(port, 'Oliver', 'secret', 'update check')
        ok('ok=0' in got, 'the installed file was removed', got)
        ssh(port, 'Oliver', 'secret', 'restart', 20)
        t0 = time.time()
        while vm.proc.poll() is None and time.time() - t0 < 90:
            time.sleep(0.3)
        ok(vm.proc.poll() is not None and '[power] the disk is idle: restarting' in vm.serial(),
           'restart: a clean restart', vm.serial()[-600:])
    finally:
        with open(os.path.join(out, 'dupdate1-serial.log'), 'w') as f:
            f.write(vm.serial())
        vm.stop()
    vm = VM(uimg, os.path.join(out, 'dupdate2'), nic_spec=nic)
    vm.start()
    try:
        vm.wait_serial(READY, 90)
        sl = vm.serial()
        ok('booting (BUILD ' in sl, 'the new kernel starts', sl[:300])
        ok('[pak] ' in sl and 'programs' in sl and 'corrupt' not in sl, 'the programs load', sl[:1500])
        ok('[users] 2 account' in sl, 'the accounts and files are still there', sl[:1500])
        got = ssh(port, 'Oliver', 'secret', 'ver', 60)
        ok('SmolOS' in got, 'the Terminal works after the update', got)
    finally:
        with open(os.path.join(out, 'dupdate2-serial.log'), 'w') as f:
            f.write(vm.serial())
        vm.stop()


def main():
    global DESKTOP, READY
    img, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    steps = (agent_boot, agent_off_boot, button_boot, serial_boot, noserial_boot, update_boot, iso_install_boot, nodisk_boot)
    if len(sys.argv) > 3 and sys.argv[3] == 'desktop':
        DESKTOP, READY = True, '[logon] Welcome screen'
        steps = (agent_boot, agent_off_boot, button_boot, desktop_update_boot)
    for step in steps:
        try:
            step(img, out)
        except Exception as e:  # a wait that never matched, a dead socket...
            ok(False, step.__name__, repr(e))
    lines.append('test_vm: %d passed, %d failed' % (passed, failed))
    print(lines[-1])
    with open(os.path.join(out, 'checks.txt'), 'w') as f:
        f.write('\n'.join(lines) + '\n')
    return 0 if failed == 0 else 1


if __name__ == '__main__':
    sys.exit(main())
