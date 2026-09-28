#!/usr/bin/env python3
"""The Server Edition under Bochs, headless, over the serial console
(tools/bochs_drive.py).

    python3 tools/bochs_drive.py SERVER-IMG OUTDIR [options] [COMMAND ...]
    python3 tools/bochs_drive.py --cpuinfo OUTDIR [--cpu MODEL]

QEMU's emulation (TCG) runs AMD SVM but not Intel VT-x. Bochs emulates
both: VMX with EPT and unrestricted guest on its Intel models, SVM with
nested paging on `ryzen`. This runs the server there, for VM Station's
Intel backend:
  - copies SERVER-IMG to OUTDIR/disk.img (the original is never written)
    and puts on it an Administrator for the serial console (--user),
    services.cfg, cpu.cfg (reserve=1 with 3 or more cores: one core kept
    free for virtual machines) and any --put files; --disk MiB first makes
    the disk that big and C: fill it (on the host, as the server's own
    grow does at boot);
  - writes OUTDIR/bochsrc and starts Bochs without a window (its rfb
    display, nobody connected), the image as the IDE primary master and
    COM1 connected to a local TCP port this script listens on;
  - waits for the sign-in prompt, signs in, runs each COMMAND (and those in
    --script FILE), then `shutdown` (Bochs quits at the power-off; it is
    ended after 2 minutes if not);
  - writes OUTDIR/serial.log (all of COM1), OUTDIR/kernel.log (`log 200`
    at the end: the log stays off the port while someone is signed in),
    OUTDIR/commands.txt (each command, its output and time), OUTDIR/bochs.log;
  - exits 1 if the server does not come up, the sign-in fails, a command
    times out, an `expect` fails, Bochs ends by itself or the log shows a
    kernel fault.

A COMMAND (or a line of --script) is a Terminal command, or one of
    sleep SECS                   wait
    until SECS REGEX COMMAND     run COMMAND every 2 s until REGEX matches its output
    expect REGEX                 the last output must match REGEX

--cpuinfo boots a small probe instead (tools/bochs_cpuinfo.asm, one core):
CPUID and the VMX or SVM MSRs of the --cpu model, decoded into
OUTDIR/cpuinfo.txt.

Bochs runs one emulated core after the other on one host thread, and
`ips` sets how many instructions make an emulated second (per core); the
clock follows the instructions (sync=none), so a run is repeatable and a
slow host only makes it slower, not different.

Bochs is slow and shares the host: run it inside the emulator lock,
    flock LOCKFILE python3 tools/bochs_drive.py ...
"""
import argparse, os, re, shutil, socket, struct, subprocess, sys, threading, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from fat32 import Fat32, format_fat32  # noqa: E402

# SeaBIOS: Ubuntu's rombios images (BIOS-bochs-latest, BIOS-qemu-latest)
# triple-fault in their 32-bit part under this Bochs 2.7, whatever the
# model or memory; SeaBIOS boots and builds the ACPI tables (the MADT)
BIOS = ('/usr/share/seabios/bios.bin', '/usr/share/bochs/BIOS-bochs-latest')
VGABIOS = ('/usr/share/bochs/VGABIOS-lgpl-latest', '/usr/share/vgabios/vgabios.bin')
PROMPT = re.compile(r'(?:^|\n)[^\r\n]*@[^\r\n]* C:[^\r\n]*> $')
CONSOLE = '[console] serial console on COM1'   # srv_serial.c: the console task is about to run
FAULTS = ('KERNEL PANIC', 'double fault', 'fault inside a syscall', 'non-critical task',
          '[mm] BUG', '[net] BUG', '[kheap] FAULT', '[kheap] CHECK')


def first_file(paths):
    for p in paths:
        if os.path.exists(p):
            return p
    raise SystemExit('none of these files exists: ' + ', '.join(paths))


def outdir_ok(out):
    """OUTDIR is written freely: never inside the releases or a build"""
    o = os.path.realpath(out)
    repo = os.path.realpath(os.path.dirname(HERE))
    rel = os.path.relpath(o, repo)
    if not rel.startswith('..') and rel.split(os.sep)[0].startswith(('versions', 'build')):
        raise SystemExit('OUTDIR must not be inside %s' % os.path.join(repo, rel.split(os.sep)[0]))
    os.makedirs(out, exist_ok=True)


def kernel_faults(text):
    """lines of a kernel log that show a fault of the kernel itself (a
    program's crash is an [exception] in user mode, CS=0x1b or 0x23)"""
    return [l for l in text.splitlines() if any(f in l for f in FAULTS) or ('[exception]' in l and 'CS=0x8' in l)]


