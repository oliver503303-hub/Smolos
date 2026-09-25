#!/usr/bin/env python3
"""Tiny SNTP server for tests (tools/qemu_net.txt): python3 tools/ntpserver.py [port] [--forge]

Answers every NTP client packet with the host's clock (RFC 4330 server
mode, stratum 2). Under QEMU user networking the guest reaches it at
10.0.2.2:<port> (SmolOS: services ntpserver 10.0.2.2:1123).

--forge (v5.5 security check): before each real answer, send two forged
ones the client must ignore: one from the right address and port but not
answering its request (originate time zero, clock 2031-01-01), and one
answering it but from another port (clock 2032-01-01). tools/run_regression.sh
then checks the clock was set to this year.
"""
import socket, struct, sys, time

NTP_EPOCH = 2208988800

def ts(t):
    return struct.pack('>II', int(t) + NTP_EPOCH, int((t % 1) * (1 << 32)))

def answer(vn, originate, t):
    head = struct.pack('>BBbb', (0 << 6) | (vn << 3) | 4, 2, 6, -20) + struct.pack('>II', 0, 0) + b'LOCL'
    return head + ts(t) + originate + ts(t) + ts(t)

def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    forge = '--forge' in sys.argv
    port = int(args[0]) if args else 1123
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(('0.0.0.0', port))
    other = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    other.bind(('0.0.0.0', port + 1))
    while True:
        data, addr = s.recvfrom(512)
        if len(data) < 48:
            continue
        rx = time.time()
        vn = (data[0] >> 3) & 7 or 4
        if forge:
            s.sendto(answer(vn, b'\0' * 8, 1924992000.0), addr)          # 2031-01-01, not an answer to this request
            other.sendto(answer(vn, data[40:48], 1956528000.0), addr)    # 2032-01-01, from another port
            time.sleep(0.05)
            print('forged two answers for', addr, flush=True)
        s.sendto(answer(vn, data[40:48], rx), addr)
        print('answered', addr, flush=True)

if __name__ == '__main__':
    main()
