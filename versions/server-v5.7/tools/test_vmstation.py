#!/usr/bin/env python3
"""VM Station on the Server Edition (tools/test_vmstation.py).

    python3 tools/test_vmstation.py SERVER-IMG OUTDIR [--alpine DIR] [--quick]

The server runs with 4 cores, one kept free for virtual machines
(C:\\system\\cpu.cfg reserve=1), 2 GiB of memory and an AMD CPU model with
SVM and nested paging (QEMU's TCG: -cpu EPYC). From the serial console, as
an Administrator:
  - vm probe: SVM found, the probe guest runs, one core free for VMs;
  - the built-in test guests (vm tiny ...): one spins with interrupts off
    and vm stop still ends it; paging off is refused; a triple fault, code
    run from memory the guest does not have, a restart through port CF9 stop
    the VM, never the server; memory it does not have reads as all ones; a
    refused MSR is a #GP in the guest; CLGI/XSETBV are #UD, VMMCALL answers;
  - Linux (Alpine 3.24.2's netboot kernel and initramfs, pinned by SHA-256,
    downloaded once into --alpine DIR, never kept in the repository): a VM
    with 384 MiB, a 64 MiB disk (written with zeros first) and the bridged
    network: a shell on its console, a line typed into it answered, the disk
    seen by Linux, 1 MiB written to it read back the same (in the guest,
    and on the host from the disk file after the server stopped), DHCP from
    the network, a ping to the gateway and one to the server itself; the
    server's own web admin still answering; the VM stopped and deleted;
    the server's heap and log clean;
  - two more disks, files outside the VM's folder: read-only by default
    (Linux cannot write it, the file is the same after), read-write with
    ",rw"; the VM's MAC is random and kept in its vm.cfg; C1 control
    characters the guest writes (UTF-8 CSI, OSC) do not reach the console;
  - the web admin (tools/vm_ui_check.js): VM Station's Create..., the More
    menu's Settings..., Disks... and Delete..., a VM called "containers"
    refused; the log says who made, changed, started and deleted VMs.
--quick leaves Linux out. Writes OUTDIR/checks.txt (PASS / FAIL lines).
"""
import hashlib, os, re, shutil, subprocess, sys, tempfile, time, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_srv as T  # noqa: E402
from qemu_drive import VM  # noqa: E402
from test_vm import Tty  # noqa: E402
from fat32 import Fat32  # noqa: E402

ALPINE = 'http://dl-cdn.alpinelinux.org/alpine/v3.24/releases/x86_64/netboot-3.24.2/'
PINNED = {
    'vmlinuz-virt': '40f620bc8c93d952e57dd8dfc0f94fca1759d192a4fc4a260705d50ca378559c',
    'initramfs-virt': 'c990c63e4602aa84b92d7df54fd180cb0e56590d61b71221ba6d60e913d26357',
}
P_HTTP = 18650
P_HTTPS = 18651
P_FILES = 18091


def serve(d):
    """the Alpine files over HTTP for the server's fetch (10.0.2.2 is this host under QEMU's user network)"""
    import http.server, socketserver, threading

    class H(http.server.SimpleHTTPRequestHandler):
        def __init__(self, *a, **k):
            super().__init__(*a, directory=d, **k)

        def log_message(self, *a):
            pass
    srv = socketserver.ThreadingTCPServer(('0.0.0.0', P_FILES), H)
    srv.daemon_threads = True
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def alpine_files(d):
    os.makedirs(d, exist_ok=True)
    for name, want in PINNED.items():
        p = os.path.join(d, name)
        if not os.path.exists(p) or sha256(p) != want:
            print('fetching', ALPINE + name, flush=True)
            with urllib.request.urlopen(ALPINE + name, timeout=300) as r, open(p + '.part', 'wb') as f:
                shutil.copyfileobj(r, f)
            if sha256(p + '.part') != want:
                raise SystemExit('%s: not the pinned file (SHA-256 differs)' % name)
            os.replace(p + '.part', p)
    return {n: os.path.join(d, n) for n in PINNED}


def kv(text):
    return dict(l.strip().split('=', 1) for l in text.splitlines() if '=' in l)


def name_mac(name):
    """the MAC VM Station gave a VM from its name alone (VMs made before vm.cfg's mac=)"""
    h = 2166136261
    for ch in name.encode():
        h = ((h ^ ch) * 16777619) & 0xFFFFFFFF
    return '02:53:4d:%02x:%02x:%02x' % ((h >> 16) & 255, (h >> 8) & 255, h & 255)