# ----------------------------------------------------------------------
# the disk
# ----------------------------------------------------------------------
def grow(path, mib):
    """C: over the whole of a disk made bigger (the last sector left out,
    as vfs_grow.c does), on the host: the files read, C: formatted again
    over the new size, the files written back"""
    with open(path, 'rb') as f:
        mbr = f.read(512)
        lba, n = struct.unpack_from('<II', mbr, 446 + 8)
        old = Fat32(f, lba)
        items = [(p, None if a & 0x10 else old.read_file(p)) for p, a, s in old.walk('/')]
    total = (mib << 20) // 512
    if total - 1 - lba <= n:
        raise SystemExit('--disk %d: not bigger than the image (%d MiB)' % (mib, (lba + n) * 512 >> 20))
    os.truncate(path, total * 512)
    with open(path, 'r+b') as f:
        f.seek(446 + 12)
        f.write(struct.pack('<I', total - 1 - lba))
        fs = format_fat32(f, lba, total - 1 - lba)
        for p, data in items:
            if data is None:
                fs.mkdir(p)
            else:
                fs.write_file(p, data)


def prepare(img, out, user, services, cpucfg, disk_mib, puts):
    dst = os.path.join(out, 'disk.img')
    if os.path.abspath(img) == os.path.abspath(dst):
        raise SystemExit('the image must not be OUTDIR/disk.img (it is overwritten)')
    shutil.copyfile(img, dst)
    if disk_mib:
        grow(dst, disk_mib)
    name, pw = user.split(':', 1)
    args = ['--users', '%s:%s:admin' % (name, pw), 'system/services.cfg:"%s"' % services.replace('\n', '\\n')]
    if cpucfg:
        args.append('system/cpu.cfg:"%s"' % cpucfg.replace('\n', '\\n'))
    subprocess.run([sys.executable, os.path.join(HERE, 'fatput.py'), dst] + args + list(puts),
                   check=True, stdout=subprocess.DEVNULL)
    return dst


