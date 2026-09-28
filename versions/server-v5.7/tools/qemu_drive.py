#!/usr/bin/env python3
"""Headless QEMU driver for SmolOS (tools/qemu_drive.py).

Example:  python3 tools/qemu_drive.py build/smolos.img /tmp/smolos-run tools/qemu_smoke.txt

Boots an image with a QMP socket, serial to a log file, no display.
Provides screendump (PPM -> PNG), send-key, mouse move/click helpers.

Usage as a library:
    from qemu_drive import VM
    vm = VM("build/smolos.img", "out")
    vm.start(); vm.wait_serial("login", 60) ...

Usage as CLI:
    qemu_drive.py IMG OUTDIR script.txt
script lines:
    wait <substr> <timeout>      wait for substring in serial log
    mark                         remember the serial log length
    waitmark <substr> <timeout>  wait for substring after the last mark
    sleep <sec>
    key <qkey>[,<qkey>...]       e.g. key ret / key shift-a / key esc
    type <text>                  types ASCII text (letters, digits, space, punctuation)
    home                         park the cursor at (0,0) (PS/2 relative mouse; do this first)
    move <x> <y>                 move the tracked PS/2 cursor to absolute screen coords
    click [left|right]
    dblclick
    host <cmd>                   run a host shell command in the outdir (output in host.log)
    shot <name>                  screenshot -> OUTDIR/<name>.png
    regs                         dump registers
    qmp <command>                a QMP command without arguments (system_powerdown = the power button)
    waitexit <sec>               the guest must turn the VM off within that time (ends the script)
"""
import json, os, socket, subprocess, sys, tempfile, time

SCRATCH = os.path.dirname(os.path.abspath(__file__))

QKEY = {
    ' ': 'spc', '\n': 'ret', '\t': 'tab', '-': 'minus', '=': 'equal',
    '[': 'bracket_left', ']': 'bracket_right', ';': 'semicolon',
    "'": 'apostrophe', '`': 'grave_accent', '\\': 'backslash',
    ',': 'comma', '.': 'dot', '/': 'slash',
}
SHIFTED = {
    '!': '1', '@': '2', '#': '3', '$': '4', '%': '5', '^': '6', '&': '7',
    '*': '8', '(': '9', ')': '0', '_': 'minus', '+': 'equal',
    '{': 'bracket_left', '}': 'bracket_right', ':': 'semicolon',
    '"': 'apostrophe', '~': 'grave_accent', '|': 'backslash',
    '<': 'comma', '>': 'dot', '?': 'slash',
}


def ppm_to_png(ppm, png):
    from PIL import Image
    Image.open(ppm).save(png)


