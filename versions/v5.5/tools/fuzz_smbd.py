#!/usr/bin/env python3
"""Tests and fuzzes the SmolOS file sharing server (tools/fuzz_smbd.py).

Runs against the host build (tools/daemon_host.c; see the smbd notes in
NOTES_FROM_LAST_AI.md) or against SmolOS in QEMU with a port forward:

    python3 tools/fuzz_smbd.py HOST PORT USER PASSWORD [rounds]

It is its own small SMB2 client: NTLMv2 logon (raw NTLMSSP), HMAC-SHA256
signing. It first checks the security rules (unsigned requests refused
when signing is required, a forged signature ends the connection, the
system folder cannot be opened), then sends `rounds` requests of every
kind with random fields, correctly signed so that they reach the command
handlers, plus random compounds, and pre-authentication garbage. The
server must answer or disconnect, never crash or hang.
"""
import hashlib, hmac, os, random, socket, struct, sys, time

def md4(m):
    def F(x, y, z): return (x & y) | (~x & z)
    def G(x, y, z): return (x & y) | (x & z) | (y & z)
    def H(x, y, z): return x ^ y ^ z
    def rol(x, n): x &= 0xffffffff; return ((x << n) | (x >> (32 - n))) & 0xffffffff
    ml = len(m) * 8
    m += b'\x80' + b'\0' * ((55 - len(m)) % 64) + struct.pack('<Q', ml)
    a, b, c, d = 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476
    for i in range(0, len(m), 64):
        X = struct.unpack('<16I', m[i:i + 64]); aa, bb, cc, dd = a, b, c, d
        for k in range(16):
            s = [3, 7, 11, 19][k % 4]
            if k % 4 == 0: a = rol(a + F(b, c, d) + X[k], s)
            elif k % 4 == 1: d = rol(d + F(a, b, c) + X[k], s)
            elif k % 4 == 2: c = rol(c + F(d, a, b) + X[k], s)
            else: b = rol(b + F(c, d, a) + X[k], s)
        for k in range(16):
            idx = [0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15][k]; s = [3, 5, 9, 13][k % 4]
            if k % 4 == 0: a = rol(a + G(b, c, d) + X[idx] + 0x5a827999, s)
            elif k % 4 == 1: d = rol(d + G(a, b, c) + X[idx] + 0x5a827999, s)
            elif k % 4 == 2: c = rol(c + G(d, a, b) + X[idx] + 0x5a827999, s)
            else: b = rol(b + G(c, d, a) + X[idx] + 0x5a827999, s)
        for k in range(16):
            idx = [0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15][k]; s = [3, 9, 11, 15][k % 4]
            if k % 4 == 0: a = rol(a + H(b, c, d) + X[idx] + 0x6ed9eba1, s)
            elif k % 4 == 1: d = rol(d + H(a, b, c) + X[idx] + 0x6ed9eba1, s)
            elif k % 4 == 2: c = rol(c + H(d, a, b) + X[idx] + 0x6ed9eba1, s)
            else: b = rol(b + H(c, d, a) + X[idx] + 0x6ed9eba1, s)
        a, b, c, d = (a + aa) & 0xffffffff, (b + bb) & 0xffffffff, (c + cc) & 0xffffffff, (d + dd) & 0xffffffff
    return struct.pack('<4I', a, b, c, d)

assert md4('Password'.encode('utf-16le')).hex() == 'a4f49c406510bdcab6824ee7c30fd852'

