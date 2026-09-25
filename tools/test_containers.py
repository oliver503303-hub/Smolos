#!/usr/bin/env python3
"""Container Manager on the Server Edition (tools/test_containers.py).

    python3 tools/test_containers.py SERVER-IMG OUTDIR [--alpine DIR]

The server runs with 4 cores (one kept free for virtual machines), 3 GiB
of memory and -cpu EPYC (SVM with nested paging under QEMU's TCG), on a
2 GiB disk. From its serial console, as an Administrator, the steps the web
admin's Container Manager takes:
  - `vm containers`: the two Alpine files are missing; they are fetched
    with the server's own `fetch` program (from a small HTTP server on this
    host serving the pinned files: the Alpine mirror's own files are the
    same ones) and then check out against the pinned SHA-256; a file with
    other contents is refused;
  - `vm containers create mem=1024 disk=1024`: the VM, its settings (the
    second initrd) and its data disk; `vm start containers`;
  - the agent on the VM's COM2 answers READY once Docker runs (the first
    start downloads Alpine's modules and Docker over the internet: the
    guest needs it), then info, a pull of nginx:alpine, a container with
    a port (port 18081 of this host is forwarded to the VM's port 8080 and
    answers with nginx's page), ps, logs, stop, rm, rmi;
  - the VM stopped and started again: Docker comes from the data disk's
    cache, the image is still there;
  - the server's heap and log clean.
Writes OUTDIR/checks.txt (PASS / FAIL / INFO lines).
"""
import base64, http.server, os, re, shutil, socketserver, subprocess, sys, tempfile, threading, time, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_srv as T  # noqa: E402
import test_vmstation as VS  # noqa: E402
from qemu_drive import VM  # noqa: E402
from test_vm import Tty  # noqa: E402

P_HTTP, P_HTTPS, P_WEB, P_FILES = 18650, 18651, 18081, 18090
VM_IP = '10.0.2.16'           # slirp's DHCP hands out .15 (the server), then .16 (the VM)


def serve(d):
    class H(http.server.SimpleHTTPRequestHandler):
        def __init__(self, *a, **k):
            super().__init__(*a, directory=d, **k)

        def log_message(self, *a):
            pass
    srv = socketserver.ThreadingTCPServer(('0.0.0.0', P_FILES), H)
    srv.daemon_threads = True
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


class Agent:
    """requests to the Container Manager agent through `vm agenttype` / `vm agent`"""

    def __init__(self, sh):
        self.sh, self.pos, self.part, self.seq, self.got, self.ready = sh, 0, '', 1000, {}, ''

    def read(self):
        out = self.sh.run('vm agent containers %d' % self.pos, 60)
        kv = VS.kv(out)
        if 'pos' not in kv:
            return
        self.pos = int(kv['pos'])
        text = ''.join(l[5:] for l in out.splitlines() if l.startswith('text='))
        text = re.sub(r'\\(n|\\)', lambda m: '\n' if m.group(1) == 'n' else '\\', text)
        lines = (self.part + text).split('\n')
        self.part = lines.pop()
        for l in lines:
            m = re.match(r'^(\d+) (READY|OUT|END) ?(.*)$', l.strip())
            if not m:
                continue
            if m.group(2) == 'READY':
                self.ready = m.group(3) or '?'
            elif m.group(2) == 'OUT':
                self.got.setdefault(m.group(1), {})['out'] = base64.b64decode(m.group(3) or '').decode('utf-8', 'replace')
            else:
                self.got.setdefault(m.group(1), {})['rc'] = int(m.group(3))

    def wait_ready(self, timeout):
        end = time.time() + timeout
        while not self.ready and time.time() < end:
            self.read()
            time.sleep(3)
        return self.ready

    def ask(self, cmd, args=(), timeout=120):
        self.seq += 1
        i = str(self.seq)
        line = ' '.join([i, cmd] + [base64.b64encode(a.encode()).decode() if a else '-' for a in args]) + '\n'   # ('-': empty)
        data = line.encode()
        for k in range(0, len(data), 100):
            got = self.sh.run('vm agenttype containers %s' % data[k:k + 100].hex(), 60)
            if 'typed=' not in got:
                return -1, got
        end = time.time() + timeout
        while time.time() < end:
            self.read()
            r = self.got.get(i)
            if r and 'rc' in r:
                return r['rc'], r.get('out', '')
            time.sleep(1.5)
        return -1, 'no answer in %d s' % timeout


