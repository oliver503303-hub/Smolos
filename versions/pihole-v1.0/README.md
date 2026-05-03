# SmolOS Pi-hole Edition v1.0

A **headless DNS sinkhole** built on the SmolOS v1.0 kernel — same boot
loader, same disk layout, same Proxmox VM spec, but the framebuffer
boots straight into a status panel and the network task hands every
inbound UDP/53 query to a built-in DNS responder. No login, no window
manager, no apps. The single job is to answer DNS.

This is the first release on the **`pihole-vMAJOR.MINOR`** line. It
runs in parallel with the regular `vMAJOR.MINOR` SmolOS releases —
they share a kernel tree but ship different binaries.

## What it does

- **Listens on UDP/53** for DNS A/AAAA queries from any client on the
  same Layer-2 LAN segment as the VM.
- **Suffix-matches** each query against an in-memory blocklist of 43
  ad-tech / telemetry domains (`doubleclick.net`, `googlesyndication.com`,
  `telemetry.microsoft.com`, etc.). Subdomain hits also block, so
  `pixel.googlesyndication.com` is blocked by the entry
  `googlesyndication.com`.
- **Sinkholes** matched queries with `0.0.0.0` (A) or `::` (AAAA),
  TTL 60. Anything else is **forwarded** to the upstream DNS server
  the VM learned by DHCP (`net_dns_ip()`), and the upstream's reply
  is relayed verbatim back to the client.
- **Falls back** to NXDOMAIN on a 3-second forward timeout or when no
  upstream is configured, so a misconfigured VM still gives clients
  a quick, deterministic answer instead of leaving them hanging.
- **Logs** every query to COM1 serial (`[pihole] status=...`) and a
  rolling 16-entry recent-queries panel on the framebuffer.

## Reliability features

This is the **`super-reliable`** target — see `changes.md` for the
full list. The headline items:

- **Fixed-size forward table** (32 outstanding upstream queries). Once
  full, new queries are dropped with a counter bump rather than being
  queued unboundedly. Saturation under attack is graceful.
- **Bounded DNS parser**. Every label-length read is bounds-checked;
  pointers are refused in the question section; oversized labels
  truncate the parse instead of overflowing the static decode buffer.
- **Watchdog task**. If the main loop's heartbeat counter doesn't
  advance for 30 seconds the watchdog calls `power_reboot()`, so a
  wedged box auto-recovers without human intervention.
- **Passive ARP learning**. The first reply to every client is sent
  to a MAC the kernel learned from the inbound query's Ethernet
  source — no ARP-resolution round trip on the request path. (This
  fix landed in the shared kernel; the desktop edition benefits too.)
- **Mandatory net bring-up**. Boot panics if no NIC is detected, so
  a misconfigured VM fails fast and visibly instead of pretending to
  serve DNS while having no link.
- **Zero allocator on the hot path**. Every reply buffer is on-stack
  inside the UDP RX hook; no `kmalloc` is reachable from a query.

## Files in this folder

- `README.md`   — this file.
- `BUILD.md`    — toolchain install + `make PIHOLE=1` build steps.
- `proxmox.md`  — full Proxmox VM spec for booting the shipped ISO.
- `specs.md`    — minimum and recommended hardware/VM specs.
- `changes.md`  — itemised differences vs SmolOS v1.0 (desktop edition).
- `Makefile`    — frozen build pipeline copy.
- `src/`        — full kernel + boot source snapshot at this release.
- `smolos-pihole-v1.0.iso`  — BIOS-bootable El-Torito ISO of the Pi-hole edition.
- `smolos-pihole-v1.0.img`  — raw bootable disk image (64 MiB).

## Quick start (Proxmox)

1. Upload `smolos-pihole-v1.0.iso` to your Proxmox node's `local:iso/` storage.
2. Create a VM matching `proxmox.md` (SeaBIOS, 1 GiB RAM, 1 vCPU,
   virtio-net-pci, IDE CD = `local:iso/smolos-pihole-v1.0.iso`, IDE disk = 32 GiB).
3. **Boot it.** Proxmox's noVNC console will show the status panel
   within a couple of seconds.
4. Read the IP address off the panel (or off the serial console under
   Hardware → Serial → console).
5. Point a downstream client's DNS at that IP and watch the
   "Recent queries" panel fill in.

## Quick start (QEMU)

```bash
make PIHOLE=1
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-pihole.img,if=ide \
    -m 1024 -serial stdio \
    -nic user,model=virtio-net-pci,hostfwd=udp::5353-:53
# in another terminal:
dig @127.0.0.1 -p 5353 ads.example.com  # blocked: 0.0.0.0
dig @127.0.0.1 -p 5353 example.com      # forwarded to upstream
```

Or `make run-pihole`, which wraps the same QEMU invocation.

## Status panel

```
SmolOS Pi-hole Edition v1.0                       DNS sinkhole

Status:   online
IP:       10.0.2.15
Gateway:  10.0.2.2
Upstream: 10.0.2.3
Uptime:   42s
─────────────────────────────────────────────────────────────
Queries:    187
Blocked:    34   (18%)
Forwarded:  150
Failed:     3
Blocklist:  43 entries
─────────────────────────────────────────────────────────────
Recent queries
  BLOCK   10.0.2.15        ads.googlesyndication.com
  fwd     10.0.2.15        example.com
  fwd     10.0.2.15        ubuntu.com
  ...
```

The same information is logged once every 5 s on COM1, so a Proxmox
serial-console attached operator can see it without VNC.

## What does NOT work

- **TCP DNS.** SmolOS has no TCP. Big EDNS0 / TSIG replies that don't
  fit in a 512-byte UDP datagram won't be delivered. In practice
  ad-blocking workloads stay well under this limit; full recursive
  fallback is out of scope.
- **DNSSEC validation.** Replies are relayed unchanged from upstream.
  If you trust the upstream, you trust the chain.
- **Persistent blocklist.** v1.0 blocklist is compiled-in. Future
  pihole-v1.x releases will add a SmolFS-loaded `pihole.blocklist`
  override.
- **Per-client stats.** Stats are global across all clients.
- **Multi-CPU.** Single-vCPU only — same as the rest of SmolOS.