class Smb:
    def __init__(self, host, port):
        self.s = socket.create_connection((host, port), timeout=10)
        self.mid = 0; self.sid = 0; self.tid = 0; self.key = None

    def raw(self, data):
        self.s.sendall(struct.pack('>I', len(data)) + data)

    def recv(self):
        h = b''
        while len(h) < 4:
            d = self.s.recv(4 - len(h))
            if not d: raise EOFError
            h += d
        n = struct.unpack('>I', h)[0] & 0xffffff
        m = b''
        while len(m) < n:
            d = self.s.recv(n - len(m))
            if not d: raise EOFError
            m += d
        return m

    def hdr(self, cmd, flags=0, next_=0):
        self.mid += 1
        return (b'\xfeSMB' + struct.pack('<HHIHHII', 64, 1, 0, cmd, 64, flags, next_) +
                struct.pack('<QIIQ', self.mid, 0, self.tid, self.sid) + b'\0' * 16)

    def sign(self, msg):
        msg = bytearray(msg)
        struct.pack_into('<I', msg, 16, struct.unpack_from('<I', msg, 16)[0] | 8)
        msg[48:64] = b'\0' * 16
        msg[48:64] = hmac.new(self.key, bytes(msg), hashlib.sha256).digest()[:16]
        return bytes(msg)

    def req(self, cmd, body, signed=True, forge=False):
        m = self.hdr(cmd) + body
        if self.key and signed:
            m = self.sign(m)
            if forge:
                m = m[:48] + bytes([m[48] ^ 1]) + m[49:]
        self.raw(m)
        r = self.recv()
        return struct.unpack_from('<I', r, 8)[0], r

    def negotiate(self):
        body = struct.pack('<HHHHI', 36, 2, 1, 0, 0) + os.urandom(16) + b'\0' * 8 + struct.pack('<HH', 0x202, 0x210)
        st, r = self.req(0, body)
        assert st == 0, hex(st)
        return r

    def login(self, user, pw, domain='WORKGROUP'):
        self.negotiate()
        neg = b'NTLMSSP\0' + struct.pack('<II', 1, 0xe2088297) + b'\0' * 16
        st, r = self.req(1, self.ss_body(neg))
        assert st == 0xC0000016, hex(st)
        self.sid = struct.unpack_from('<Q', r, 40)[0]
        off, ln = struct.unpack_from('<HH', r, 64 + 4)
        chal = r[off:off + ln]
        server_chal = chal[24:32]
        ti_len, _, ti_off = struct.unpack_from('<HHI', chal, 40)
        target_info = chal[ti_off:ti_off + ti_len]
        nt = md4(pw.encode('utf-16le'))
        owf = hmac.new(nt, (user.upper() + domain).encode('utf-16le'), hashlib.md5).digest()
        ts = struct.pack('<Q', (int(time.time()) + 11644473600) * 10000000)
        temp = b'\x01\x01' + b'\0' * 6 + ts + os.urandom(8) + b'\0' * 4 + target_info + b'\0' * 4
        proof = hmac.new(owf, server_chal + temp, hashlib.md5).digest()
        ntresp = proof + temp
        self.key = hmac.new(owf, proof, hashlib.md5).digest()
        payload = b''; fields = []
        base = 64
        for blob in (b'', ntresp, domain.encode('utf-16le'), user.encode('utf-16le'), b'W\0S\0', b''):
            fields.append(struct.pack('<HHI', len(blob), len(blob), base + len(payload)))
            payload += blob
        auth = b'NTLMSSP\0' + struct.pack('<I', 3) + b''.join(fields) + struct.pack('<I', 0x00088215) + payload
        st, r = self.req(1, self.ss_body(auth), signed=False)
        return st

    def ss_body(self, blob):
        return struct.pack('<HBBIIHHQ', 25, 0, 1, 0, 0, 64 + 24, len(blob), 0) + blob

    def tree(self, path, signed=True, forge=False):
        p = path.encode('utf-16le')
        st, r = self.req(3, struct.pack('<HHHH', 9, 0, 64 + 8, len(p)) + p, signed, forge)
        if st == 0: self.tid = struct.unpack_from('<I', r, 36)[0]
        return st

    def create(self, name, disp=1, opts=0, access=0x80000000):
        n = name.encode('utf-16le')
        body = struct.pack('<HBBIQQIIIIIHHII', 57, 0, 0, 2, 0, 0, access, 0, 7, disp, opts, 64 + 56, len(n), 0, 0) + (n or b'\0')
        st, r = self.req(5, body)
        fid = r[64 + 64:64 + 80] if st == 0 else b'\xff' * 16
        return st, fid

def expect(what, cond):
    print(('ok    ' if cond else 'FAIL  ') + what)
    if not cond: expect.fails += 1
expect.fails = 0

def rnd_body(fid):
    k = random.randrange(0, 200)
    b = bytearray(os.urandom(k))
    if len(b) >= 2: struct.pack_into('<H', b, 0, random.choice([2, 4, 9, 17, 24, 25, 33, 41, 48, 49, 57, 89, random.randrange(65536)]))
    for off in (8, 16, 24):
        if len(b) >= off + 16 and random.random() < 0.6: b[off:off + 16] = fid
    for _ in range(random.randrange(4)):
        if len(b) >= 8:
            o = random.randrange(len(b) - 4)
            struct.pack_into('<I', b, o, random.choice([0, 1, 64, 0xffff, 0x10000, 0xffffffff, random.randrange(1 << 32)]))
    return bytes(b)

