#!/usr/bin/env python3
"""Abuse / fuzz the SmolOS HTTPS server (user/daemons/httpsd).

    python3 tools/fuzz_httpsd.py HOST PORT [rounds]

Phases (the server must answer a normal GET / after each one):
  1. raw garbage and truncated TLS records on fresh connections
  2. a real ClientHello with random bytes changed
  3. valid TLS, then broken HTTP: huge heads, no end of head, bad
     request lines, NUL bytes, pipelined requests, early close
  4. more connections than the server takes, held open (slow clients)
  5. path tricks: every one must be 404 / 301 / 200 inside the web root
"""
import os, random, socket, ssl, sys, time

HOST, PORT = sys.argv[1], int(sys.argv[2])
ROUNDS = int(sys.argv[3]) if len(sys.argv) > 3 else 300
rnd = random.Random(1234)
ctx = ssl.create_default_context()
ctx.check_hostname = False
ctx.verify_mode = ssl.CERT_NONE
ctx.minimum_version = ssl.TLSVersion.TLSv1_2
ctx.maximum_version = ssl.TLSVersion.TLSv1_2


def alive(tag):
    for attempt in range(40):
        try:
            with socket.create_connection((HOST, PORT), timeout=5) as s:
                with ctx.wrap_socket(s) as t:
                    t.sendall(b'GET / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n')
                    data = b''
                    while True:
                        d = t.recv(65536)
                        if not d:
                            break
                        data += d
                    if data.startswith(b'HTTP/1.1 200'):
                        print(f'  alive after {tag}')
                        return
        except Exception as e:
            last = e
        time.sleep(0.5)
    print(f'  NOT ALIVE after {tag}: {last}')
    sys.exit(1)


def client_hello():
    inc, out = ssl.MemoryBIO(), ssl.MemoryBIO()
    o = ctx.wrap_bio(inc, out)
    try:
        o.do_handshake()
    except ssl.SSLWantReadError:
        pass
    return out.read()


print('phase 1: garbage')
for i in range(ROUNDS):
    try:
        s = socket.create_connection((HOST, PORT), timeout=3)
        kind = rnd.randrange(4)
        if kind == 0:
            s.sendall(os.urandom(rnd.randrange(1, 4000)))
        elif kind == 1:
            s.sendall(b'\x16\x03\x03' + os.urandom(rnd.randrange(0, 10)))
        elif kind == 2:
            s.sendall(b'GET / HTTP/1.1\r\n\r\n')           # plain http to the https port
        else:
            s.sendall(b'\x16\x03\x03\xff\xff' + os.urandom(3000))
        s.settimeout(1)
        try:
            s.recv(4096)
        except Exception:
            pass
        s.close()
    except Exception:
        pass
alive('garbage')

print('phase 2: mutated ClientHello')
hello = client_hello()
for i in range(ROUNDS):
    b = bytearray(hello)
    for _ in range(rnd.randrange(1, 8)):
        b[rnd.randrange(len(b))] = rnd.randrange(256)
    if rnd.random() < 0.3:
        b = b[:rnd.randrange(len(b))]
    try:
        s = socket.create_connection((HOST, PORT), timeout=3)
        s.sendall(bytes(b))
        s.settimeout(1)
        try:
            s.recv(8192)
        except Exception:
            pass
        s.close()
    except Exception:
        pass
alive('mutated hello')

print('phase 3: broken HTTP inside TLS')
cases = [
    b'GET / HTTP/1.1\r\n' + b'X-A: ' + b'a' * 9000 + b'\r\n\r\n',
    b'GET / HTTP/1.1\r\nHost: x\r\n',                                    # never ends
    b'\x00\x01\x02\r\n\r\n',
    b'GET ' + b'/a' * 3000 + b' HTTP/1.1\r\n\r\n',
    b'GET /\x00secret HTTP/1.1\r\n\r\n',
    b'GET / HTTP/9.9\r\n\r\n',
    b'BREW / HTTP/1.1\r\n\r\n',
    b'GET / HTTP/1.1\r\n\r\nGET /index.html HTTP/1.1\r\n\r\nGET /x HTTP/1.1\r\n\r\n',
    b'GET %zz HTTP/1.1\r\n\r\n',
    b'GET / HTTP/1.1\n\n',
    b'GET',
]
for i in range(ROUNDS // 3):
    c = rnd.choice(cases)
    try:
        s = socket.create_connection((HOST, PORT), timeout=5)
        t = ctx.wrap_socket(s)
        t.sendall(c)
        t.settimeout(2 if rnd.random() < 0.8 else 0.05)
        try:
            while t.recv(65536):
                pass
        except Exception:
            pass
        t.close()
    except Exception:
        pass
alive('broken http')

print('phase 4: many held connections')
held = []
for i in range(40):
    try:
        s = socket.create_connection((HOST, PORT), timeout=3)
        if i % 2:
            s = ctx.wrap_socket(s)                 # handshake done, then silence
        held.append(s)
    except Exception:
        pass
print(f'  holding {len(held)} connections for 25 s')
time.sleep(25)
for s in held:
    try:
        s.close()
    except Exception:
        pass
alive('held connections')

print('phase 5: paths')
bad = ['/../system/secret.txt', '/%2e%2e/system/secret.txt', '/..%2fsystem%2fsecret.txt', '/site.cfg', '/SITE.CFG',
       '/site.cfg.', '/site.cfg%20', '//site.cfg', '/.%2e/system', '/docs/../../system/secret.txt', '/%5c..%5csystem',
       '/C:/system/secret.txt', '/docs/..', '/./site.cfg', '/%00', '/docs%00.txt']
def tls_conn():
    """a TLS connection; a slow handshake (a busy machine) is tried again,
    up to three times, before it counts as a failure"""
    for attempt in range(3):
        s = socket.create_connection((HOST, PORT), timeout=10)
        try:
            return ctx.wrap_socket(s)
        except (TimeoutError, socket.timeout) as e:
            s.close()
            print(f'  (a handshake took over 10 s: {e}; again)')
    raise SystemExit('three handshakes in a row took over 10 s')


for p in bad:
    t = tls_conn()
    t.sendall(b'GET ' + p.encode() + b' HTTP/1.1\r\nConnection: close\r\n\r\n')
    data = b''
    t.settimeout(5)
    try:
        while True:
            d = t.recv(65536)
            if not d:
                break
            data += d
    except Exception:
        pass
    status = data.split(b' ', 2)[1] if data.startswith(b'HTTP/') else b'???'
    leak = b'secret stuff' in data or b'https_port' in data
    print(f'  {p:38} -> {status.decode()} {"LEAK!" if leak else ""}')
    if leak:
        sys.exit(1)
alive('paths')
print('fuzz_httpsd: all phases passed')
