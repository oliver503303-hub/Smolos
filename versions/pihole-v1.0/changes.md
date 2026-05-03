# SmolOS Pi-hole Edition v1.0 — changes vs SmolOS v1.0 (desktop)

This release ships from the same kernel tree as the v1.0 desktop
edition, so all the desktop-edition v1.0 fixes apply (entry.asm
BSS-bug, vmm null-table check, printf width cap, smolfs bounded
name compare, kbd reader barrier, wm app registry bump). The list
below is what the Pi-hole edition adds *on top* of that.

## Added

1. **Headless boot path (`-DPIHOLE_BUILD`).** When kmain is compiled
   with that flag it skips `draw_splash`, `do_login`, and the WM task
   spawn. Instead it spawns:
   - `pihole`  — main task: heartbeat + framebuffer status panel +
     forward-table tick + serial status line.
   - `piwd`    — watchdog: panics-and-resets if the heartbeat stalls
     for 30 seconds.
   - `net`     — same as desktop, but **mandatory**. `kmain` panics if
     the NIC isn't present.
   The desktop-edition build is unchanged when the flag is omitted.

2. **DNS sinkhole responder (`pihole.c`, `pihole.h`).** ~470 lines.
   Listens on UDP/53 via a UDP RX hook (`net_set_udp_hook`). For each
   inbound A/AAAA query:
   - Parses the QNAME with strict bounds checks (rejects pointers in
     the question section, oversized labels, untruncated headers).
   - Suffix-matches the decoded name against a 43-entry compile-time
     blocklist (case-insensitive, label-aligned).
   - Blocked → synthesises an A=0.0.0.0 / AAAA=:: reply (TTL 60).
   - Allowed → relays to `net_dns_ip()` from a fixed ephemeral port
     `50000+slot`, holds slot state for 3 s, relays the upstream
     reply verbatim back to the original client.
   - Forward timeout → synthesises NXDOMAIN to the client.
   Tracks `total / blocked / forwarded / failed` counters and a
   16-entry rolling log of recent queries.

3. **`net_send_udp()` exported.** Was a static helper inside
   `net_proto.c`; now exposed in `net.h` so the Pi-hole responder
   can ship replies and forward queries through it. Backwards-
   compatible: the old static `send_udp` callers inside the file
   still go through the same path via an inline alias.

4. **UDP RX hook (`net_set_udp_hook`).** New optional callback
   in `net_proto.c`'s `handle_udp`. If installed, it sees every
   inbound UDP datagram (`src_ip`, `src_port`, `dst_port`, body)
   *before* the built-in DHCP/DNS-client dispatch. A non-zero
   return suppresses the built-in handlers, so the Pi-hole reply
   path doesn't accidentally feed its own forwarder replies into
   the kernel's DNS *client* state machine.

5. **Passive ARP learning** (`net_proto.c`'s `handle_ip`). The
   sender's MAC is dropped into the ARP cache for any in-subnet
   IPv4 packet we receive. This lets the Pi-hole responder ship
   the first reply to a brand-new client without first triggering
   an ARP-resolution round trip (which `eth_send_ip` would
   otherwise drop the response packet for). Only learns for
   in-subnet IPs to avoid mapping off-LAN addresses to the
   gateway's MAC. Benefits the desktop edition too — pings to
   freshly-seen LAN hosts now succeed on the first attempt.

6. **`make pihole` / `make run-pihole` targets.** Convenience
   wrappers that clean, rebuild with `PIHOLE=1`, and (for `run-`)
   launch QEMU with `hostfwd=udp::5353-:53` so a host
   `dig @127.0.0.1 -p 5353` round-trips through the sinkhole.

## Reliability touches

- **Bounded forward table.** 32 outstanding upstream queries max.
  Saturation drops new queries (counter bumps) instead of allocating
  unbounded state.
- **No allocator on the hot path.** Every reply / forward buffer is
  on-stack. `pihole.c` never calls `kmalloc`.
- **DNS parser hardening.** Refuses pointers in QNAME, caps label
  length at 63, rejects names > 253 bytes, NUL-terminates output
  buffers, refuses control characters in labels.
- **Forward timeout → NXDOMAIN.** Slot-expiry tick walks the table
  every loop iteration; expired slots send a synthesised NXDOMAIN
  to the client. No wedged "client retries forever" state.
- **Boot-time fail-fast.** `kmain` panics if the NIC isn't present
  *before* the scheduler starts, so a misconfigured VM dies during
  boot instead of looking healthy and answering nothing.
- **Watchdog auto-reset.** If the main task heartbeat doesn't
  advance for 30 s the watchdog calls `power_reboot()`. Pairs with
  Proxmox's "Start at boot" so a wedged VM self-heals.
- **`net_send_udp` checks for `g_ip` before sending.** Callers
  during pre-DHCP windows now get an early `-1` instead of
  emitting a packet with `src=0.0.0.0`.

## Removed (in this build path only)

- `draw_splash`, `do_login`, `draw_login_chrome`, `delay`, `logo`
  — all wrapped in `#ifndef PIHOLE_BUILD` so they're not even
  compiled into the Pi-hole binary. Saves a few KiB.
- `wm_main_task` is *linked* (every app .c file still compiles into
  the kernel) but never *spawned* in the Pi-hole boot path. The WM
  is not exposed to the operator at all in v1.0.

## Known issues remaining

- **Compiled-in blocklist only.** v1.0 has no way to override the
  43-entry list. A pihole-v1.x release will load `pihole.blocklist`
  from SmolFS at boot.
- **No web UI.** The Pi-hole-the-Linux-distro ships a PHP admin
  panel; SmolOS doesn't have HTTP, so the framebuffer status
  panel + serial log are the only operator interfaces.
- **No DHCP server feature.** Real Pi-hole can also lease IPs.
  SmolOS only has a DHCP *client*.
- **Stats reset on reboot.** No persistence for counters in v1.0.
- **No regex or wildcard blocklist.** Suffix match only.
- **Single recursive upstream.** Whatever DHCP option 6 hands us is
  the only upstream resolver. No round-robin, no failover.

## Files added

```
src/kernel/pihole.h       new (~70 LOC)
src/kernel/pihole.c       new (~470 LOC)
```

## Files modified vs desktop v1.0

```
src/kernel/net.h          + net_send_udp prototype + UDP-RX-hook prototype
src/kernel/net_proto.c    static send_udp -> net_send_udp; UDP hook;
                          passive-ARP learning
src/kernel/kernel.c       PIHOLE_BUILD path (skip splash/login,
                          spawn pihole + watchdog instead of WM)
Makefile                  PIHOLE=1 toggles -DPIHOLE_BUILD; pihole +
                          run-pihole convenience targets
```

Nothing else in `src/kernel/` is touched. The disk image / SmolFS
layout / boot loader stay byte-identical to the desktop edition.