def main():
    host, port, user, pw = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
    rounds = int(sys.argv[5]) if len(sys.argv) > 5 else 2000
    random.seed(7)
    # --- security rules
    c = Smb(host, port)
    expect('logon with the right password', c.login(user, pw) == 0)
    expect('unsigned request refused (ACCESS_DENIED)', c.tree('\\\\x\\C', signed=False) == 0xC0000022)
    expect('signed tree connect works', c.tree('\\\\x\\C') == 0)
    st, fid = c.create('system\\setup.cfg')
    expect('system\\setup.cfg cannot be opened', st == 0xC0000022)
    st, fid = c.create('Documents\\..\\system\\setup.cfg')
    expect('.. in a path is refused', st == 0xC0000033)
    st, fid = c.create('SyStEm', opts=1)
    expect('the system folder cannot be opened in any case', st == 0xC0000022)
    try:
        c.tree('\\\\x\\IPC$', forge=True)
        expect('forged signature ends the connection', False)
    except (EOFError, ConnectionResetError, socket.timeout):
        expect('forged signature ends the connection', True)
    c2 = Smb(host, port)
    expect('wrong password refused', c2.login(user, pw + 'x') == 0xC000006D)
    # --- v5.4: open-file budget (SMB_FD_DIR: a folder this user may write)
    fd_dir = os.environ.get('SMB_FD_DIR')
    if fd_dir:
        def session():
            k = Smb(host, port); k.login(user, pw); k.tree('\\\\x\\C'); return k
        a = session()
        got = [a.create('%s\\fd%02d.txt' % (fd_dir, i), disp=5, access=0xC0000000)[0] for i in range(20)]
        expect('16 open files per connection, then TOO_MANY_OPENED', got[:16] == [0] * 16 and all(x == 0xC000011F for x in got[16:]))
        b = session()
        expect('another connection still opens files', b.create('%s\\fd00.txt' % fd_dir, disp=1)[0] == 0)
        a.s.close(); b.s.close(); time.sleep(1)
        d = session()
        got = [d.create('%s\\fd%02d.txt' % (fd_dir, i), disp=1)[0] for i in range(16)]
        expect('the handles come back when connections end', got == [0] * 16)
        d.s.close()
    # --- fuzz after logon (signed, so every handler sees the input)
    c = Smb(host, port)
    c.login(user, pw); c.tree('\\\\x\\C')
    st, fid = c.create('', opts=1)
    fuzz_names = ['Documents', 'Documents\\notes.txt', 'fuzz.txt', 'fuzzdir', 'a' * 250, 'x:y', '*', 'Documents\\\\\\notes.txt']
    n = 0
    for i in range(rounds):
        try:
            kind = random.random()
            if kind < 0.15:
                nm = random.choice(fuzz_names)
                c.create(nm, disp=random.randrange(7), opts=random.choice([0, 1, 0x40, 0x1000]), access=random.choice([0x80000000, 0x40000000, 0x10000, 0x2000000, 0x13019f]))
            elif kind < 0.25:
                # random compound of two
                a = c.hdr(random.randrange(20), 0, 0) + rnd_body(fid)
                a += b'\0' * ((8 - len(a) % 8) % 8)
                a = bytearray(a); struct.pack_into('<I', a, 20, len(a))
                bb = c.hdr(random.randrange(20), random.choice([0, 4]), 0) + rnd_body(b'\xff' * 16)
                m = c.sign(bytes(a)) + c.sign(bb)
                c.raw(m); c.recv()
            else:
                c.req(random.choice([4, 5, 6, 7, 8, 9, 10, 11, 13, 14, 15, 16, 17, 18]), rnd_body(fid))
            n += 1
        except (EOFError, ConnectionResetError, BrokenPipeError, socket.timeout):
            c = Smb(host, port)
            if c.login(user, pw) != 0:
                expect('server still accepts logons during fuzzing', False); break
            c.tree('\\\\x\\C'); st, fid = c.create('', opts=1)
    # --- pre-auth garbage
    for i in range(300):
        try:
            g = Smb(host, port)
            k = random.random()
            if k < 0.3:
                g.raw(os.urandom(random.randrange(0, 300)))
            elif k < 0.6:
                g.negotiate()
                g.req(1, g.ss_body(os.urandom(random.randrange(0, 400))))
            else:
                g.negotiate()
                blob = bytearray(b'NTLMSSP\0' + struct.pack('<I', random.choice([1, 3])) + os.urandom(random.randrange(0, 200)))
                g.req(1, g.ss_body(bytes(blob)))
                g.req(1, g.ss_body(b'NTLMSSP\0' + struct.pack('<I', 3) + os.urandom(random.randrange(60, 300))))
            g.s.close()
        except (EOFError, ConnectionResetError, BrokenPipeError, socket.timeout, AssertionError):
            pass
    # the bad logons above put this address in the penalty box, so the
    # last check only negotiates (or sees the refusal, which is also an answer)
    try:
        c = Smb(host, port)
        c.negotiate()
        alive = True
    except (EOFError, ConnectionResetError):
        alive = True                     # refused at once: the penalty works
    except (ConnectionRefusedError, socket.timeout):
        alive = False
    expect('server alive after %d fuzzed requests and 300 bad logons' % n, alive)
    print('%d failed' % expect.fails)
    return 1 if expect.fails else 0

if __name__ == '__main__':
    sys.exit(main())