def main():
    img, out = sys.argv[1], sys.argv[2]
    adir = sys.argv[sys.argv.index('--alpine') + 1] if '--alpine' in sys.argv else os.path.join(HERE, '.cache', 'alpine')
    os.makedirs(out, exist_ok=True)
    files = VS.alpine_files(adir)
    srv = serve(adir)
    bad = os.path.join(tempfile.mkdtemp(prefix='ctb'), 'vmlinuz-virt')
    with open(bad, 'wb') as f:
        f.write(open(files['vmlinuz-virt'], 'rb').read()[:-1] + b'X')      # one byte differs
    shutil.copy(bad, os.path.join(adir, 'bad-vmlinuz'))
    simg = os.path.join(out, 'ct.img')
    shutil.copy(img, simg)
    T.fatput(simg, '--users', 'Oliver:secret:admin', 'system/services.cfg:"icmp=1\\nwebadmin=1\\n"',
             'system/cpu.cfg:"reserve=1\\n"', 'system/grow-c:"yes\\n"')
    os.truncate(simg, 2 << 30)
    sock = os.path.join(tempfile.mkdtemp(prefix='ct'), 'ttyS0.sock')
    nic = ('user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:%d-:5000,hostfwd=tcp:127.0.0.1:%d-:5001,hostfwd=tcp:127.0.0.1:%d-%s:8080'
           % (P_HTTP, P_HTTPS, P_WEB, VM_IP))
    vm = VM(simg, os.path.join(out, 'vm'), serial_sock=sock, mem=3072, smp=4, extra=['-cpu', 'EPYC'], nic_spec=nic)
    vm.start()
    try:
        t = Tty(sock)
        vm.wait_serial(T.READY, 500)
        sh = T.Shell(t, 'Oliver', 'secret')
        st = VS.kv(sh.run('vm containers', 120))
        T.ok(st.get('kernel') == 'missing' and st.get('initrd') == 'missing' and st.get('vm') == 'no',
             'vm containers: nothing there yet', st)
        T.ok(st.get('kernel_url', '').startswith('http://dl-cdn.alpinelinux.org/alpine/v3.24/releases/x86_64/netboot-3.24.2/'),
             'the files come from Alpine 3.24.2\'s netboot folder', st.get('kernel_url'))
        # a file with other contents is refused
        pid = sh.start('fetch http://10.0.2.2:%d/bad-vmlinuz C:\\system\\vms\\containers\\vmlinuz-virt' % P_FILES)
        sh.ended('fetch', pid, 300)
        st = VS.kv(sh.run('vm containers', 120))
        T.ok(st.get('kernel') == 'bad', 'a kernel file with one byte changed is refused (not the pinned SHA-256)', st.get('kernel'))
        got = sh.run('vm containers create mem=1024 disk=1024', 60)
        T.ok('cannot create it' in got, 'vm containers create refuses without the right files', got)
        t0 = time.time()
        for name in ('vmlinuz-virt', 'initramfs-virt'):
            pid = sh.start('fetch http://10.0.2.2:%d/%s C:\\system\\vms\\containers\\%s' % (P_FILES, name, name))
            how, _ = sh.ended('fetch', pid, 900)
        st = VS.kv(sh.run('vm containers', 120))
        T.ok(st.get('kernel') == 'ok' and st.get('initrd') == 'ok', 'fetched with the server\'s own fetch: both match the pinned SHA-256 (%.0f s)' % (time.time() - t0), st)
        got = sh.run('vm containers create mem=1024 disk=1024', 60)
        T.ok("created 'containers'" in got, 'vm containers create (1024 MiB, a 1 GiB data disk)', got)
        s = VS.wait_state(sh, 'containers', ('stopped',), 1800)
        m = re.search(r"'containers': disk 1 \(1024 MiB\) written with zeros in (\d+) s", sh.log(60))
        T.ok(s.get('disk1_mib') == '1024' and m is not None, 'its 1 GiB data disk was written with zeros (%s s)' % (m.group(1) if m else '?'), s)
        T.ok(s.get('autostart') == '1' and 'apkovl=/smolos/containers.apkovl.tar.gz' in s.get('cmdline', ''),
             'it starts with the server, with Container Manager\'s settings', s.get('cmdline'))
        got = sh.run('vm start containers', 60)
        T.ok("starting 'containers'" in got, 'vm start containers', got)
        ag = Agent(sh)
        t0 = time.time()
        ready = ag.wait_ready(2400)
        # (READY carries Docker's version: empty when Docker did not start)
        T.ok(bool(ready) and ready != '?', 'the agent answers READY: Docker %s runs (first start: %.0f s)' % (ready or '-', time.time() - t0), ready)
        con = VS.Console(sh, 'containers')
        open(os.path.join(out, 'console-1.txt'), 'w').write(con.poll())
        if ready:
            rc, o = ag.ask('info', timeout=120)
            info = VS.kv(o)
            T.ok(rc == 0 and info.get('ip', '').startswith('10.0.2.'), 'info: the VM\'s address %s, its data disk %s KiB' % (info.get('ip'), info.get('disk_kib')), (rc, o))
            t0 = time.time()
            rc, o = ag.ask('pull', ['nginx:alpine'], timeout=1800)
            if rc == 0:
                T.ok(True, 'pull nginx:alpine from Docker Hub (%.0f s)' % (time.time() - t0))
            elif re.search(r'x509|certificate|tls', o, re.I):
                # this sandbox re-signs HTTPS: Docker Hub cannot be reached from a guest here.
                # The image comes as a `docker save` file on C: set as the VM's disk 2 instead
                T.lines.append('INFO pull from Docker Hub refused by this test host\'s HTTPS proxy (%s): the image is loaded from a file' % o.strip()[-160:])
                tar = os.path.join(adir, '..', 'images', 'nginx-alpine.tar')
                if not os.path.exists(tar):
                    subprocess.run([sys.executable, os.path.join(HERE, 'docker_image_tar.py'), 'library/nginx', 'alpine', tar], check=True,
                                   env=dict(os.environ, SSL_CERT_FILE=os.environ.get('SSL_CERT_FILE', '/root/.ccr/ca-bundle.crt')))
                shutil.copy(tar, os.path.join(adir, 'nginx-alpine.tar'))
                pid = sh.start('fetch http://10.0.2.2:%d/nginx-alpine.tar C:\\Users\\Public\\nginx-alpine.tar' % P_FILES)
                sh.ended('fetch', pid, 900)
                sh.run('vm stop containers', 60)
                VS.wait_state(sh, 'containers', ('stopped',), 60)
                got = sh.run(r'vm set containers disk2=C:\Users\Public\nginx-alpine.tar', 60)
                T.ok(got.strip() == 'saved', 'an image file (docker save) set as the containers VM\'s disk 2', got)
                sh.run('vm start containers', 60)
                ag = Agent(sh)
                t0 = time.time()
                r2 = ag.wait_ready(1800)
                T.ok(bool(r2) and r2 != '?', 'the VM started again with it, Docker %s runs (%.0f s)' % (r2 or '-', time.time() - t0), r2)
                rc, o = ag.ask('images', timeout=120)
                T.ok(rc == 0 and 'nginx:alpine' in o, 'its start loaded nginx:alpine from disk 2', o)
            else:
                T.ok(False, 'pull nginx:alpine from Docker Hub', o[-300:])
            rc, o = ag.ask('run', ['web', 'nginx:alpine', '8080:80', 'SMOLOS=yes'], timeout=600)
            T.ok(rc == 0 and re.search(r'[0-9a-f]{64}', o) is not None, 'run web nginx:alpine with port 8080:80', o[-300:])
            page = ''
            for _ in range(60):
                try:
                    page = urllib.request.urlopen('http://127.0.0.1:%d/' % P_WEB, timeout=10).read().decode('utf-8', 'replace')
                    break
                except Exception as e:
                    page = str(e)
                    time.sleep(3)
            T.ok('Welcome to nginx' in page, 'the container answers on the VM\'s port 8080 (nginx\'s page)', page[:200])
            rc, o = ag.ask('ps', timeout=120)
            T.ok(rc == 0 and re.search(r'\|web\|nginx:alpine\|running\|', o) is not None, 'ps lists web, running', o)
            node = shutil.which('node')
            if node:                   # the web admin's Container Manager with the container running
                root = subprocess.run(['npm', 'root', '-g'], stdout=subprocess.PIPE, text=True).stdout.strip()
                r = subprocess.run([node, os.path.join(HERE, 'vm_ui_check.js'), out, 'https://127.0.0.1:%d' % P_HTTPS, 'Oliver', 'secret',
                                    'containers', '--containers', 'web'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                   timeout=900, env=dict(os.environ, NODE_PATH=root))
                open(os.path.join(out, 'ui.txt'), 'w').write(r.stdout)
                T.ok(r.returncode == 0, 'the web admin: Container Manager lists web running, its images (%s)' % (r.stdout.strip().splitlines()[-1:] or [''])[0],
                     [l for l in r.stdout.splitlines() if 'FAIL' in l][:5])
            rc, o = ag.ask('logs', ['web'], timeout=120)
            T.ok(rc == 0 and 'GET / HTTP' in o, 'logs web shows the request', o[-300:])
            rc, o = ag.ask('run', ['bad', '--privileged', '', ''], timeout=60)
            T.ok(rc != 0 and 'refused' in o, 'the agent refuses an option passed as an image name', (rc, o))
            rc, o = ag.ask('stop', ['web'], timeout=300)
            T.ok(rc == 0, 'stop web', o)
            # the VM again, without disk 2: Docker from the data disk's cache, the image kept there
            sh.run('vm stop containers', 60)
            VS.wait_state(sh, 'containers', ('stopped',), 60)
            sh.run('vm set containers disk2=', 60)
            sh.run('vm start containers', 60)
            ag = Agent(sh)
            t0 = time.time()
            ready = ag.wait_ready(1800)
            T.ok(bool(ready) and ready != '?', 'after a restart the agent is ready again, Docker %s runs (%.0f s)' % (ready or '-', time.time() - t0), ready)
            if ready:
                rc, o = ag.ask('images', timeout=120)
                T.ok(rc == 0 and 'nginx:alpine' in o, 'the image is still on the data disk', o)
                rc, o = ag.ask('rm', ['web'], timeout=300)
                T.ok(rc == 0, 'rm web', o)
                rc, o = ag.ask('rmi', ['nginx:alpine'], timeout=300)
                T.ok(rc == 0, 'rmi nginx:alpine', o[-200:])
            open(os.path.join(out, 'console-2.txt'), 'w').write(VS.Console(sh, 'containers').poll())
        T.lines.append('INFO ' + sh.run('vm stat containers').strip().replace('\n', ' | '))
        got = sh.run('vm shutdown containers', 60)
        s = VS.wait_state(sh, 'containers', ('stopped',), 120)
        T.ok('shutting down' in got and s.get('state') == 'stopped' and 'turned itself off' in s.get('why', ''),
             'vm shutdown containers: its agent powers it off cleanly (%s)' % s.get('why'), (got, s.get('why')))
        if s.get('state') != 'stopped':
            sh.run('vm stop containers', 60)
        heap = sh.run('heap check', 60)
        T.ok(re.search(r'heap check: 0 fault', heap) is not None, 'the kernel heap is intact', heap)
        log = sh.log(3000) + vm.serial()
        badl = [l for l in log.splitlines() if 'KERNEL PANIC' in l or '[mm] BUG' in l or '[net] BUG' in l or '[kheap] FAULT' in l
                or '[kheap] CHECK' in l or 'fault inside a syscall' in l or ('[exception]' in l and 'CS=0x8' in l)]
        T.ok(not badl, 'no kernel fault in the log', badl[:5])
    finally:
        vm.stop()
        srv.shutdown()
    with open(os.path.join(out, 'checks.txt'), 'w') as f:
        f.write('\n'.join(T.lines) + '\n')
    print('%d passed, %d failed' % (T.passed, T.failed))
    return 1 if T.failed else 0


if __name__ == '__main__':
    sys.exit(main())