class VM:
    def __init__(self, img, outdir, mem=1024, nic=True, extra=None, nic_spec=None, serial_sock=None, serial_none=False, smp=None,
                 disk_bus=None, disks=None):
        self.img = img
        # v5.7: the bus of the disk: ide (as before), sata (an AHCI adapter
        # on the pc machine, as Proxmox's SATA disks) or q35 (the q35
        # machine: its disks and CD drive on its own AHCI adapter); else
        # SMOLOS_DISK_BUS in the environment, so every test script can run
        # on SATA. disks: more disks, paths (on the same bus)
        self.disk_bus = disk_bus or os.environ.get('SMOLOS_DISK_BUS') or 'ide'
        if self.disk_bus not in ('ide', 'sata', 'q35'):
            raise ValueError('disk bus: ide, sata or q35')
        self.disks = list(disks or [])
        # v5.6: the number of virtual cores: smp=N, else SMOLOS_SMP=N in the
        # environment (so every test script can run at N cores), else 1.
        # With more than one QEMU's multi-threaded TCG runs them in
        # parallel on the host's cores.
        self.smp = int(smp if smp is not None else (os.environ.get('SMOLOS_SMP') or 1))
        self.outdir = outdir
        os.makedirs(outdir, exist_ok=True)
        # AF_UNIX paths are limited to ~107 bytes: keep the socket in a
        # short temporary folder, not in (a possibly long) outdir
        self.qmp_dir = tempfile.mkdtemp(prefix='sq')
        self.qmp_path = os.path.join(self.qmp_dir, 'qmp.sock')
        self.serial_path = os.path.join(outdir, 'serial.log')
        self.mem = mem
        self.nic = nic
        self.nic_spec = nic_spec or 'user,model=virtio-net-pci'
        self.extra = extra or []
        # v5.5: COM1 on a unix socket (the serial console test types into
        # it); what the guest writes still lands in serial.log
        self.serial_sock = serial_sock
        self.serial_none = serial_none     # no COM1 at all (a Proxmox VM without a serial port)
        self.proc = None
        self.sock = None
        self.buf = b''
        # SmolOS only speaks PS/2 relative mouse; we track the guest
        # cursor ourselves (it starts centred and clamps to the screen).
        self.mx, self.my = 512, 384
        self.scr_w, self.scr_h = 1024, 768

    def disk_args(self):
        # the image first (v5.5: None = no hard disk), then the others
        imgs = ([] if self.img is None else [self.img]) + self.disks
        if self.disk_bus == 'ide':
            return sum((['-drive', f'format=raw,file={p},if=ide,index={i if i < 2 else i + 1}'] for i, p in enumerate(imgs)), [])
        a = ['-machine', 'q35'] if self.disk_bus == 'q35' else ['-device', 'ahci,id=ahci']
        port = lambda i: f'ide.{i if i < 2 else i + 1}' if self.disk_bus == 'q35' else f'ahci.{i}'   # (q35: port 2 is the CD's)
        for i, p in enumerate(imgs):
            a += ['-drive', f'format=raw,file={p},if=none,id=hd{i}', '-device', f'ide-hd,drive=hd{i},bus={port(i)}']
        return a

    def start(self):
        for p in (self.qmp_path,):
            if os.path.exists(p):
                os.unlink(p)
        cmd = ['qemu-system-x86_64'] + self.disk_args() + [
               '-m', str(self.mem),
               ] + (['-smp', str(self.smp), '-accel', 'tcg,thread=multi'] if self.smp > 1 else []) + [
               '-display', 'none', '-vga', 'std',
               ] + (['-serial', 'none'] if self.serial_none else
                    ['-chardev', f'socket,id=ser0,path={self.serial_sock},server=on,wait=off,logfile={self.serial_path}',
                     '-serial', 'chardev:ser0'] if self.serial_sock else ['-serial', f'file:{self.serial_path}']) + [
               '-qmp', f'unix:{self.qmp_path},server,nowait',
               '-rtc', 'base=localtime',
               '-no-reboot',
               ] + self.extra
        if self.nic:
            cmd += ['-nic', self.nic_spec]
        self.proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL,
                                     stderr=open(os.path.join(self.outdir, 'qemu.err'), 'w'))
        for _ in range(600):             # up to 30 s: slow when several VMs start at once
            if os.path.exists(self.qmp_path):
                break
            time.sleep(0.05)
        # the socket file appears a moment before QEMU listens on it
        # (seen with several VMs starting at once): retry for a while
        for attempt in range(100):
            self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            try:
                self.sock.connect(self.qmp_path)
                break
            except (ConnectionRefusedError, FileNotFoundError):
                self.sock.close()
                if attempt == 99:
                    raise
                time.sleep(0.1)
        self.sock.settimeout(30)
        self._recv()  # greeting
        self.cmd('qmp_capabilities')
        self.mx, self.my = 512, 384

    def _recv(self):
        while True:
            if b'\n' in self.buf:
                line, self.buf = self.buf.split(b'\n', 1)
                if not line.strip():
                    continue
                return json.loads(line)
            d = self.sock.recv(65536)
            if not d:
                raise RuntimeError('qmp closed')
            self.buf += d

    def cmd(self, name, **args):
        self.sock.sendall((json.dumps({'execute': name, 'arguments': args}) + '\n').encode())
        while True:
            r = self._recv()
            if 'return' in r or 'error' in r:
                if 'error' in r:
                    raise RuntimeError(f'{name}: {r["error"]}')
                return r['return']
            # else: event, ignore

    def hmp(self, line):
        return self.cmd('human-monitor-command', **{'command-line': line})

    def serial(self):
        try:
            with open(self.serial_path, 'rb') as f:
                return f.read().decode('utf-8', 'replace')
        except FileNotFoundError:
            return ''

    def wait_serial(self, needle, timeout=60, start=0):
        t0 = time.time()
        while time.time() - t0 < timeout:
            s = self.serial()
            i = s.find(needle, start)
            if i >= 0:
                return i
            time.sleep(0.2)
        raise TimeoutError(f'serial never showed {needle!r}; tail:\n' + self.serial()[-2000:])

    def key(self, combo, hold=60):
        keys = [{'type': 'qcode', 'data': k} for k in combo.split('-')]
        self.cmd('send-key', keys=keys, **{'hold-time': hold})
        time.sleep(0.12)

    def type(self, text):
        for ch in text:
            if ch.isalpha():
                if ch.isupper():
                    self.key('shift-' + ch.lower())
                else:
                    self.key(ch)
            elif ch.isdigit():
                self.key(ch)
            elif ch in QKEY:
                self.key(QKEY[ch])
            elif ch in SHIFTED:
                self.key('shift-' + SHIFTED[ch])
            else:
                raise ValueError(f'cannot type {ch!r}')

    def rel(self, dx, dy):
        self.cmd('input-send-event', events=[
            {'type': 'rel', 'data': {'axis': 'x', 'value': dx}},
            {'type': 'rel', 'data': {'axis': 'y', 'value': dy}},
        ])
        self.mx = max(0, min(self.scr_w - 1, self.mx + dx))
        self.my = max(0, min(self.scr_h - 1, self.my + dy))

    def home(self):
        # Slam the cursor into the top-left corner so our tracked
        # position is exact regardless of what the guest did before.
        for _ in range(14):
            self.rel(-100, -100)
            time.sleep(0.02)
        self.mx, self.my = 0, 0
        time.sleep(0.15)

    def move(self, x, y, step=60):
        dx, dy = x - self.mx, y - self.my
        while dx or dy:
            sx = max(-step, min(step, dx))
            sy = max(-step, min(step, dy))
            self.rel(sx, sy)
            dx -= sx
            dy -= sy
            time.sleep(0.03)
        time.sleep(0.2)

    def button(self, btn, down):
        self.cmd('input-send-event', events=[
            {'type': 'btn', 'data': {'button': btn, 'down': down}}])

    def click(self, btn='left', dt=0.1):
        self.button(btn, True)
        time.sleep(dt)
        self.button(btn, False)
        time.sleep(0.25)

    def dblclick(self):
        self.click(dt=0.05)
        time.sleep(0.05)
        self.click(dt=0.05)
        time.sleep(0.25)

    def drag(self, x0, y0, x1, y1, steps=8):
        self.move(x0, y0)
        self.button('left', True)
        time.sleep(0.1)
        for i in range(1, steps + 1):
            self.move(x0 + (x1 - x0) * i // steps, y0 + (y1 - y0) * i // steps)
            time.sleep(0.05)
        self.button('left', False)
        time.sleep(0.25)

    def shot(self, name):
        ppm = os.path.join(self.outdir, name + '.ppm')
        png = os.path.join(self.outdir, name + '.png')
        self.cmd('screendump', filename=ppm)
        for _ in range(50):
            if os.path.exists(ppm) and os.path.getsize(ppm) > 1000:
                break
            time.sleep(0.05)
        time.sleep(0.1)
        ppm_to_png(ppm, png)
        os.unlink(ppm)
        return png

    def regs(self):
        return self.hmp('info registers')

    def stop(self):
        try:
            self.cmd('quit')
        except Exception:
            pass
        if self.proc:
            try:
                self.proc.wait(5)
            except Exception:
                self.proc.kill()
        try:
            os.unlink(self.qmp_path)
            os.rmdir(self.qmp_dir)
        except OSError:
            pass


def run_script(vm, lines):
    for raw in lines:
        line = raw.strip()
        if not line or line.startswith('#'):
            continue
        op, _, rest = line.partition(' ')
        print('>', line, flush=True)
        if op == 'wait':
            needle, _, t = rest.rpartition(' ')
            vm.wait_serial(needle, float(t))
        elif op == 'mark':
            # remember how much serial output there is: "waitmark" only
            # looks at what comes after it
            vm.mark = len(vm.serial())
        elif op == 'waitmark':
            needle, _, t = rest.rpartition(' ')
            vm.wait_serial(needle, float(t), getattr(vm, 'mark', 0))
        elif op == 'sleep':
            time.sleep(float(rest))
        elif op == 'key':
            for k in rest.split(','):
                vm.key(k)
        elif op == 'type':
            vm.type(rest)
        elif op == 'move':
            x, y = rest.split()
            vm.move(int(x), int(y))
        elif op == 'home':
            vm.home()
        elif op == 'click':
            vm.click(rest or 'left')
        elif op == 'dblclick':
            vm.dblclick()
        elif op == 'drag':
            a = [int(v) for v in rest.split()]
            vm.drag(*a)
        elif op == 'shot':
            print('  ->', vm.shot(rest))
        elif op == 'regs':
            print(vm.regs())
        elif op == 'qmp':
            # v5.5: a QMP command without arguments, e.g. system_powerdown
            # (the hypervisor's ACPI power button)
            print('  ->', vm.cmd(rest.strip()))
        elif op == 'waitexit':
            # v5.5: the guest must turn the machine off within the time
            t0 = time.time()
            while vm.proc.poll() is None:
                if time.time() - t0 > float(rest):
                    raise TimeoutError('the VM did not power off within %s s' % rest)
                time.sleep(0.2)
            print('  -> QEMU exited with', vm.proc.returncode)
            vm.exited = True
            return
        elif op == 'host':
            # run a host shell command while the VM runs (cwd = outdir);
            # its output goes to <outdir>/host.log
            r = subprocess.run(rest, shell=True, cwd=vm.outdir, capture_output=True, text=True)
            with open(os.path.join(vm.outdir, 'host.log'), 'a') as f:
                f.write('$ %s\n%s%s[rc=%d]\n' % (rest, r.stdout, r.stderr, r.returncode))
            print('  -> rc=%d %s' % (r.returncode, r.stdout.strip()[:200]))
        else:
            raise ValueError(op)


if __name__ == '__main__':
    # qemu_drive.py IMG OUTDIR SCRIPT [--cdrom ISO] [--boot d] [--extra "args"] [--mem MiB] [--nic "qemu nic spec"] [--smp N]
    # IMG is always attached as the IDE disk; --cdrom adds an installer CD
    # and --boot d boots from it (the v3.3 Setup test path).
    args = sys.argv[1:]
    extra = []
    mem = 1024
    nic_spec = None
    smp = None
    while len(args) > 3:
        if args[-2] == '--smp':
            smp = int(args[-1]); args = args[:-2]
        elif args[-2] == '--cdrom':
            extra += ['-cdrom', args[-1]]; args = args[:-2]
        elif args[-2] == '--boot':
            extra += ['-boot', args[-1]]; args = args[:-2]
        elif args[-2] == '--extra':
            extra += args[-1].split(); args = args[:-2]
        elif args[-2] == '--mem':
            mem = int(args[-1]); args = args[:-2]
        elif args[-2] == '--nic':
            nic_spec = args[-1]; args = args[:-2]
        else:
            raise SystemExit('unknown option ' + args[-2])
    img, outdir, script = args[:3]
    vm = VM(img, outdir, mem=mem, extra=extra, nic_spec=nic_spec, smp=smp)
    vm.start()
    try:
        with open(script) as f:
            run_script(vm, f.readlines())
    finally:
        print('--- serial tail ---')
        print(vm.serial()[-3000:])
        vm.stop()
