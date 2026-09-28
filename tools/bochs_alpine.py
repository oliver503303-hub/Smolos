#!/usr/bin/env python3
"""Alpine Linux in a VM Station VM on the Server, under Bochs (v5.7).

    python3 tools/bochs_alpine.py SERVER-IMG OUTDIR [--cpu MODEL] [--minutes N]
                                  [--answer S] [--ips N] [--cmdline TEXT]

QEMU cannot emulate Intel VT-x; Bochs can (tools/bochs_drive.py). The test
guests (tools/bochs_vmtiny.txt) stop by themselves and never take an
interrupt; a real Linux kernel needs everything else: interrupts put into
the guest (the timer, the serial port), the interrupt window, HLT while
idle, its MSRs and CPUID, and `vm stop` of a guest that runs with
interrupts on. This boots Alpine Linux's netboot kernel and initramfs
(3.24.2, the files and SHA-256s of tools/test_vmstation.py, in
tools/.cache/alpine) with a shell on its console (rdinit=/bin/sh: only
the shell's built-ins), types a line into it, reads the answer, stops the
VM and shuts the server down.

--cpu: a Bochs model, corei7_haswell_4770 (Intel VT-x) by default, ryzen
for AMD-V. Bochs is slow: the server takes about half a minute to its
sign-in prompt and Alpine a minute or two to its shell. Writes
OUTDIR/alpine.txt (what happened, with times), alp-console.txt (the
guest's console) and kernel.log; exits 0 when the guest's shell answered,
the VM stopped and the kernel reported no fault.
"""
import argparse, hashlib, os, re, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import bochs_drive as B  # noqa: E402

ALPINE = os.path.join(HERE, '.cache', 'alpine')
PINNED = {'vmlinuz-virt': '40f620bc8c93d952e57dd8dfc0f94fca1759d192a4fc4a260705d50ca378559c',
          'initramfs-virt': 'c990c63e4602aa84b92d7df54fd180cb0e56590d61b71221ba6d60e913d26357'}


def kv(text):
    return dict(l.strip().split('=', 1) for l in text.splitlines() if '=' in l)