def start_vm(img, out, name):
    sock = os.path.join(tempfile.mkdtemp(prefix='vs'), 'ttyS0.sock')
    vm = VM(img, os.path.join(out, name), serial_sock=sock, mem=2048, smp=4, extra=['-cpu', 'EPYC'],
            nic_spec='user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:%d-:5000,hostfwd=tcp:127.0.0.1:%d-:5001' % (P_HTTP, P_HTTPS))
    vm.start()
    t = Tty(sock)
    vm.wait_serial(T.READY, 400)
    return vm, t


def wait_state(sh, name, want, timeout):
    """the VM's `vm show` once its state is one of want (or at the timeout)"""
    end = time.time() + timeout
    while True:
        s = kv(sh.run('vm show ' + name, 60))
        if s.get('state') in want or time.time() > end:
            return s
        time.sleep(1)


class Console:
    """a VM's serial console, read from position 0 on"""

    def __init__(self, sh, name):
        self.sh, self.name, self.pos, self.text = sh, name, 0, ''

    def poll(self):
        # (one answer carries a piece: read until it has caught up)
        for _ in range(64):
            out = self.sh.run('vm console %s %d' % (self.name, self.pos), 60)
            got = kv(out)
            if 'pos' not in got or int(got['pos']) == self.pos:
                break
            self.pos = int(got['pos'])
            text = ''.join(l[5:] for l in out.splitlines() if l.startswith('text='))
            self.text += re.sub(r'\\(n|\\)', lambda m: '\n' if m.group(1) == 'n' else '\\', text)
        return self.text

    def wait(self, pattern, timeout, since=0):
        rx = re.compile(pattern)
        end = time.time() + timeout
        while True:
            m = rx.search(self.poll(), since)
            if m or time.time() > end:
                return m
            time.sleep(1)

    def cmd(self, line, pattern, timeout=120):
        """type a line into the guest's shell (exact bytes, as hex: the
        serial console takes 255 characters a line); the match of pattern in
        what follows"""
        since = len(self.poll())
        data = (line + '\r').encode()
        for i in range(0, len(data), 100):
            got = self.sh.run('vm type %s %s' % (self.name, data[i:i + 100].hex()), 60)
            if 'typed=' not in got:
                return None
        return self.wait(pattern, timeout, since)


def tiny(sh, name, timeout=60):
    """run a test guest; (its console, why it stopped)"""
    got = sh.run('vm tiny ' + name, 60)
    if 'starting' not in got:
        return got, 'did not start: ' + got.strip()
    s = wait_state(sh, 'tiny', ('stopped',), timeout)
    con = Console(sh, 'tiny').poll().strip()
    return con, s.get('why', '')


def no_svm(img, out):
    """a CPU without AMD-V (QEMU's default model): VM Station says so and starts nothing"""
    simg = os.path.join(out, 'nosvm.img')
    shutil.copy(img, simg)
    T.fatput(simg, '--users', 'Oliver:secret:admin', 'system/services.cfg:"icmp=1\\nwebadmin=1\\n"', 'system/cpu.cfg:"reserve=1\\n"')
    sock = os.path.join(tempfile.mkdtemp(prefix='vn'), 'ttyS0.sock')
    vm = VM(simg, os.path.join(out, 'nosvm'), serial_sock=sock, mem=1024, smp=3)
    vm.start()
    try:
        t = Tty(sock)
        vm.wait_serial(T.READY, 400)
        sh = T.Shell(t, 'Oliver', 'secret')
        p = kv(sh.run('vm probe', 60))
        T.ok(p.get('svm') == 'no' and 'AMD-V' in p.get('svm_text', '') and p.get('probe') == 'failed',
             'without AMD-V: vm probe says so (%s)' % p.get('svm_text'), p)
        got = sh.run('vm create x mem=64', 60)
        got2 = sh.run('vm start x', 60)
        T.ok("created 'x'" in got and 'cannot run here' in got2, 'without AMD-V: a VM can be made but not started', (got, got2))
        got = sh.run('vm tiny spin', 60)
        T.ok('cannot run here' in got, 'without AMD-V: the test guest does not start either', got)
        T.ok('deleted' in sh.run('vm delete x', 60) and 'SmolOS' in sh.run('ver'), 'the server goes on as before')
    finally:
        vm.stop()


