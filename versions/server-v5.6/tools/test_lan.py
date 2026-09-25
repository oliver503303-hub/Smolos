#!/usr/bin/env python3
"""The Server edition on a LAN without a DHCP server (tools/test_lan.py, v5.5).

    python3 tools/test_lan.py IMG OUTDIR

QEMU's network card is connected to this script (-netdev socket): it is
the rest of the LAN, speaking raw Ethernet frames. It checks what a new
server does on a network nobody configured:

  1. no DHCP server answers: after 60 s the server takes the fallback
     address 192.168.1.250/24 (and keeps asking for DHCP);
  2. mDNS: while the server probes for its name ("smolos.local")
     another computer (this script) answers for that name, so the server
     must pick "smolos-2.local", probe again and announce it;
  3. ARP for 192.168.1.250, ping, a TCP handshake to the web admin
     (port 5000);
  4. mDNS questions: multicast (QM), unicast-response (QU), legacy
     unicast (from another port: answered to that port with the question
     and id), the old name (no answer), another name (no answer);
  5. a DHCP server appears: the server leaves the fallback address for
     the offered one and announces its name with the new address.

Writes OUTDIR/checks.txt; the last line reads "test_lan: N passed, 0 failed".
"""
import os, socket, struct, sys, threading, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from qemu_drive import VM  # noqa: E402

PEER_MAC = bytes.fromhex('02000000aa01')
PEER_IP = '192.168.1.10'
ROUTER_IP = '192.168.1.1'
FALLBACK = '192.168.1.250'
DHCP_IP = '192.168.1.77'
BCAST = b'\xff' * 6
MDNS_MAC = bytes.fromhex('01005e0000fb')

passed = failed = 0
lines = []


def ok(cond, what, detail=''):
    global passed, failed
    if cond:
        passed += 1
        lines.append('PASS ' + what)
    else:
        failed += 1
        lines.append('FAIL ' + what + (': ' + str(detail)[:300] if detail else ''))
    print(lines[-1], flush=True)


def ip2b(s):
    return socket.inet_aton(s)