# ----------------------------------------------------------------------
# Bochs
# ----------------------------------------------------------------------
class Bochs:
    """one Bochs run: its bochsrc, the process, COM1"""

    def __init__(self, out, cpu, smp=4, mem=2048, ips=50000000, disk=None, floppy=None, bios=None, vgabios=None, msrs='gp',
                 extra=()):
        self.out, self.cpu, self.smp, self.mem, self.ips = out, cpu, smp, mem, ips
        self.disk, self.floppy, self.msrs, self.extra = disk, floppy, msrs, list(extra)
        self.bios = bios or first_file(BIOS)
        self.vgabios = vgabios or first_file(VGABIOS)
        self.proc = None
        self.conn = None
        self.raw = bytearray()
        self.lock = threading.Lock()
        self.t0 = 0.0
        self.serial_path = os.path.join(out, 'serial.log')
        self.log_path = os.path.join(out, 'bochs.log')

    def cmos_image(self):
        """the CMOS SeaBIOS reads: it lists in the MADT only the cores it
        counted, and it waits for 1 + CMOS[0x5F] of them (QEMU writes the
        count there; Bochs leaves 0: one core). The memory sizes are the
        ones Bochs writes itself (which bytes it overwrites does not matter)"""
        c = bytearray(128)
        c[0x0A], c[0x0B], c[0x0D], c[0x14] = 0x26, 0x02, 0x80, 0x02     # RTC status A, B, D; an FPU
        kib = self.mem * 1024
        ext = min(kib - 1024, 0xFC00)                                   # KiB above 1 MiB (to 63 MiB)
        e64 = min(max(kib - 16384, 0) // 64, 0xBF00)                    # 64 KiB above 16 MiB (to 3 GiB)
        struct.pack_into('<HH', c, 0x15, 640, ext)
        struct.pack_into('<H', c, 0x30, ext)
        struct.pack_into('<H', c, 0x34, e64)
        struct.pack_into('>H', c, 0x2E, sum(c[0x10:0x2E]))            # the checksum of 0x10..0x2D
        c[0x5F] = self.smp - 1
        return bytes(c)

    def bochsrc(self, port):
        q = lambda p: '"%s"' % os.path.abspath(p)
        lines = [
            '# written by tools/bochs_drive.py',
            # the devices this machine does not need stay out (sound, USB, ...)
            'plugin_ctrl: unmapped=1, biosdev=1, speaker=0, extfpuirq=1, parallel=0, serial=1, gameport=0, iodebug=0,'
            ' usb_uhci=0, usb_ohci=0, usb_ehci=0, usb_xhci=0, e1000=0, ne2k=0, sb16=0, es1370=0, pcipnic=0',
            'config_interface: textconfig',
            # Ubuntu's Bochs has no "nogui" library: rfb, and no client needs to connect
            'display_library: rfb, options="timeout=0"',
            'memory: guest=%d, host=%d' % (self.mem, self.mem),
            'romimage: file=%s' % q(self.bios),
            'vgaromimage: file=%s' % q(self.vgabios),
            'vga: extension=vbe, update_freq=2',
            'pci: enabled=1, chipset=i440fx',
            # ignore_bad_msrs=0: an MSR the model does not have is a #GP, as
            # on real hardware (=1: it reads as 0, a line in bochs.log)
            'cpu: model=%s, count=%d, ips=%d, quantum=16, reset_on_triple_fault=1, ignore_bad_msrs=%d' % (
                self.cpu, self.smp, self.ips, self.msrs == 'ignore'),
            'ata0: enabled=1, ioaddr1=0x1f0, ioaddr2=0x3f0, irq=14',
            'ata1: enabled=0',
            'clock: sync=none, time0=local, rtc_sync=0',
            'com1: enabled=1, mode=socket-client, dev=127.0.0.1:%d' % port,
            'keyboard: type=mf',
            'mouse: enabled=0',
            'log: %s' % q(self.log_path),
            'logprefix: %t%e%d',
            'panic: action=fatal',
            'error: action=report',
            'info: action=report',
            'debug: action=ignore',
        ]
        if self.smp > 1:
            cmos = os.path.join(self.out, 'cmos.img')
            with open(cmos, 'wb') as f:
                f.write(self.cmos_image())
            lines.append('cmosimage: file=%s, rtc_init=time0' % q(cmos))
        if self.disk:
            lines += ['ata0-master: type=disk, path=%s, mode=flat' % q(self.disk), 'boot: disk']
        if self.floppy:
            lines += ['floppya: 1_44=%s, status=inserted' % q(self.floppy), 'boot: floppy']
        return '\n'.join(lines + self.extra) + '\n'          # (a later line wins)

    def start(self):
        ls = socket.socket()
        ls.bind(('127.0.0.1', 0))                   # a free port: several runs never meet
        ls.listen(1)
        ls.settimeout(60)
        rc = os.path.join(self.out, 'bochsrc')
        with open(rc, 'w') as f:
            f.write(self.bochsrc(ls.getsockname()[1]))
        # this Bochs has its debugger built in: it waits at a prompt unless
        # told to continue; at any later stop it reads stdin (empty) and quits
        cont = os.path.join(self.out, 'continue.rc')
        with open(cont, 'w') as f:
            f.write('c\n')
        for p in (self.serial_path, self.log_path):
            if os.path.exists(p):
                os.unlink(p)
        exe = shutil.which('bochs-bin') or shutil.which('bochs')
        if not exe:
            raise SystemExit('Bochs is not installed (apt install bochs bochsbios vgabios)')
        self.t0 = time.time()
        self.proc = subprocess.Popen([exe, '-q', '-f', rc, '-rc', cont], stdin=subprocess.DEVNULL,
                                     stdout=open(os.path.join(self.out, 'bochs.out'), 'w'), stderr=subprocess.STDOUT)
        try:
            self.conn, _ = ls.accept()
        except socket.timeout:
            self.kill()
            raise RuntimeError('Bochs did not connect COM1 (see %s)' % os.path.join(self.out, 'bochs.out'))
        finally:
            ls.close()
        threading.Thread(target=self._reader, daemon=True).start()

    def _reader(self):
        # serial.log: COM1 as it came; serial-timed.log: each line with the
        # host's seconds since Bochs started (the boot's steps, timed)
        part = b''
        with open(self.serial_path, 'ab', buffering=0) as log, \
                open(os.path.join(self.out, 'serial-timed.log'), 'w') as timed:
            while True:
                try:
                    d = self.conn.recv(65536)
                except OSError:
                    return
                if not d:
                    return
                log.write(d)
                with self.lock:
                    self.raw += d
                part += d
                *done, part = part.split(b'\n')
                for l in done:
                    timed.write('[%7.1f] %s\n' % (self.elapsed(), l.decode('utf-8', 'replace').rstrip('\r')))
                timed.flush()

    def text(self, start=0):
        with self.lock:
            return self.raw[start:].decode('utf-8', 'replace')

    def size(self):
        with self.lock:
            return len(self.raw)

    def alive(self):
        return self.proc is not None and self.proc.poll() is None

    def elapsed(self):
        return time.time() - self.t0

    def send(self, s):
        self.conn.sendall(s.encode('latin-1'))

    def wait(self, pattern, timeout, start=0):
        """the first match of pattern (a regex) in COM1's text from start on"""
        rx = re.compile(pattern)
        end = time.time() + timeout
        while True:
            m = rx.search(self.text(start))
            if m:
                return m
            if not self.alive():
                time.sleep(0.5)                     # (what it sent last may still be on its way)
                m = rx.search(self.text(start))
                if m:
                    return m
                raise RuntimeError('Bochs ended (exit code %s) while waiting for %r' % (self.proc.returncode, pattern))
            if time.time() > end:
                raise TimeoutError('COM1 never showed %r; its end:\n%s' % (pattern, self.text()[-1500:]))
            time.sleep(0.2)

    def wait_exit(self, timeout):
        try:
            self.proc.wait(timeout)
            return True
        except subprocess.TimeoutExpired:
            return False

    def kill(self):
        if self.alive():
            self.proc.terminate()
            if not self.wait_exit(10):
                self.proc.kill()
                self.proc.wait()
        if self.conn:
            self.conn.close()

    def log_problems(self):
        """Bochs's own error and panic lines, each message once with a count"""
        seen = {}
        try:
            with open(self.log_path, errors='replace') as f:
                for l in f:
                    m = re.match(r'^\d+([ep])\[([^\]]*)\]\s*(.*)', l.rstrip('\n'))
                    if m:
                        key = '%s [%s] %s' % ('PANIC' if m.group(1) == 'p' else 'error', m.group(2).strip(), m.group(3))
                        seen[key] = seen.get(key, 0) + 1
        except FileNotFoundError:
            pass
        return ['%s%s' % (k, ' (x%d)' % n if n > 1 else '') for k, n in seen.items()]


class Shell:
    """an Administrator signed in on the serial console (srv_serial.c)"""

    def __init__(self, bx, user, pw, timeout):
        self.bx = bx
        end = time.time() + timeout
        # Enter shows the sign-in prompt, once the console's task runs
        while True:
            at = bx.size()
            bx.send('\r')
            try:
                bx.wait(r'login: $', min(30, max(1, end - time.time())), at)
                break
            except TimeoutError:
                if time.time() > end:
                    raise
        at = bx.size()
        bx.send(user + '\r')
        bx.wait(r'Password: $', 60, at)
        at = bx.size()
        bx.send(pw + '\r')
        m = bx.wait(r"Type 'help'[^\n]*\n[^\n]*> $|Login incorrect", max(60, end - time.time()), at)
        if 'incorrect' in m.group(0):
            raise RuntimeError('the sign-in on the serial console failed (%s)' % user)

    def run(self, cmd, timeout):
        """one command; its output (without the echoed line)"""
        at = self.bx.size()
        self.bx.send(cmd + '\r')
        end = time.time() + timeout
        while True:
            b = self.bx.text(at).replace('\r', '')
            m = PROMPT.search(b)
            if m:
                out = b[:m.start()]
                nl = out.find('\n')
                return out[nl + 1:] if nl >= 0 else ''
            if not self.bx.alive():
                raise RuntimeError('Bochs ended during %r' % cmd)
            if time.time() > end:
                raise TimeoutError('no prompt after %r within %d s; got %r' % (cmd, timeout, b[-400:]))
            time.sleep(0.1)


# ----------------------------------------------------------------------
# the server
# ----------------------------------------------------------------------
def run_server(a):
    outdir_ok(a.outdir)
    out = a.outdir
    reserve = a.reserve if a.reserve is not None else (1 if a.smp >= 3 else 0)
    # ioapic=off: SeaBIOS's MADT has no "ISA IRQ 0 is GSI 2" override on
    # Bochs (it adds it only when QEMU asks), while Bochs wires the PIT to
    # pin 2: the kernel's switch waits for a tick that never comes, then
    # keeps the 8259 PIC anyway (srv_ioapic.c)
    cpucfg = ('reserve=%d\n' % reserve if reserve else '') + ('' if a.ioapic or a.smp < 2 else 'ioapic=off\n')
    disk = prepare(a.image, out, a.user, a.services, cpucfg, a.disk, a.put)
    cmds = list(a.commands)
    if a.script:
        with open(a.script) as f:
            cmds += [l.strip() for l in f if l.strip() and not l.strip().startswith('#')]
    bx = Bochs(out, a.cpu, a.smp, a.mem, a.ips, disk=disk, bios=a.bios, vgabios=a.vgabios, msrs=a.msrs, extra=a.rc)
    deadline = time.time() + a.timeout
    left = lambda: max(1, deadline - time.time())
    report = open(os.path.join(out, 'commands.txt'), 'w')
    failures = []

    def note(s):
        line = '[%6.1f s] %s' % (bx.elapsed(), s)
        print(line, flush=True)
        report.write(line + '\n')
        report.flush()

    print('Bochs: %s, %d core%s, %d MiB, ips %d, MSRs it lacks: %s; out: %s' % (
        a.cpu, a.smp, '' if a.smp == 1 else 's', a.mem, a.ips, '#GP' if a.msrs == 'gp' else 'read as 0', out), flush=True)
    bx.start()
    shut = False
    try:
        m = bx.wait(re.escape(CONSOLE), left())
        note('the serial console is up (%s)' % m.group(0))
        for l in bx.text().splitlines():
            if l.startswith(('[cpu] vendor', '[smp]')):
                note('  ' + l.strip())
        user, pw = a.user.split(':', 1)
        sh = Shell(bx, user, pw, left())
        note('signed in as %s' % user)
        last = ''
        for c in cmds:
            op, _, rest = c.partition(' ')
            if op == 'sleep':
                time.sleep(float(rest))
                continue
            if op == 'expect':
                if not re.search(rest, last, re.M):
                    failures.append('expect %s: not in the output of the command before' % rest)
                    note('FAIL expect %s' % rest)
                continue
            if op == 'until':
                secs, rx, cmd = rest.split(' ', 2)
                t0 = time.time()
                end = min(deadline, t0 + float(secs))
                while True:
                    last = sh.run(cmd, left())
                    if re.search(rx, last, re.M) or time.time() > end:
                        break
                    time.sleep(2)
                ok = re.search(rx, last, re.M) is not None
                note('> %s  (until %s: %s after %.1f s)' % (cmd, rx, 'matched' if ok else 'NOT matched', time.time() - t0))
                report.write(last)
                print(last, end='', flush=True)
                if not ok:
                    failures.append('until %s %s: no match within %s s' % (rx, cmd, secs))
                continue
            t0 = time.time()
            last = sh.run(c, left())
            note('> %s  (%.1f s)' % (c, time.time() - t0))
            report.write(last)
            print(last, end='', flush=True)
        # emulated time against the host's: how fast this Bochs runs (with
        # every core idle it skips ahead, so this mixes idle and busy time)
        m = re.search(r'up (\d+) seconds', sh.run('uptime', left()))
        if m:
            note('the server has been up %s s (emulated) after %.0f s of Bochs: %.2f emulated s a second' % (
                m.group(1), bx.elapsed(), int(m.group(1)) / max(1, bx.elapsed())))
        klog = sh.run('log 200', left())
        with open(os.path.join(out, 'kernel.log'), 'w') as f:
            f.write(klog)
        bad = kernel_faults(bx.text() + klog)
        if bad:
            failures.append('kernel faults in the log: %s' % bad[:5])
        at = bx.size()
        bx.send('shutdown\r')
        shut = True
        if bx.wait_exit(min(120, left())):
            note('shut down: Bochs quit at the power-off (exit code %d)' % bx.proc.returncode)
        else:
            failures.append('Bochs did not quit within 2 minutes of `shutdown`: ended')
            note('Bochs did not quit after `shutdown`; its COM1 said %r' % bx.text(at)[-300:])
    except (TimeoutError, RuntimeError, OSError) as e:
        failures.append(str(e).splitlines()[0])
        note('FAIL %s' % e)
    finally:
        if not shut and not bx.alive():
            failures.append('Bochs ended by itself (exit code %s): see bochs.log' % bx.proc.returncode)
        bx.kill()
        probs = bx.log_problems()
        if probs:
            note('Bochs reported (bochs.log):')
            for p in probs[:40]:
                note('  ' + p)
        for f in failures:
            note('FAIL ' + f)
        note('%s: %s' % ('FAILED' if failures else 'done', out))
        report.close()
    return 1 if failures else 0


# ----------------------------------------------------------------------
# --cpuinfo: what the model offers (tools/bochs_cpuinfo.asm)
# ----------------------------------------------------------------------
def names(v, table):
    return ', '.join(n for b, n in table if v >> b & 1) or '-'


PIN = ((0, 'external-interrupt exiting'), (3, 'NMI exiting'), (5, 'virtual NMIs'), (6, 'preemption timer'),
       (7, 'posted interrupts'))
PROC = ((2, 'interrupt-window exiting'), (3, 'TSC offsetting'), (7, 'HLT exiting'), (9, 'INVLPG exiting'),
        (10, 'MWAIT exiting'), (11, 'RDPMC exiting'), (12, 'RDTSC exiting'), (15, 'CR3-load exiting'),
        (16, 'CR3-store exiting'), (17, 'tertiary controls'), (19, 'CR8-load exiting'), (20, 'CR8-store exiting'),
        (21, 'TPR shadow'), (22, 'NMI-window exiting'), (23, 'MOV-DR exiting'), (24, 'unconditional I/O exiting'),
        (25, 'I/O bitmaps'), (27, 'monitor trap flag'), (28, 'MSR bitmaps'), (29, 'MONITOR exiting'),
        (30, 'PAUSE exiting'), (31, 'secondary controls'))
PROC2 = ((0, 'virtualize APIC accesses'), (1, 'EPT'), (2, 'descriptor-table exiting'), (3, 'RDTSCP'),
         (4, 'virtualize x2APIC'), (5, 'VPID'), (6, 'WBINVD exiting'), (7, 'unrestricted guest'),
         (8, 'APIC-register virtualization'), (9, 'virtual-interrupt delivery'), (10, 'PAUSE-loop exiting'),
         (11, 'RDRAND exiting'), (12, 'INVPCID'), (13, 'VM functions'), (14, 'VMCS shadowing'),
         (15, 'ENCLS exiting'), (16, 'RDSEED exiting'), (17, 'PML'), (18, 'EPT-violation #VE'),
         (19, 'conceal VMX from PT'), (20, 'XSAVES/XRSTORS'), (22, 'mode-based execute control'),
         (23, 'sub-page write permissions'), (24, 'PT uses guest-physical addresses'), (25, 'TSC scaling'),
         (26, 'user wait and pause'), (28, 'ENCLV exiting'))
EXIT = ((2, 'save debug controls'), (9, 'host address-space size (64-bit host)'), (12, 'load PERF_GLOBAL_CTRL'),
        (15, 'acknowledge interrupt on exit'), (18, 'save PAT'), (19, 'load PAT'), (20, 'save EFER'),
        (21, 'load EFER'), (22, 'save preemption timer'), (23, 'clear BNDCFGS'), (24, 'conceal VMX from PT'),
        (25, 'clear RTIT_CTL'), (28, 'load CET state'), (29, 'load PKRS'))
ENTRY = ((2, 'load debug controls'), (9, 'IA-32e mode guest'), (10, 'entry to SMM'),
         (11, 'deactivate dual-monitor'), (13, 'load PERF_GLOBAL_CTRL'), (14, 'load PAT'), (15, 'load EFER'),
         (16, 'load BNDCFGS'), (17, 'conceal VMX from PT'), (18, 'load RTIT_CTL'), (20, 'load CET state'),
         (22, 'load PKRS'))
EPT = ((0, 'execute-only pages'), (6, '4-level walk'), (7, '5-level walk'), (8, 'UC paging structures'),
       (14, 'WB paging structures'), (16, '2 MiB pages'), (17, '1 GiB pages'), (20, 'INVEPT'),
       (21, 'accessed and dirty flags'), (22, 'advanced EPT-violation information'),
       (23, 'supervisor shadow-stack control'), (25, 'INVEPT single-context'), (26, 'INVEPT all-context'),
       (32, 'INVVPID'), (40, 'INVVPID individual-address'), (41, 'INVVPID single-context'),
       (42, 'INVVPID all-context'), (43, 'INVVPID single-context-retaining-globals'))
SVM = ((0, 'nested paging'), (1, 'LBR virtualization'), (2, 'SVM lock'), (3, 'NRIP save'), (4, 'TSC rate MSR'),
       (5, 'VMCB clean bits'), (6, 'flush by ASID'), (7, 'decode assists'), (10, 'pause filter'),
       (12, 'pause filter threshold'), (13, 'AVIC'), (15, 'virtual VMSAVE/VMLOAD'), (16, 'virtual GIF'))
CR0 = ((0, 'PE'), (1, 'MP'), (2, 'EM'), (3, 'TS'), (4, 'ET'), (5, 'NE'), (16, 'WP'), (18, 'AM'), (29, 'NW'),
       (30, 'CD'), (31, 'PG'))
CR4 = ((0, 'VME'), (1, 'PVI'), (2, 'TSD'), (3, 'DE'), (4, 'PSE'), (5, 'PAE'), (6, 'MCE'), (7, 'PGE'), (8, 'PCE'),
       (9, 'OSFXSR'), (10, 'OSXMMEXCPT'), (11, 'UMIP'), (12, 'LA57'), (13, 'VMXE'), (14, 'SMXE'),
       (16, 'FSGSBASE'), (17, 'PCIDE'), (18, 'OSXSAVE'), (20, 'SMEP'), (21, 'SMAP'), (22, 'PKE'), (23, 'CET'))


def ctls(msr, true_msr, table):
    """a VMX controls MSR: which bits must be 1 and which may be 1"""
    v = true_msr if true_msr is not None else msr
    lo, hi = v & 0xFFFFFFFF, v >> 32
    s = '    may be 1: %s\n' % names(hi, table)
    s += '    must be 1: %s%s\n' % (names(lo, table), ' (and reserved bits 0x%x)' % (lo & ~sum(1 << b for b, _ in table)) if lo & ~sum(1 << b for b, _ in table) else '')
    return s


def decode(cpuid, msr):
    o = []
    v = cpuid.get((0, 0))
    vendor = struct.pack('<III', v[1], v[3], v[2]).decode('latin-1') if v else '?'
    brand = b''.join(struct.pack('<IIII', *cpuid[(l, 0)]) for l in (0x80000002, 0x80000003, 0x80000004)
                     if (l, 0) in cpuid).decode('latin-1').strip('\0 ')
    a1, _, c1, d1 = cpuid.get((1, 0), (0, 0, 0, 0))
    fam = (a1 >> 8 & 15) + ((a1 >> 20 & 255) if (a1 >> 8 & 15) == 15 else 0)
    model = (a1 >> 4 & 15) | ((a1 >> 16 & 15) << 4 if (a1 >> 8 & 15) in (6, 15) else 0)
    o.append('vendor %s, brand %r, family 0x%x model 0x%x stepping %d' % (vendor, brand, fam, model, a1 & 15))
    ext = cpuid.get((0x80000001, 0), (0, 0, 0, 0))
    o.append('CPUID: VMX %s, SVM %s, x2APIC %s, long mode %s, NX %s, 1 GiB pages %s, hypervisor bit %s' % (
        'yes' if c1 >> 5 & 1 else 'no', 'yes' if ext[2] >> 2 & 1 else 'no', 'yes' if c1 >> 21 & 1 else 'no',
        'yes' if ext[3] >> 29 & 1 else 'no', 'yes' if ext[3] >> 20 & 1 else 'no', 'yes' if ext[3] >> 26 & 1 else 'no',
        'yes' if c1 >> 31 & 1 else 'no'))
    m = lambda i: msr.get(i)
    if not c1 >> 5 & 1 and m(0x480) is not None:
        o.append('(Bochs answers the VMX MSRs even without VMX in CPUID: left out)')
        msr = {k: v for k, v in msr.items() if not 0x480 <= k <= 0x492}
    if m(0x3A) is not None:
        f = m(0x3A)
        o.append('IA32_FEATURE_CONTROL (0x3A) = 0x%x: locked %s, VMX outside SMX %s (VMXON needs both: set them if not locked)' % (
            f, 'yes' if f & 1 else 'no', 'yes' if f & 4 else 'no'))
    if m(0x480) is not None:
        b = m(0x480)
        o.append('IA32_VMX_BASIC (0x480) = 0x%016x' % b)
        o.append('    VMCS revision id 0x%x, VMCS region %d bytes, memory type %d%s, INS/OUTS exit information %s,'
                 ' "true" controls MSRs %s, any error code on injected exceptions %s' % (
                     b & 0x7FFFFFFF, b >> 32 & 0x1FFF, b >> 50 & 15, ' (write-back)' if (b >> 50 & 15) == 6 else '',
                     'yes' if b >> 54 & 1 else 'no', 'yes' if b >> 55 & 1 else 'no', 'yes' if b >> 56 & 1 else 'no'))
        true = b >> 55 & 1
        for idx, tidx, title, table in ((0x481, 0x48D, 'pin-based controls', PIN), (0x482, 0x48E, 'primary processor-based controls', PROC),
                                        (0x483, 0x48F, 'VM-exit controls', EXIT), (0x484, 0x490, 'VM-entry controls', ENTRY)):
            if m(idx) is not None:
                o.append('%s (0x%x = 0x%016x%s)' % (title, idx, m(idx), ', true 0x%x = 0x%016x' % (tidx, m(tidx)) if true and m(tidx) is not None else ''))
                o.append(ctls(m(idx), m(tidx) if true else None, table).rstrip('\n'))
        if m(0x48B) is not None:
            o.append('secondary processor-based controls (0x48B = 0x%016x)' % m(0x48B))
            o.append(ctls(m(0x48B), None, PROC2).rstrip('\n'))
        else:
            o.append('secondary processor-based controls: none (0x48B faults)')
        if m(0x485) is not None:
            x = m(0x485)
            o.append('IA32_VMX_MISC (0x485) = 0x%016x: preemption timer counts every 2^%d TSC ticks, EFER.LMA stored on exit %s,'
                     ' activity states %s, %d CR3-target values, up to %d MSRs in a load/store list, VMWRITE to exit-information fields %s,'
                     ' zero-length instruction injection %s' % (
                         x, x & 31, 'yes' if x >> 5 & 1 else 'no',
                         names(x, ((6, 'HLT'), (7, 'shutdown'), (8, 'wait-for-SIPI'))), x >> 16 & 511,
                         512 * ((x >> 25 & 7) + 1), 'yes' if x >> 29 & 1 else 'no', 'yes' if x >> 30 & 1 else 'no'))
        ug = m(0x48B) is not None and m(0x48B) >> 32 >> 7 & 1
        for lo_i, hi_i, title, table in ((0x486, 0x487, 'CR0', CR0), (0x488, 0x489, 'CR4', CR4)):
            if m(lo_i) is not None and m(hi_i) is not None:
                o.append('%s fixed (0x%x = 0x%x, 0x%x = 0x%x): must be 1 %s; may be 1 %s%s' % (
                    title, lo_i, m(lo_i), hi_i, m(hi_i), names(m(lo_i), table), names(m(hi_i), table),
                    ' (a guest with unrestricted guest may have PE and PG 0)' if title == 'CR0' and ug else ''))
        if m(0x48A) is not None:
            o.append('IA32_VMX_VMCS_ENUM (0x48A) = 0x%x: highest field index %d' % (m(0x48A), m(0x48A) >> 1 & 511))
        if m(0x48C) is not None:
            e = m(0x48C)
            o.append('IA32_VMX_EPT_VPID_CAP (0x48C) = 0x%016x: %s' % (e, names(e, EPT)))
        if m(0x491) is not None:
            o.append('IA32_VMX_VMFUNC (0x491) = 0x%x: %s' % (m(0x491), names(m(0x491), ((0, 'EPTP switching'),))))
        if m(0x492) is not None:
            o.append('IA32_VMX_PROCBASED_CTLS3 (0x492) = 0x%x' % m(0x492))
        o.append('unrestricted guest: %s; EPT: %s; VPID: %s' % tuple(
            'yes' if m(0x48B) is not None and m(0x48B) >> 32 >> bit & 1 else 'no' for bit in (7, 1, 5)))
    else:
        o.append('no VMX capability MSRs (0x480 faults)')
    s = cpuid.get((0x8000000A, 0))
    if ext[2] >> 2 & 1 and s:
        o.append('SVM (CPUID 0x8000000A): revision %d, %d ASIDs, features: %s' % (s[0] & 255, s[1], names(s[3], SVM)))
        if m(0xC0010114) is not None:
            o.append('VM_CR (0xC0010114) = 0x%x: SVM %s by the firmware' % (m(0xC0010114), 'turned OFF' if m(0xC0010114) >> 4 & 1 else 'allowed'))
        else:
            o.append('VM_CR (0xC0010114): #GP (the model lacks it; AMD processors have it)')
    if m(0xC0000080) is not None:
        o.append('EFER = 0x%x' % m(0xC0000080))
    return '\n'.join(o) + '\n'


def run_cpuinfo(a):
    outdir_ok(a.outdir)
    out = a.outdir
    binp = os.path.join(out, 'cpuinfo.bin')
    subprocess.run(['nasm', '-f', 'bin', '-o', binp, os.path.join(HERE, 'bochs_cpuinfo.asm')], check=True)
    img = os.path.join(out, 'cpuinfo.img')
    with open(binp, 'rb') as f, open(img, 'wb') as g:
        g.write(f.read().ljust(1474560, b'\0'))           # a 1.44 MB floppy
    bx = Bochs(out, a.cpu, 1, 32, a.ips, floppy=img, bios=a.bios, vgabios=a.vgabios, msrs=a.msrs, extra=a.rc)
    bx.start()
    try:
        bx.wait(r'\nEND', min(a.timeout, 120))      # (it quits Bochs at once: the line end may be lost)
        bx.wait_exit(30)
    except (TimeoutError, RuntimeError) as e:
        print('FAIL', e)
        bx.kill()
        for p in bx.log_problems()[:20]:
            print('  bochs.log: ' + p)
        return 1
    bx.kill()
    cpuid, msr = {}, {}
    for l in bx.text().splitlines():
        m = re.match(r'C([0-9A-F]{8}) ([0-9A-F]{8}) ([0-9A-F]{8}) ([0-9A-F]{8}) ([0-9A-F]{8}) ([0-9A-F]{8})', l)
        if m:
            cpuid[(int(m.group(1), 16), int(m.group(2), 16))] = tuple(int(m.group(i), 16) for i in range(3, 7))
        m = re.match(r'M([0-9A-F]{8}) ([0-9A-F]{16})', l)
        if m:
            msr[int(m.group(1), 16)] = int(m.group(2), 16)
    text = 'Bochs CPU model %s\n' % a.cpu + decode(cpuid, msr)
    with open(os.path.join(out, 'cpuinfo.txt'), 'w') as f:
        f.write(text)
    print(text, end='')
    return 0


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('image', nargs='?', help='the Server image (never written; OUTDIR gets a copy)')
    p.add_argument('outdir')
    p.add_argument('commands', nargs='*', help='Terminal commands (or sleep/until/expect lines) to run in order')
    p.add_argument('--cpu', default='corei7_haswell_4770', help='Bochs CPU model (bochs --help cpu); ryzen has SVM')
    p.add_argument('--smp', type=int, default=4, help='cores (default 4)')
    p.add_argument('--mem', type=int, default=2048, help='memory in MiB (default 2048)')
    p.add_argument('--timeout', type=float, default=1800, help='seconds for the whole run (default 1800)')
    p.add_argument('--ips', type=int, default=50000000, help="Bochs's instructions per emulated second, per core")
    p.add_argument('--script', help='a file of commands, one a line (# comments)')
    p.add_argument('--user', default='Oliver:secret', help='the Administrator NAME:PASSWORD put on the disk')
    p.add_argument('--services', default='icmp=1\nwebadmin=1\n', help="services.cfg's text")
    p.add_argument('--reserve', type=int, help='cores kept free for VMs (cpu.cfg; default 1 with 3 or more cores)')
    p.add_argument('--ioapic', action='store_true',
                   help='let the kernel try the I/O APIC (by default cpu.cfg says ioapic=off: with SeaBIOS on Bochs'
                        ' the MADT lacks the timer\'s override and the kernel falls back to the 8259 after a wait)')
    p.add_argument('--disk', type=int, help='make the disk this many MiB, C: filling it')
    p.add_argument('--put', action='append', default=[], help='DST=SRC: a host file onto C: (fatput.py)')
    p.add_argument('--msrs', choices=('gp', 'ignore'),
                   help='an MSR the model lacks: a #GP (gp, the default) or read as 0 (ignore, the default for'
                        ' ryzen: it lacks VM_CR, which vm probe reads)')
    p.add_argument('--rc', action='append', default=[], metavar='LINE',
                   help='a line added to the bochsrc (e.g. "debug: action=ignore, harddrv=report")')
    p.add_argument('--bios', help='system BIOS image (default %s)' % BIOS[0])
    p.add_argument('--vgabios', help='VGA BIOS image (default %s)' % VGABIOS[0])
    p.add_argument('--cpuinfo', action='store_true', help='boot the CPU probe instead of the server (no IMAGE)')
    a = p.parse_intermixed_args()               # (commands may follow the options)
    if a.msrs is None:
        a.msrs = 'ignore' if a.cpu == 'ryzen' and not a.cpuinfo else 'gp'
    if a.cpuinfo:
        if a.image or a.commands:
            p.error('--cpuinfo takes OUTDIR only')
        return run_cpuinfo(a)
    if not a.image:
        p.error('IMAGE and OUTDIR are needed')
    return run_server(a)


if __name__ == '__main__':
    sys.exit(main())