def main():
    img, out = sys.argv[1], sys.argv[2]
    quick = '--quick' in sys.argv
    adir = sys.argv[sys.argv.index('--alpine') + 1] if '--alpine' in sys.argv else os.path.join(HERE, '.cache', 'alpine')
    os.makedirs(out, exist_ok=True)
    files = {} if quick else alpine_files(adir)
    no_svm(img, out)
    simg = os.path.join(out, 'vms.img')
    shutil.copy(img, simg)
    T.fatput(simg, '--users', 'Oliver:secret:admin', 'system/services.cfg:"icmp=1\\nwebadmin=1\\n"',
             'system/cpu.cfg:"reserve=1\\n"', 'system/grow-c:"yes\\n"')
    os.truncate(simg, 2 << 30)          # C: grows over the 2 GiB disk at the start (room for Create...'s 1 GiB disk)
    srv = serve(adir) if files else None
    vm, t = start_vm(simg, out, 'vms')
    try:
        T.ok('C: now fills' in vm.serial(), 'the first start grew C: over the 2 GiB disk',
             [l for l in vm.serial().splitlines() if 'C:' in l][-3:])
        sh = T.Shell(t, 'Oliver', 'secret')
        for name in files:              # the Alpine files onto C: with the server's own fetch
            pid = sh.start('fetch http://10.0.2.2:%d/%s C:\\Users\\Public\\%s' % (P_FILES, name, name))
            how, _ = sh.ended('fetch', pid, 600)
            T.ok(how == 'exited (0)', 'fetch %s onto C:' % name, how)
        cfg = kv(sh.run('cpu config'))
        T.ok(cfg.get('core3_mode') == 'reserved', 'cpu.cfg reserve=1: core 3 is kept free for virtual machines', cfg.get('core3_mode'))
        p = kv(sh.run('vm probe', 60))
        T.ok(p.get('svm') == 'yes' and p.get('probe') == 'passed', 'vm probe: AMD-V with nested paging, the probe guest ran', p)
        T.ok(p.get('reserved_cores') == '1' and p.get('free_core') == '3', 'vm probe: one core kept free (core 3)', p)

        # the test guests
        got = sh.run('vm tiny spin', 60)
        T.ok("starting 'tiny' on core 3" in got, 'vm tiny spin starts on core 3', got)
        con = Console(sh, 'tiny')
        T.ok(con.wait('S', 30) is not None, 'the spinning guest wrote on its console', con.text)
        time.sleep(2)
        s = kv(sh.run('vm show tiny'))
        busy = re.search(r'core 3 .*now: (\S+)', sh.run('cpu'))
        T.ok(s.get('state') == 'running' and busy and busy.group(1) == 'vm-tiny', 'it runs on core 3 (cpu: now vm-tiny)', (s.get('state'), busy and busy.group(1)))
        got = sh.run('vm stop tiny', 60)
        s = kv(sh.run('vm show tiny'))
        T.ok('stopped' in got and s.get('state') == 'stopped' and 'pulling the plug' in s.get('why', ''),
             'vm stop ends a guest that spins with interrupts off', (got, s.get('why')))
        expect = {
            'pgoff': (r'^P$', 'turned paging off'),
            'pgoff32': (r'^C$', 'turned paging off'),
            'triple': (r'^T$', 'triple fault'),
            'ifetch': (r'^F$', 'nested page fault'),
            'reset': (r'^Q$', 'restarted (port CF9)'),
            'mmio': (r'^MYYWW$', 'turned itself off'),
            'msr': (r'^RYZN$', 'turned itself off'),
            'clgi': (r'^LG$', 'turned itself off'),
            'xsetbv': (r'^VG$', 'turned itself off'),
            'vmmcall': (r'^KY$', 'turned itself off'),
            'invd': (r'^IY$', 'turned itself off'),
        }
        for name, (con_rx, why) in expect.items():
            c, w = tiny(sh, name)
            T.ok(re.search(con_rx, c) is not None and why in w, 'vm tiny %s: console %r, stopped: %s' % (name, c, w), (c, w))
        T.ok('deleted' in sh.run('vm delete tiny'), 'vm delete tiny')
        T.ok('SmolOS' in sh.run('ver'), 'the server still answers after the test guests')

        if files:
            got = sh.run('vm create alp mem=384 disk=64 net=on', 60)
            T.ok("created 'alp'" in got and 'making disk 1 (64 MiB)' in got, 'vm create alp (384 MiB, a 64 MiB disk, network)', got)
            t0 = time.time()
            s = wait_state(sh, 'alp', ('stopped',), 600)
            lg = sh.log_wait("'alp': disk 1", 60, 40)
            m = re.search(r"'alp': disk 1 \(64 MiB\) written with zeros in (\d+) s", lg)
            T.ok(m is not None and s.get('disk1_mib') == '64', 'its disk was written with zeros (%s s)' % (m.group(1) if m else '?'), (s, lg[-300:]))
            T.lines.append('INFO disk: 64 MiB of zeros in %.0f s' % (time.time() - t0))
            got = sh.run(r'vm set alp kernel=C:\Users\Public\vmlinuz-virt initrd=C:\Users\Public\initramfs-virt "cmdline=console=ttyS0 rdinit=/bin/sh"', 60)
            T.ok(got.strip() == 'saved', 'vm set alp kernel= initrd= cmdline=', got)
            # files outside the VM's folder as disks: read-only unless ",rw"
            for f in ('ro.img', 'rw.img'):
                sh.run(r'copy C:\Users\Public\initramfs-virt C:\Users\Public\%s' % f, 120)
            got = sh.run(r'vm set alp disk2=C:\Users\Public\ro.img "disk3=C:\Users\Public\rw.img,rw"', 60)
            s = kv(sh.run('vm show alp'))
            T.ok(got.strip() == 'saved' and (s.get('disk1_ro'), s.get('disk2_ro'), s.get('disk3_ro')) == ('0', '1', '0'),
                 'a disk file outside the VM\'s folder is read-only (disk 2) unless ",rw" (disk 3); its own disk is read-write', (got, s))
            mac, cfg = s.get('mac', ''), sh.run(r'type C:\system\vms\alp\vm.cfg', 60)
            T.ok(re.search(r'^mac=%s$' % re.escape(mac), cfg, re.M) is not None and mac != name_mac('alp'),
                 'a new VM has a random MAC (%s, not the one of its name), kept in its vm.cfg' % mac, cfg)
            got = sh.run('vm start alp', 60)
            T.ok("starting 'alp' on core 3" in got, 'vm start alp', got)
            con = Console(sh, 'alp')
            t0 = time.time()
            m = con.wait(r'~ # |/ # ', 400)
            T.ok(m is not None, 'Linux started to a shell on the VM\'s console (%.0f s)' % (time.time() - t0), con.text[-800:])
            if m:
                con.cmd('/bin/busybox --install -s /bin', r'# ', 60)
                con.cmd('mount -t proc p /proc; mount -t sysfs s /sys; mount -t devtmpfs d /dev', r'# ', 60)
                con.cmd('modprobe virtio_blk; modprobe virtio_net; sleep 2; echo MODS-DONE', r'MODS-DONE\n', 120)
                m = con.cmd('echo SUM-$((6*7))', r'SUM-(\d+)', 60)
                T.ok(m is not None and m.group(1) == '42', 'a line typed into the VM is answered (SUM-42)', con.text[-300:])
                # UTF-8's CSI and OSC (C2 9B, C2 9D) could work a terminal: left out; a euro sign stays
                m = con.cmd(r"printf 'C%s-\302\233-\302\235-\342\202\254-%s\n' 1 END", r'C1-([^\n]*?)-([^\n]*?)-([^\n]*?)-END', 60)
                T.ok(m is not None and m.group(1) == '' and m.group(2) == '' and m.group(3) != '',
                     'C1 control characters from the guest do not reach the console; other UTF-8 does', m and m.groups())
                m = con.cmd("cat /sys/block/vdb/ro /sys/block/vdc/ro | tr '\\n' ' ' | sed 's/^/RO-/'", r'RO-(\d) (\d)', 60)
                w1 = con.cmd('dd if=/dev/zero of=/dev/vdb bs=512 count=1 conv=fsync 2>/dev/null; echo WR-$?', r'WR-(\d+)', 60)
                w2 = con.cmd('printf SMOLOS-RW-OK | dd of=/dev/vdc bs=512 count=1 conv=sync,fsync 2>/dev/null; echo WW-$?', r'WW-(\d+)', 60)
                T.ok(m is not None and m.groups() == ('1', '0') and w1 is not None and w1.group(1) != '0' and w2 is not None and w2.group(1) == '0',
                     'Linux sees disk 2 read-only (a write fails) and disk 3 read-write', con.text[-400:])
                m = con.cmd('cat /sys/block/vda/size', r'\n(\d+)\s', 60)
                T.ok(m is not None and m.group(1) == '131072', 'Linux sees the 64 MiB disk (vda, 131072 sectors)', con.text[-300:])
                m = con.cmd('head -c 1048576 /dev/vda | md5sum', r'([0-9a-f]{32})', 120)
                T.ok(m is not None and m.group(1) == hashlib.md5(bytes(1 << 20)).hexdigest(), 'the new disk reads as zeros', con.text[-300:])
                con.cmd('mkdir -p /tmp; dd if=/dev/urandom of=/tmp/r bs=1024 count=1024 2>/dev/null; md5sum /tmp/r | sed s/^/W-/', r'W-([0-9a-f]{32})', 120)
                w = re.findall(r'W-([0-9a-f]{32})', con.text)
                con.cmd('dd if=/tmp/r of=/dev/vda bs=1024 seek=4096 conv=fsync 2>/dev/null; echo 3 > /proc/sys/vm/drop_caches; '
                        'dd if=/dev/vda bs=1024 count=1024 skip=4096 2>/dev/null | md5sum | sed s/^/R-/', r'R-([0-9a-f]{32})', 180)
                r = re.findall(r'R-([0-9a-f]{32})', con.text)
                T.ok(w and r and w[-1] == r[-1], '1 MiB written to the disk reads back the same', (w[-1:], r[-1:]))
                written = w[-1] if w else ''
                T.ok("'alp': disk 1 (64 MiB): its sectors read and written directly" in sh.log(400),
                     'the disk\'s sectors are read and written directly (not through the file system)')
                # rough speeds of the VM's disk: 16 MiB at 8 MiB on, written with a flush, then read
                m = con.cmd('t0=$(date +%s); dd if=/dev/zero of=/dev/vda bs=1M count=16 seek=8 conv=fsync 2>/dev/null; t1=$(date +%s); '
                            'echo 3 > /proc/sys/vm/drop_caches; dd if=/dev/vda of=/dev/null bs=1M count=16 skip=8 2>/dev/null; t2=$(date +%s); '
                            'echo SP-$((t1-t0))-$((t2-t1))', r'SP-(\d+)-(\d+)', 900)
                T.lines.append('INFO the VM\'s disk: 16 MiB written in %s s, read in %s s' % (m.group(1), m.group(2)) if m else 'INFO the VM\'s disk: no speed measured')
                print(T.lines[-1], flush=True)
                # its disk file is pinned while it runs (vfs.c): overwriting it is refused
                got = sh.run(r'copy C:\Users\Public\vmlinuz-virt C:\system\vms\alp\disk1.img', 60)
                T.ok('copied' not in got, 'while the VM runs its disk file cannot be overwritten (%s)' % got.strip()[:60], got)
                m = con.cmd('ip link set eth0 up; udhcpc -i eth0 -n -q -t 8 2>&1 | tail -2; ip -4 addr show eth0 | grep inet | sed s/^/IP-/',
                            r'IP-\s*inet (\d+\.\d+\.\d+\.\d+)', 240)
                T.ok(m is not None and m.group(1).startswith('10.0.2.'), 'the VM got an address by DHCP through the bridge (%s)' % (m.group(1) if m else '-'), con.text[-500:])
                m = con.cmd('ping -c 2 10.0.2.2 | grep received | sed s/^/PG-/', r'PG-(\d+) packets transmitted, (\d+) (?:packets )?received', 120)
                T.ok(m is not None and int(m.group(2)) >= 1, 'the VM pings the gateway', con.text[-300:])
                sip = kv(sh.run('net config')).get('ip', '10.0.2.15')
                m = con.cmd('ping -c 2 %s | grep received | sed s/^/PS-/' % sip, r'PS-(\d+) packets transmitted, (\d+) (?:packets )?received', 120)
                T.ok(m is not None and int(m.group(2)) >= 1, 'the VM pings the server itself (%s)' % sip, con.text[-300:])
                try:
                    st = urllib.request.urlopen('http://127.0.0.1:%d/webapi/state' % P_HTTP, timeout=30).status
                except Exception as e:
                    st = str(e)
                T.ok(st == 200, "the server's web admin still answers while the VM uses the network", st)
                stat = sh.run('vm stat alp')
                T.lines.append('INFO ' + stat.strip().replace('\n', ' | '))
                # the web admin: Package Center > VM Station, the list, the console (a line typed there runs in the VM)
                node = shutil.which('node')
                if node:
                    root = subprocess.run(['npm', 'root', '-g'], stdout=subprocess.PIPE, text=True).stdout.strip()
                    r = subprocess.run([node, os.path.join(HERE, 'vm_ui_check.js'), out, 'https://127.0.0.1:%d' % P_HTTPS, 'Oliver', 'secret', 'alp'],
                                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=1800, env=dict(os.environ, NODE_PATH=root))
                    open(os.path.join(out, 'ui.txt'), 'w').write(r.stdout)
                    last = r.stdout.strip().splitlines()[-1:] or ['']
                    T.ok(r.returncode == 0, 'the web admin: VM Station (Create..., Settings..., Disks..., Delete...), a VM\'s console, Container Manager (%s)' % last[0],
                         [l for l in r.stdout.splitlines() if 'FAIL' in l][:5])
                    lg = sh.log(1500)
                    want = ["'Oliver' created 'alp' (384 MiB)", "'Oliver' changed 'alp': kernel initrd cmdline", "'Oliver' changed 'alp': disk2 disk3",
                            "'Oliver' started 'alp'", "'Oliver' stopped 'alp'", "'Oliver' created 'uivm' (256 MiB)", "'Oliver' changed 'uivm': mem",
                            "'Oliver' started 'uivm'", "'Oliver' stopped 'uivm'", "'Oliver' added disk 2 (16 MiB) to 'uivm'",
                            "'Oliver' removed disk 2 of 'uivm' (its file deleted)", "'Oliver' deleted 'uivm' and its folder"]
                    T.ok(all(w in lg for w in want), 'the log says who made, changed, started, stopped and deleted which VM',
                         [w for w in want if w not in lg])
                con.cmd('poweroff -f', r'$^', 5)
                s = wait_state(sh, 'alp', ('stopped',), 60)
                if s.get('state') != 'stopped':
                    sh.run('vm stop alp', 60)
                    s = wait_state(sh, 'alp', ('stopped',), 30)
                T.ok(s.get('state') == 'stopped', 'the VM stopped (%s)' % s.get('why'), s)
            else:
                written = ''
                sh.run('vm stop alp', 60)
            open(os.path.join(out, 'alp-console.txt'), 'w').write(con.text)
        heap = sh.run('heap check', 60)
        T.ok(re.search(r'heap check: 0 fault', heap) is not None, 'the kernel heap is intact', heap)
        log = sh.log(3000) + vm.serial()
        bad = [l for l in log.splitlines() if 'KERNEL PANIC' in l or '[mm] BUG' in l or '[net] BUG' in l or '[kheap] FAULT' in l
               or '[kheap] CHECK' in l or 'fault inside a syscall' in l or ('[exception]' in l and 'CS=0x8' in l)]
        T.ok(not bad, 'no kernel fault in the log', bad[:5])
        sh.run('shutdown', 30)
        end = time.time() + 90
        while vm.proc.poll() is None and time.time() < end:
            time.sleep(1)
    finally:
        vm.stop()
        if srv:
            srv.shutdown()
    if files and written:
        # the disk file on C:, read on the host: the 1 MiB at 4 MiB is what the guest wrote
        with open(simg, 'rb') as fh:
            fs = Fat32(fh, 6144)                                              # (C: starts at LBA 6144)
            data = fs.read_file('system/vms/alp/disk1.img')
            ro, rw = fs.read_file('Users/Public/ro.img'), fs.read_file('Users/Public/rw.img')
        T.ok(len(data) == 64 << 20 and hashlib.md5(data[4 << 20:5 << 20]).hexdigest() == written,
             'on the host: the disk file holds what the guest wrote, at the place it wrote it', (len(data), written))
        T.ok(ro == open(files['initramfs-virt'], 'rb').read() and rw.startswith(b'SMOLOS-RW-OK'),
             'on the host: the read-only disk\'s file is unchanged, the read-write one has what the guest wrote', (len(ro), rw[:16]))
    with open(os.path.join(out, 'checks.txt'), 'w') as f:
        f.write('\n'.join(T.lines) + '\n')
    print('%d passed, %d failed' % (T.passed, T.failed))
    return 1 if T.failed else 0


if __name__ == '__main__':
    sys.exit(main())
