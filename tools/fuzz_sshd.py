#!/usr/bin/env python3
"""Pre-authentication fuzzer for the SmolOS sshd (tools/fuzz_sshd.py).

Run the host build (build/host_sshd_asan, see tools/daemon_host.c) on
port 2222, then: python3 tools/fuzz_sshd.py [rounds]. Every round opens a
connection and sends one of: a broken version line, random bytes after a
good version line, a KEXINIT with random or truncated name lists, or a
KEX_ECDH_INIT with a bad key, each as a well-framed plaintext packet or
with a broken length. The server must answer or disconnect, never crash
(AddressSanitizer aborts the process on any memory error)."""
import os, random, socket, struct, sys, time

PORT = 2222

def packet(payload, bad_len=False):
    pad = 8 - ((5 + len(payload)) % 8)
    if pad < 4:
        pad += 8
    body = bytes([pad]) + payload + os.urandom(pad)
    ln = len(body)
    if bad_len:
        ln = random.choice([0, 1, 4, 0xFFFFFFFF, 35001, random.randrange(1 << 32)])
    return struct.pack('>I', ln) + body

def sstr(b):
    return struct.pack('>I', len(b)) + b

def kexinit(mut):
    lists = [b'curve25519-sha256,kex-strict-c-v00@openssh.com', b'ssh-ed25519',
             b'chacha20-poly1305@openssh.com', b'chacha20-poly1305@openssh.com',
             b'hmac-sha2-256', b'hmac-sha2-256', b'none', b'none', b'', b'']
    if mut:
        i = random.randrange(10)
        lists[i] = random.choice([os.urandom(random.randrange(0, 300)), b',' * 50, b'a' * 2000, b''])
    p = bytes([20]) + os.urandom(16) + b''.join(sstr(x) for x in lists) + bytes([random.randrange(2)]) + b'\0\0\0\0'
    if mut and random.random() < 0.3:
        p = p[:random.randrange(1, len(p))]
    if mut and random.random() < 0.2:
        p = p[:17] + struct.pack('>I', random.randrange(1 << 32)) + p[21:]
    return p

def one(rnd):
    s = socket.create_connection(('127.0.0.1', PORT), timeout=3)
    try:
        s.recv(256)
        kind = rnd % 6
        if kind == 0:
            s.sendall(random.choice([os.urandom(300), b'SSH-1.5-x\r\n', b'SSH-2.0-' + b'x' * 400 + b'\r\n', b'\r\n' * 10]))
        else:
            s.sendall(b'SSH-2.0-fuzz\r\n')
            if kind == 1:
                s.sendall(os.urandom(random.randrange(1, 2000)))
            elif kind == 2:
                s.sendall(packet(kexinit(True), bad_len=random.random() < 0.3))
            elif kind == 3:
                s.sendall(packet(kexinit(False)))
                key = os.urandom(random.choice([0, 1, 31, 32, 33, 64]))
                if random.random() < 0.2:
                    key = b'\0' * 32
                s.sendall(packet(bytes([30]) + sstr(key)))
            elif kind == 4:
                s.sendall(packet(bytes([random.randrange(256)]) + os.urandom(random.randrange(0, 64))))
            else:
                s.sendall(packet(kexinit(False)) + packet(bytes([30]) + sstr(os.urandom(32))) + os.urandom(random.randrange(4, 200)))
        s.settimeout(1)
        try:
            while s.recv(4096):
                pass
        except socket.timeout:
            pass
    except (ConnectionResetError, BrokenPipeError):
        pass
    finally:
        s.close()

rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 300
random.seed(1)
for r in range(rounds):
    try:
        one(r)
    except (ConnectionRefusedError, socket.timeout) as e:
        print('server gone after round', r, e)
        sys.exit(1)
print('ok:', rounds, 'fuzz connections, server still answering')
