#!/usr/bin/env python3
"""Tiny SNTP server for tests (tools/qemu_net.txt): python3 tools/ntpserver.py [port]

Answers every NTP client packet with the host's clock (RFC 4330 server
mode, stratum 2). Under QEMU user networking the guest reaches it at
10.0.2.2:<port> (SmolOS: services ntpserver 10.0.2.2:1123).
"""
import socket, struct, sys, time

NTP_EPOCH = 2208988800

def ts(t):
    return struct.pack('>II', int(t) + NTP_EPOCH, int((t % 1) * (1 << 32)))

def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 1123
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(('0.0.0.0', port))
    while True:
        data, addr = s.recvfrom(512)
        if len(data) < 48:
            continue
        rx = time.time()
        vn = (data[0] >> 3) & 7 or 4
        head = struct.pack('>BBbb', (0 << 6) | (vn << 3) | 4, 2, 6, -20) + struct.pack('>II', 0, 0) + b'LOCL'
        out = head + ts(rx) + data[40:48] + ts(rx) + ts(time.time())
        s.sendto(out, addr)
        print('answered', addr, flush=True)

if __name__ == '__main__':
    main()