def main():
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    p.add_argument('image')
    p.add_argument('out')
    p.add_argument('--cpu', default='corei7_haswell_4770', help='Bochs CPU model; ryzen has AMD-V')
    p.add_argument('--minutes', type=float, default=30, help='how long the guest may take to its shell')
    p.add_argument('--ips', type=int, default=50000000, help="Bochs's instructions per emulated second")
    p.add_argument('--cmdline', default='console=ttyS0 rdinit=/bin/sh', help="the guest kernel's command line")
    p.add_argument('--answer', type=float, default=600, help='seconds to wait for the answer to the typed line')
    a = p.parse_args()
    for n, h in PINNED.items():
        path = os.path.join(ALPINE, n)
        if not os.path.exists(path) or hashlib.sha256(open(path, 'rb').read()).hexdigest() != h:
            raise SystemExit('%s: missing or not the pinned file (tools/test_vmstation.py downloads it)' % path)
    B.outdir_ok(a.out)
    disk = B.prepare(a.image, a.out, 'Oliver:secret', 'icmp=1\n', 'reserve=1\nioapic=off\n', 256,
                     ['vmlinuz-virt=%s' % os.path.join(ALPINE, 'vmlinuz-virt'),
                      'initramfs-virt=%s' % os.path.join(ALPINE, 'initramfs-virt')])
    bx = B.Bochs(a.out, a.cpu, 4, 2048, a.ips, disk=disk, msrs='ignore' if a.cpu == 'ryzen' else 'gp')
    log = open(os.path.join(a.out, 'alpine.txt'), 'w')
    result = {'shell': False, 'answer': False, 'stopped': False, 'faults': None}

    def note(s):
        line = '[%7.1f s] %s' % (bx.elapsed(), s)
        print(line, flush=True)
        log.write(line + '\n')
        log.flush()

    text, pos = '', 0

    def console(sh):
        nonlocal text, pos
        o = sh.run('vm console alp %d' % pos, 900)
        k = kv(o)
        if 'pos' in k and int(k['pos']) != pos:
            pos = int(k['pos'])
            t = ''.join(l[5:] for l in o.splitlines() if l.startswith('text='))
            text += re.sub(r'\\(n|\\)', lambda m: '\n' if m.group(1) == 'n' else '\\', t)

    bx.start()
    try:
        bx.wait(re.escape(B.CONSOLE), 3600)
        note('serial console up (%s)' % a.cpu)
        sh = B.Shell(bx, 'Oliver', 'secret', 900)
        note('signed in')
        note(sh.run('vm probe', 900).replace('\n', ' | '))
        got = sh.run('vm create alp mem=256 net=off kernel=C:\\vmlinuz-virt initrd=C:\\initramfs-virt "cmdline=%s"' % a.cmdline, 900)
        note('vm create: ' + got.strip())
        t0 = time.time()
        note('vm start: ' + sh.run('vm start alp', 900).strip())
        seen, shell = 0, None
        while time.time() - t0 < a.minutes * 60:
            console(sh)
            if len(text) > seen:
                for l in text[seen:].splitlines():
                    if l.strip():
                        note('  guest: ' + l[:160])
                seen = len(text)
            if re.search(r'(^|\n)[~/][^\n]* # $', text) or text.rstrip().endswith('#'):
                shell = time.time() - t0
                break
            s = kv(sh.run('vm show alp', 900))
            if s.get('state') == 'stopped':
                note('the VM stopped: %s' % s.get('why'))
                break
            time.sleep(15)
        result['shell'] = shell is not None
        note('shell prompt %s' % ('after %.0f s' % shell if shell else 'NOT reached within %.0f min' % a.minutes))
        if shell:
            note('before typing: ' + sh.run('vm stat alp', 900).replace('\n', ' | '))
            t1 = time.time()
            # a shell built-in only: with rdinit=/bin/sh neither busybox's links
            # (cat, ls) nor /proc are there yet. The line comes back as typed
            # ("$((6*7))"), the answer on a line of its own.
            note(sh.run('vm type alp %s' % b'echo SUM-$((6*7))\r'.hex(), 900).strip())
            while time.time() - t1 < a.answer and not re.search(r'\nSUM-42\s', text):
                time.sleep(5)
                console(sh)
            result['answer'] = bool(re.search(r'\nSUM-42\s', text))
            note('typed line answered: %s after %.0f s' % (result['answer'], time.time() - t1))
        open(os.path.join(a.out, 'alp-console.txt'), 'w').write(text)
        note(sh.run('vm stat alp', 900).replace('\n', ' | '))
        note('vm stop: ' + sh.run('vm stop alp', 900).strip())
        t2 = time.time()
        while time.time() - t2 < 300:
            s = kv(sh.run('vm show alp', 900))
            if s.get('state') == 'stopped':
                result['stopped'] = True
                note('stopped after %.0f s: %s' % (time.time() - t2, s.get('why')))
                break
            time.sleep(5)
        if not result['stopped']:
            note('the VM did NOT stop within 300 s')
        note(sh.run('heap check', 900).strip())
        klog = sh.run('log 200', 900)
        open(os.path.join(a.out, 'kernel.log'), 'w').write(klog)
        result['faults'] = B.kernel_faults(bx.text() + klog)
        note('kernel faults: %s' % (result['faults'][:5] or 'none'))
        bx.send('shutdown\r')
        note('Bochs quit at shutdown' if bx.wait_exit(300) else 'Bochs did NOT quit at shutdown')
    finally:
        bx.kill()
        for pr in bx.log_problems()[:40]:
            note('bochs.log: ' + pr)
    good = result['shell'] and result['answer'] and result['stopped'] and result['faults'] == []
    note('bochs_alpine: %s' % ('PASS' if good else 'FAIL %s' % result))
    return 0 if good else 1


if __name__ == '__main__':
    sys.exit(main())
