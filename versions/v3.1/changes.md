# SmolOS v3.1 — changes vs v3.0

A network-only release. Desktop chrome, apps, SmolFS layout, MBR
partition table and bootloaders are byte-for-byte the same as v3.0; the
kernel differs only in `net.c`, `net_proto.c`, `net.h` and the Network
app, plus the version string (`3.0` → `3.1`).

Motivation: the next planned features (an SMB client, a web browser)
sit on top of this path, so it was audited, fuzzed and hardened first.

## Fuzzing

`tools/fuzz_netproto.c` compiles the kernel's `net_proto.c` on the host
with stubbed driver entry points and feeds `net_proto_rx()` random and
mutated Ethernet frames (raw bytes, ARP, ICMP echo, DNS replies on the
pending port, DHCP replies in every client state, random UDP, random
IPv4 with random header lengths, all with random truncation) under
AddressSanitizer + UBSan. 2.5 M frames on the v3.0 parsers found no
memory-safety bug and one undefined-behaviour bug (signed shift in the
DHCP option decoder). The same run on the v3.1 parsers is clean.

## Security fixes

| Area | Before | After |
| ---- | ------ | ----- |
| ARP cache | any frame from the LAN (unsolicited ARP, or plain IP traffic via passive learning) overwrote the cached MAC for any IP, including the gateway — trivial man-in-the-middle | passive information only fills empty slots; a binding is replaced only by an ARP reply to a request we sent for that IP within 3 s; zero/broadcast/multicast/our-own MACs never learned; an ARP claiming our IP is logged as a conflict; eviction is round-robin and never evicts the gateway |
| ARP requests | one request per dropped datagram, plus a second copy sent to MAC 00:00:00:00:00:00 | one broadcast request, rate-limited to 100 ms per target |
| IPv4 | header checksum ignored; fragments parsed as whole datagrams | checksum verified; any fragment dropped |
| ICMP echo | answered any source address | not answered for 0.0.0.0, broadcast, multicast or our own address (reflection/amplification) |
| DNS replies | any UDP datagram to any port ≥ 49152 with the right 16-bit ID was accepted | must come from the configured resolver, to the exact ephemeral port we used, with QR set and RCODE 0; non-unicast answers rejected |
| DNS names | names > 63 chars were sent whole but truncated for retries/caching (re-queried on every call) | validated: `[A-Za-z0-9.-]`, ≤ 63 chars |
| DHCP | offered address unchecked; NAK ignored (REQUEST re-sent forever); lease length hard-coded 1 h; retransmit every 2 s forever | offered/acked address must be unicast; NAK restarts discovery; option 51 parsed and clamped (60 s – 7 d); backoff 2/4/8/16 s; an unanswered renew drops the address at lease expiry; a renew that changes the address flushes the ARP cache |
| virtio-net | trusted the device's used-ring id/len; a repeated id double-linked the TX free list | RX id must be one of our descriptors, buffer must be one of ours, length must fit; TX descriptors freed only if in flight; both drain loops bounded |

## Reliability fixes

- Negative DNS answers (NXDOMAIN, no A record) are cached for 5 s and
  reported through `net_resolve()` returning -1; the Network app prints
  "could not resolve (no such host)" at once instead of re-sending the
  query every 100 ms and timing out after 5 s.
- The first ping to a host with no ARP entry was reported as "failed";
  it is now retried every 200 ms until ARP resolves, and the RTT is
  measured from the real send.
- DNS/ping state shared between the WM task and the net task is updated
  under `cli`.
- Signed-shift undefined behaviour in the DHCP option decoder.

## Verified

- Host fuzzer: 2.5 M frames, ASan/UBSan clean.
- QEMU 8.2 (user-mode network): DHCP binds with the server's lease
  (86400 s), ping to the gateway replies, `example.com` resolves through
  the slirp resolver, `nope.invalid` reports "no such host" immediately.
  (Pinging an Internet host times out because QEMU's user-mode network
  cannot forward ICMP from this environment — not a SmolOS issue.)
- Desktop smoke script (login, Start menu, Notepad, Minesweeper,
  Calculator, Control Panel, Turn Off dialog, soak) unchanged from v3.0.

## Still to do before SMB / a browser

- There is no TCP in the desktop build (the Pi-hole flavour has a
  passive listener only). A TCP client with retransmission, a receive
  window and a socket-like API is the next milestone.
- No IP reassembly (fragments are dropped), no IPv6, no UDP checksum
  verification on receive.