def csum(b):
    if len(b) % 2:
        b += b'\0'
    s = sum(struct.unpack('!%dH' % (len(b) // 2), b))
    while s >> 16:
        s = (s & 0xFFFF) + (s >> 16)
    return (~s) & 0xFFFF


def eth(dst, src, etype, payload):
    return dst + src + struct.pack('!H', etype) + payload


def ipv4(src, dst, proto, payload, ttl=64):
    h = struct.pack('!BBHHHBBH4s4s', 0x45, 0, 20 + len(payload), 0x1234, 0, ttl, proto, 0, ip2b(src), ip2b(dst))
    h = h[:10] + struct.pack('!H', csum(h)) + h[12:]
    return h + payload


def udp(src, dst, sport, dport, data):
    u = struct.pack('!HHHH', sport, dport, 8 + len(data), 0) + data
    pseudo = ip2b(src) + ip2b(dst) + struct.pack('!BBH', 0, 17, len(u))
    c = csum(pseudo + u) or 0xFFFF
    return u[:6] + struct.pack('!H', c) + u[8:]


def tcp(src, dst, sport, dport, seq, ack, flags, win=8192):
    t = struct.pack('!HHIIBBHHH', sport, dport, seq, ack, 5 << 4, flags, win, 0, 0)
    pseudo = ip2b(src) + ip2b(dst) + struct.pack('!BBH', 0, 6, len(t))
    return t[:16] + struct.pack('!H', csum(pseudo + t)) + t[18:]


def dns_name(name):
    out = b''
    for part in name.split('.'):
        out += bytes([len(part)]) + part.encode()
    return out + b'\0'


def dns_query(name, qtype=1, qclass=1, ident=0):
    return struct.pack('!HHHHHH', ident, 0, 1, 0, 0, 0) + dns_name(name) + struct.pack('!HH', qtype, qclass)


def dns_answer_a(name, ip, ttl=120):
    return (struct.pack('!HHHHHH', 0, 0x8400, 0, 1, 0, 0) + dns_name(name) +
            struct.pack('!HHIH', 1, 0x8001, ttl, 4) + ip2b(ip))


def read_name(p, off):
    labels, jumped, end, hops = [], False, None, 0
    while True:
        if off >= len(p):
            raise ValueError('name runs past the end')
        n = p[off]
        if n & 0xC0 == 0xC0:
            if not jumped:
                end = off + 2
            jumped = True
            off = ((n & 0x3F) << 8) | p[off + 1]
            hops += 1
            if hops > 16:
                raise ValueError('pointer loop')
            continue
        if n == 0:
            if not jumped:
                end = off + 1
            return '.'.join(labels).lower(), end
        labels.append(p[off + 1:off + 1 + n].decode('latin-1'))
        off += 1 + n


def parse_dns(p):
    """(id, flags, questions [(name, type, class)], answers [(name, type, class, ttl, rdata)], authority [...])"""
    ident, flags, qd, an, ns, ar = struct.unpack('!HHHHHH', p[:12])
    off = 12
    qs, ans, auth = [], [], []
    for _ in range(qd):
        n, off = read_name(p, off)
        qs.append((n,) + struct.unpack('!HH', p[off:off + 4]))
        off += 4
    for lst, cnt in ((ans, an), (auth, ns)):
        for _ in range(cnt):
            n, off = read_name(p, off)
            t, c, ttl, rl = struct.unpack('!HHIH', p[off:off + 10])
            off += 10
            lst.append((n, t, c, ttl, p[off:off + rl]))
            off += rl
    return ident, flags, qs, ans, auth


class Lan:
    """the other end of the VM's network card (QEMU -netdev socket: each
    frame is sent as a 4-byte big-endian length and the frame)"""

    def __init__(self):
        self.srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.srv.bind(('127.0.0.1', 0))
        self.srv.listen(1)
        self.port = self.srv.getsockname()[1]
        self.conn = None
        self.vm_mac = None
        self.lock = threading.Lock()
        self.frames = []           # (time, frame) received
        self.dhcp_on = False
        self.claim_name = None     # answer a probe for this name (a conflict)
        self.claimed = False
        self.dhcp_log = []

    def accept(self, timeout=30):
        self.srv.settimeout(timeout)
        self.conn, _ = self.srv.accept()
        self.conn.settimeout(None)
        threading.Thread(target=self._reader, daemon=True).start()

    def send(self, frame):
        if len(frame) < 60:
            frame += b'\0' * (60 - len(frame))
        self.conn.sendall(struct.pack('!I', len(frame)) + frame)

    def _reader(self):
        buf = b''
        while True:
            try:
                d = self.conn.recv(65536)
            except OSError:
                return
            if not d:
                return
            buf += d
            while len(buf) >= 4:
                n = struct.unpack('!I', buf[:4])[0]
                if len(buf) < 4 + n:
                    break
                f, buf = buf[4:4 + n], buf[4 + n:]
                self._frame(f)

    def _frame(self, f):
        if len(f) < 14:
            return
        src, etype = f[6:12], struct.unpack('!H', f[12:14])[0]
        if src != PEER_MAC and not self.vm_mac:
            self.vm_mac = src
        with self.lock:
            self.frames.append((time.time(), f))
        if etype == 0x0806:
            self._arp(f[14:])
        elif etype == 0x0800:
            p = f[14:]
            ihl = (p[0] & 15) * 4
            if p[9] == 17 and len(p) >= ihl + 8:
                sport, dport = struct.unpack('!HH', p[ihl:ihl + 4])
                data = p[ihl + 8:]
                if dport == 67 and self.dhcp_on:
                    self._dhcp(data)
                elif dport == 5353 and self.claim_name and not self.claimed:
                    self._maybe_claim(data)

    # the peer and the "router" answer ARP for themselves
    def _arp(self, a):
        op = struct.unpack('!H', a[6:8])[0]
        spa, tpa = a[14:18], a[24:28]
        if op == 1 and tpa in (ip2b(PEER_IP), ip2b(ROUTER_IP)):
            rep = struct.pack('!HHBBH', 1, 0x0800, 6, 4, 2) + PEER_MAC + tpa + a[8:14] + spa
            self.send(eth(a[8:14], PEER_MAC, 0x0806, rep))

    def _maybe_claim(self, data):
        try:
            ident, flags, qs, ans, auth = parse_dns(data)
        except Exception:
            return
        if not (flags & 0x8000) and auth and qs and (self.claim_name == '*' or any(q[0] == self.claim_name for q in qs)):
            # a probe (for the first name the server tries): answer that the
            # name is ours
            self.claimed = True
            self.claim_name = qs[0][0]
            pkt = dns_answer_a(self.claim_name, '192.168.1.99')
            self.send(eth(MDNS_MAC, PEER_MAC, 0x0800, ipv4('192.168.1.99', '224.0.0.251', 17, udp('192.168.1.99', '224.0.0.251', 5353, 5353, pkt), ttl=255)))

    def _dhcp(self, d):
        if len(d) < 240 or d[236:240] != b'\x63\x82\x53\x63':
            return
        xid, chaddr = d[4:8], d[28:34]
        opts, i, mtype = d[240:], 0, None
        while i < len(opts) and opts[i] != 255:
            if opts[i] == 0:
                i += 1
                continue
            k, l = opts[i], opts[i + 1]
            if k == 53:
                mtype = opts[i + 2]
            i += 2 + l
        if mtype not in (1, 3):
            return
        reply = 2 if mtype == 1 else 5
        self.dhcp_log.append('DISCOVER' if mtype == 1 else 'REQUEST')
        bootp = struct.pack('!BBBBIHH', 2, 1, 6, 0, struct.unpack('!I', xid)[0], 0, 0x8000)
        bootp += b'\0' * 4 + ip2b(DHCP_IP) + ip2b(ROUTER_IP) + b'\0' * 4 + chaddr + b'\0' * 10 + b'\0' * 192
        bootp += b'\x63\x82\x53\x63' + bytes([53, 1, reply, 54, 4]) + ip2b(ROUTER_IP) + bytes([51, 4]) + struct.pack('!I', 3600)
        bootp += bytes([1, 4]) + ip2b('255.255.255.0') + bytes([3, 4]) + ip2b(ROUTER_IP) + bytes([6, 4]) + ip2b(ROUTER_IP) + b'\xff'
        self.send(eth(BCAST, PEER_MAC, 0x0800, ipv4(ROUTER_IP, '255.255.255.255', 17, udp(ROUTER_IP, '255.255.255.255', 67, 68, bootp))))

    def mark(self):
        with self.lock:
            return len(self.frames)

    def wait(self, pred, timeout, since=0):
        """the first frame from index `since` on for which pred(frame) is true"""
        end = time.time() + timeout
        i = since
        while time.time() < end:
            with self.lock:
                new = self.frames[i:]
            for f in new:
                i += 1
                try:
                    r = pred(f[1])
                except Exception:
                    r = None
                if r:
                    return r
            time.sleep(0.05)
        return None


def udp_of(f, want_dport=None, want_sport=None):
    """(src ip, dst ip, sport, dport, data) of a UDP frame, or None"""
    if struct.unpack('!H', f[12:14])[0] != 0x0800:
        return None
    p = f[14:]
    ihl = (p[0] & 15) * 4
    if p[9] != 17:
        return None
    sport, dport = struct.unpack('!HH', p[ihl:ihl + 4])
    if want_dport is not None and dport != want_dport:
        return None
    if want_sport is not None and sport != want_sport:
        return None
    return socket.inet_ntoa(p[12:16]), socket.inet_ntoa(p[16:20]), sport, dport, p[ihl + 8:]


def mdns_answer_for(name, want_ip=None, dst=None, dport=5353):
    def pred(f):
        u = udp_of(f, want_dport=dport, want_sport=5353)
        if not u or (dst and u[1] != dst):
            return None
        ident, flags, qs, ans, auth = parse_dns(u[4])
        if not flags & 0x8000:
            return None
        for a in ans:
            if a[0] == name and a[1] == 1 and (want_ip is None or socket.inet_ntoa(a[4]) == want_ip):
                return (u, ident, flags, qs, ans)
        return None
    return pred


def run(img, out):
    lan = Lan()
    vm = VM(img, out, nic_spec='socket,model=virtio-net-pci,connect=127.0.0.1:%d' % lan.port)
    lan.claim_name = '*'               # the first name the server probes for
    vm.start()
    try:
        lan.accept()
        ok(True, 'QEMU connected its network card to the test LAN')
        # 1. no DHCP server: the fallback address after 60 s
        t = lan.wait(lambda f: udp_of(f, want_dport=67), 60)
        ok(t is not None and lan.vm_mac is not None, 'the server asks for DHCP (DISCOVER)')
        vm.wait_serial('using the fallback address 192.168.1.250', 100)
        ok(True, 'no DHCP answer: the server takes 192.168.1.250 after about a minute')
        # 2. mDNS: the probe was answered by "another computer"
        t0 = time.time()
        while not lan.claimed and time.time() - t0 < 10:
            time.sleep(0.1)
        old = lan.claim_name                               # e.g. "smolos.local"
        name = old[:-len('.local')] + '-2.local'           # what the server must take instead
        vm.wait_serial('[mdns] answering %s -> 192.168.1.250' % name, 30)
        ok(lan.claimed and '[mdns] another computer uses %s' % old in vm.serial(),
           'mDNS: %s was taken, the server picked %s' % (old, name), vm.serial()[-500:])
        ann = lan.wait(mdns_answer_for(name, FALLBACK, dst='224.0.0.251'), 5)
        ok(ann is not None and ann[4][0][2] & 0x8000, 'the new name is announced (multicast, cache-flush bit)')
        time.sleep(0.5)
        vm.shot('fallback-screen')
        # 3. ARP, ping, TCP to the web admin
        m = lan.mark()
        req = struct.pack('!HHBBH', 1, 0x0800, 6, 4, 1) + PEER_MAC + ip2b(PEER_IP) + b'\0' * 6 + ip2b(FALLBACK)
        lan.send(eth(BCAST, PEER_MAC, 0x0806, req))
        rep = lan.wait(lambda f: struct.unpack('!H', f[12:14])[0] == 0x0806 and f[20:22] == b'\x00\x02' and f[28:32] == ip2b(FALLBACK) and f[22:28], 5, m)
        ok(rep is not None and rep == lan.vm_mac, 'ARP: 192.168.1.250 is at the server\'s MAC')
        m = lan.mark()
        icmp = struct.pack('!BBHHH', 8, 0, 0, 0x4242, 1) + b'smolos-lan-test'
        icmp = icmp[:2] + struct.pack('!H', csum(icmp)) + icmp[4:]
        lan.send(eth(lan.vm_mac, PEER_MAC, 0x0800, ipv4(PEER_IP, FALLBACK, 1, icmp)))
        pong = lan.wait(lambda f: f[12:14] == b'\x08\x00' and f[23] == 1 and f[34] == 0 and b'smolos-lan-test' in f, 5, m)
        ok(pong is not None, 'ping 192.168.1.250 answers')
        m = lan.mark()
        lan.send(eth(lan.vm_mac, PEER_MAC, 0x0800, ipv4(PEER_IP, FALLBACK, 6, tcp(PEER_IP, FALLBACK, 40123, 5000, 1000, 0, 0x02))))
        synack = lan.wait(lambda f: f[12:14] == b'\x08\x00' and f[23] == 6 and struct.unpack('!HH', f[34:38]) == (5000, 40123) and f[47] & 0x12 == 0x12 and f, 5, m)
        ok(synack is not None, 'TCP: the web admin (port 5000) answers on the fallback address')
        if synack:
            sseq = struct.unpack('!I', synack[38:42])[0]
            lan.send(eth(lan.vm_mac, PEER_MAC, 0x0800, ipv4(PEER_IP, FALLBACK, 6, tcp(PEER_IP, FALLBACK, 40123, 5000, 1001, sseq + 1, 0x14))))
        # 4. mDNS questions
        time.sleep(1.2)                  # (multicast answers: at most one a second)
        m = lan.mark()
        q = dns_query(name)
        lan.send(eth(MDNS_MAC, PEER_MAC, 0x0800, ipv4(PEER_IP, '224.0.0.251', 17, udp(PEER_IP, '224.0.0.251', 5353, 5353, q), ttl=255)))
        r = lan.wait(mdns_answer_for(name, FALLBACK, dst='224.0.0.251'), 3, m)
        ok(r is not None, 'mDNS QM question: answered by multicast with 192.168.1.250')
        m = lan.mark()
        q = dns_query(name.upper().replace('.LOCAL', '.local'), qclass=0x8001)     # (names compare without case)
        lan.send(eth(MDNS_MAC, PEER_MAC, 0x0800, ipv4(PEER_IP, '224.0.0.251', 17, udp(PEER_IP, '224.0.0.251', 5353, 5353, q), ttl=255)))
        r = lan.wait(mdns_answer_for(name, FALLBACK, dst=PEER_IP), 3, m)
        ok(r is not None, 'mDNS QU question (upper case): answered by unicast to the asker')
        m = lan.mark()
        q = dns_query(name, ident=0xBEEF)
        lan.send(eth(MDNS_MAC, PEER_MAC, 0x0800, ipv4(PEER_IP, '224.0.0.251', 17, udp(PEER_IP, '224.0.0.251', 40000, 5353, q))))
        r = lan.wait(mdns_answer_for(name, FALLBACK, dst=PEER_IP, dport=40000), 3, m)
        ok(r is not None and r[1] == 0xBEEF and r[3] and r[3][0][0] == name and r[4][0][3] <= 10,
           'legacy unicast question (port 40000): answered to that port, with the id, the question and a short TTL', r and r[1:4])
        time.sleep(1.2)
        m = lan.mark()
        for nm in (old, 'someone-else.local'):
            q = dns_query(nm)
            lan.send(eth(MDNS_MAC, PEER_MAC, 0x0800, ipv4(PEER_IP, '224.0.0.251', 17, udp(PEER_IP, '224.0.0.251', 5353, 5353, q), ttl=255)))
        r = lan.wait(lambda f: (lambda u: u and parse_dns(u[4])[1] & 0x8000 and u)(udp_of(f, want_sport=5353)), 3, m)
        ok(r is None, 'questions for the old name and another name are not answered', r)
        # rubbish on port 5353 does not stop the responder
        for junk in (b'', b'\x00' * 11, b'\x00\x00\x00\x00\x00\x01' + b'\xc0\x0c' * 20, os.urandom(300),
                     struct.pack('!HHHHHH', 0, 0, 1, 0, 0, 0) + b'\x3f' + b'a' * 10):
            lan.send(eth(MDNS_MAC, PEER_MAC, 0x0800, ipv4(PEER_IP, '224.0.0.251', 17, udp(PEER_IP, '224.0.0.251', 5353, 5353, junk), ttl=255)))
        time.sleep(1.5)
        m = lan.mark()
        q = dns_query(name, qclass=0x8001)
        lan.send(eth(MDNS_MAC, PEER_MAC, 0x0800, ipv4(PEER_IP, '224.0.0.251', 17, udp(PEER_IP, '224.0.0.251', 5353, 5353, q), ttl=255)))
        ok(lan.wait(mdns_answer_for(name, FALLBACK, dst=PEER_IP), 3, m) is not None, 'the responder still answers after malformed packets')
        # 5. a DHCP server appears
        lan.dhcp_on = True
        m = lan.mark()
        vm.wait_serial('leaving the fallback address', 120)
        ok(True, 'a DHCP server appears: the server leaves the fallback address')
        r = lan.wait(mdns_answer_for(name, DHCP_IP, dst='224.0.0.251'), 30, m)
        ok(r is not None and 'DISCOVER' in lan.dhcp_log and 'REQUEST' in lan.dhcp_log,
           'the name is announced again with the DHCP address 192.168.1.77', lan.dhcp_log)
        m = lan.mark()
        icmp = struct.pack('!BBHHH', 8, 0, 0, 0x4242, 2) + b'smolos-lan-test2'
        icmp = icmp[:2] + struct.pack('!H', csum(icmp)) + icmp[4:]
        lan.send(eth(lan.vm_mac, PEER_MAC, 0x0800, ipv4(PEER_IP, DHCP_IP, 1, icmp)))
        ok(lan.wait(lambda f: f[12:14] == b'\x08\x00' and f[23] == 1 and b'smolos-lan-test2' in f, 5, m) is not None,
           'ping 192.168.1.77 answers')
        sl = vm.serial()
        ok('[fault]' not in sl and 'panic' not in sl.lower(), 'no kernel fault')
    finally:
        with open(os.path.join(out, 'lan-serial.log'), 'w') as f:
            f.write(vm.serial())
        vm.stop()


def main():
    img, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    try:
        run(img, out)
    except Exception as e:
        ok(False, 'the LAN test ran to its end', repr(e))
    lines.append('test_lan: %d passed, %d failed' % (passed, failed))
    print(lines[-1])
    with open(os.path.join(out, 'checks.txt'), 'w') as f:
        f.write('\n'.join(lines) + '\n')
    return 0 if failed == 0 else 1


if __name__ == '__main__':
    sys.exit(main())
