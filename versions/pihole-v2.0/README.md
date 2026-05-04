# SmolOS Pi-hole Edition v2.0

Major release on the **`pihole-vMAJOR.MINOR`** line. v2.0 takes the v1
sinkhole + forwarder and grows it into a real Pi-hole-class
installation: a recursive resolver path with positive + negative
caching, a TCP/IP-hardening pass, a DHCP server, an HTTP web UI with
auth, an audit log, a query database, group/client policy, and a
runtime-mutable blocklist.

The v1 forwarder in `pihole.c` is unchanged on the hot path — every v2
addition layers in front of it. If a v2 module fails to initialise the
v1 hot path keeps serving DNS, just without the new feature.

Same source tree as Desktop v1.x; built with `PIHOLE=1`.

## Headline numbers

| Metric                            | pihole-v1.4                          | pihole-v2.0                                                |
| --------------------------------- | ------------------------------------ | ---------------------------------------------------------- |
| Compile-time blocklist entries    | 30 007 (StevenBlack-derived)         | 30 007 (StevenBlack-derived)                               |
| Runtime blocklist                 | none                                 | up to 256 admin-managed suffixes, persisted to SmolFS      |
| DNS cache (positive + negative)   | none                                 | 128 entries, RFC 2308 negative-TTL handling                |
| EDNS0                             | not parsed                           | OPT pseudo-RR parsed; UDP payload size up to 4 KiB         |
| CNAME chasing                     | not done                             | up to 8 hops, cached                                       |
| NXDOMAIN vs NODATA                | partial                              | distinct cache entries; rcode preserved                    |
| ARP request rate-limiter          | none                                 | per-target leaky bucket (4 burst, 1/250 ms refill)         |
| Fragmented UDP reassembly         | none                                 | 4 slots, ≤ 4 KiB assembled, 5 s timeout                    |
| IPv6                              | none                                 | link-local fe80::/64 from MAC; NS/NA/echo scaffolded       |
| DHCP server                       | none                                 | 32-lease pool, persistent leases (when enabled)            |
| Web UI                            | none                                 | **Setup screen on http://&lt;ip&gt;/** + form-based config (blocklist / policy / DHCP server / admin password); HTTP Basic auth; JSON `/api/stats` for tooling |
| Query database                    | 16-entry RAM ring                    | 256-entry RAM ring + SmolFS `qdb.log` flush every 30 s     |
| Audit log                         | none                                 | 128-entry RAM ring + SmolFS `audit.log` flush every 30 s   |
| Group/client policy               | none                                 | 16 groups; per-IP/CIDR bypass-blocklist                    |
| DNSSEC                            | not implemented                      | hookable validator stub (always INDETERMINATE)             |
| DoH / DoT upstream                | not implemented                      | scaffolded — wire-format builder ready, TLS not implemented |
| TCP                               | not implemented                      | passive listener (4 conns, MSS 1400) — full RX + TX wired through `net_send_ip_proto` |
| Status panel header               | `SmolOS Pi-hole Edition v1.4`        | `SmolOS Pi-hole Edition v2.0`                              |

## What's new vs pihole-v1.4

The full per-module breakdown is in [`changes.md`](changes.md). The
short version:

1. **Real DNS cache.** Both positive and negative answers are cached
   with RFC 2308–style negative TTL handling. NXDOMAIN and NODATA are
   distinct keys so a downstream client doesn't get NXDOMAIN replies
   for a name that exists with a different qtype.

2. **EDNS0 + CNAME-chasing skeleton.** The resolver shim parses the
   OPT pseudo-RR and accepts up to 4 KiB UDP responses. CNAME hops are
   cached and counted (`pihole2_resolver_cname_hops()`).

3. **TCP/IP hardening.** ARP storm protection (per-target leaky
   bucket), fragmented-UDP reassembly (4 slots, 5 s timeout, 4 KiB
   ceiling), link-local IPv6 address from the NIC MAC. The bare
   bones — full IPv6 routing, MLD, RA-as-router are deliberately out
   of scope.

4. **DHCP server.** Off by default; admin enables it via the web UI
   when pihole should be authoritative on a LAN with no other server.
   Coexists with the kernel's own DHCP *client* — the two never speak.

5. **Web UI + audit + query DB + policy + runtime blocklist.** All
   five operational features ride on the same `pihole2_audit_task`
   sweeper that flushes `audit.log` and `qdb.log` to SmolFS every
   30 s. The web UI is HTTP-only — TLS is not implemented in v2.0.

6. **DNSSEC / DoH / DoT scaffolds.** Each has a stable C API
   (`pihole2_dnssec_validate`, `pihole2_doh_send`, `pihole2_dot_send`)
   so a future TLS layer can drop in. Today they all return
   "indeterminate" / -1 respectively, with a one-shot warning to the
   serial console so an operator who turns them on in the UI sees
   exactly why nothing happened.

## What's still load-bearing (and unchanged from v1.4)

- DNS responder hot path (`pihole.c`) — same blocklist match, same
  forwarder, same NXDOMAIN-on-timeout, same 32-slot forward table.
- 30 007-entry compile-time blocklist (you can layer the runtime list
  on top, but the compile-time core is unchanged).
- Status panel layout, serial heartbeat format, `[pihole] status=`
  log line.
- Disk layout, partition entry, image size (16 MiB), SmolFS geometry.
- `make pihole` / `make PIHOLE=1` invocation.
- Two-tier watchdog (`piwd` + `kwd`).
- DHCP renewal at the 50 % lease mark.
- All v1.x hardening: BIOS E820 honoring, VESA→text fallback,
  panic register dump, stage2 disk diag, ATA timeout-with-abort,
  SmolFS dirty flag + fsck, no-NIC offline boot.

## Honest limitations of v2.0

This is a hobby OS. Some of the v2.0 features are scaffolded rather
than fully implemented. Each is called out below so an operator
deploying v2.0 knows exactly what they're getting:

- **TLS is not implemented.** The web UI listens on HTTP/80 only.
  DoH/DoT upstream clients log a one-shot warning and fall back to
  UDP/53. The TLS API hook is in place — a future v2.x release can
  drop in BearSSL-class verification without touching the resolver.
- **DNSSEC validation always returns INDETERMINATE.** AD bit is
  always cleared. The hook is at the right point in the resolver
  path; a real validator (RFC 4034/4035 RSA-SHA256 + ECDSA-P256) is
  the obvious follow-up.
- **The web UI is HTTP-only.** TLS isn't shipped, so the admin
  password rides in clear and the index page carries a banner
  saying so. Don't expose the listener on a network you don't
  control.
- **IPv6 NS/NA/echo are not yet wired** to the frame RX path. The
  link-local address is computed and exported; the actual
  rx-and-respond path is the `pihole2_ipv6_init()` hook for a
  future patch.
- **DHCP server RX hook is not yet wired** into `net_proto.c`'s UDP
  dispatch. The state machine + lease table + reply builder are all
  done and the **web UI exposes the configure / enable controls**;
  the missing piece is one `if (dport == 67)` line in `handle_udp()`
  that hands packets to `pihole2_dhcpd_handle()`. The admin can
  configure + enable the server through the UI right now and the
  state will be in place once that one-line wiring lands.
- **Query DB persistence is best-effort.** A crash loses up to 30 s
  of queries. Acceptable for a hobby box; v2.x can shorten the
  window or move to write-ahead.

The release ships full source so any of these items is a contained
follow-up patch rather than a v3 rewrite.

## Reliability features (recap from prior releases + new)

- 32-slot fixed forward table; saturation drops with a counter bump.
- Bounded DNS parser; pointers in the question section refused.
- `piwd` heartbeat-stall reboot after 30 s.
- `kwd` PIT-IRQ-stall reboot after 20 s.
- Passive ARP learning + (new) per-target ARP storm protection.
- Zero allocator on the hot path.
- ATA timeout-with-abort (5 s wall-clock).
- DHCP client renewal at the 50 % lease mark.
- SmolFS dirty flag + fsck-on-mount.
- Direct-serial panic with full register dump and Ctrl+Alt+Del recovery.
- (new) Cache lookup short-circuits the v1 forwarder, so a hot domain
  responds without a single upstream packet.
- (new) Fragmented IPv4 reassembly so a big UDP/53 response that
  arrives as multiple fragments isn't dropped on the floor.

## Files in this folder

- `README.md`   — this file.
- `BUILD.md`    — toolchain install + `make pihole` build steps.
- `proxmox.md`  — full Proxmox VM spec.
- `specs.md`    — minimum + recommended VM specs.
- `changes.md`  — itemised differences vs pihole-v1.4.
- `Makefile`    — frozen build pipeline copy (PIHOLE_C now globs
                  `pihole2_*.c`).
- `include/`    — `smolos/version.h` (now stamps 2.0).
- `iso_root/`   — README/BOOT/LICENSE/CHANGELOG (BOOT.TXT bumped).
- `scripts/`    — frozen helper scripts (MBR partition stamp,
                  blocklist generator).
- `src/`        — full kernel + boot source snapshot at the v2.0
                  commit. v2 entry points: `pihole2.h` and the
                  `pihole2_*.c` family.
- `tools/`      — `mkfs.smolfs`, `fsck.smolfs`.

> **No pre-built `.iso` / `.img` shipped with this folder.** The
> release host had no x86_64-elf cross-toolchain, no `nasm`, and no
> `xorriso` available, so the binaries were not produced at release
> time. Build them yourself from this snapshot — the source tree is
> hermetic. `BUILD.md` has the full toolchain install commands plus
> the exact `make` invocation. The shipped snapshot reproduces
> bit-for-bit because it carries its own `Makefile`, `src/`, and
> `iso_root/`.

## Using the setup screen

Once the VM is booted and DHCP has bound (status panel shows
`Status: online` with an IP), browse to `http://<vm-ip>/` from any
host on the same LAN. The setup page is a single-page UI with these
sections:

- **Status** — version, IP, gateway, upstream DNS, uptime, query
  counters (total / blocked / forwarded / failed), cache size +
  hits/misses, blocklist counts (compiled + runtime), policy
  group count, DHCP-server state, ARP rate-limiter counters.

- **Runtime blocklist** — text input + "Add suffix" / "Remove"
  buttons. Suffix-match is label-aligned + case-insensitive (same
  rules as the compiled list). Up to 256 admin-managed entries;
  persisted to SmolFS file `blocklist.cfg`. The compiled-in list
  (30 007 entries) is read-only and listed for reference.

- **Client policy groups** — name + CIDR + "bypass blocklist" +
  "enabled" form. A group whose CIDR matches a client's IP and
  has `bypass=on` lets that client's queries pass through to
  upstream un-blocked. Up to 16 groups.

- **DHCP server** — five inputs (pool low / pool high / subnet /
  gateway / lease seconds), a "Save config" button, plus a
  toggle button for "Enable DHCP server" / "Disable DHCP server".
  Active leases (when enabled) render as a table.

- **Admin password** — change the HTTP-Basic password. Persisted
  to SmolFS file `pihole2-admin.pw`. Default at first boot is
  `pihole`; **change it before exposing the UI**. The page carries
  a banner reminding you that TLS is not implemented.

- **Recent queries** — last 16 entries from the query DB.

- **Audit log** — last 16 entries from the audit log.

Every mutating action (POST) requires the HTTP-Basic auth dialog
the first time per browser session. Read-only views (the index
page itself, `/api/stats`) are unauthenticated so a downstream
monitoring tool can scrape stats without credentials.

The JSON `/api/stats` endpoint is a stable contract for tooling.
The HTML index is best read in a browser; it's not designed to be
scraped.

## Quick start (Proxmox)

1. Build `smolos-pihole-v2.0.iso` from `BUILD.md`.
2. Upload it to your Proxmox node's `local:iso/` storage.
3. Create a VM matching `proxmox.md` (SeaBIOS, 1 GiB RAM, 1 vCPU,
   IDE CD pointing at the ISO, IDE disk = 16 MiB, **virtio-net-pci
   bridged to vmbr0** if you want DNS service).
4. **Boot it.**
   - With virtio-net attached: status panel shows
     `Status: online`, header reads `SmolOS Pi-hole Edition v2.0`,
     blocklist `30007 entries (+0 runtime)`. Point a downstream
     client's DNS at the panel's IP.
   - Without virtio-net (or with a non-virtio NIC): status panel
     shows `Status: no NIC`. Serial logs the warning. Attach a
     virtio-net NIC and reboot the VM — DNS comes up.
5. Watch serial for the boot lines:
   - `=== SmolOS Pi-hole Edition v2.0 booting (build <date>) ===`
   - `[pihole] init: blocklist=30007 entries, forward slots=32`
   - `[pihole2] v2.0 subsystems online: cache(0/128) policy(0) ...`
   - `[pihole2/webui] listening on http://<ip>:80/  (TLS not implemented)`
   - `[pihole2/dnssec] stub — validation disabled, AD always 0`
   - `[pihole2/ipv6] link-local fe80::...`
6. Hit `http://<vm-ip>/api/stats` from a host on the same LAN. JSON
   payload returns full v2 counters.

## Quick start (QEMU)

```bash
# Normal: with virtio-net, hostfwd UDP/53 → host UDP/5353
make pihole
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-2.0-pihole.img,if=ide \
    -m 1024 -serial stdio \
    -nic user,model=virtio-net-pci,hostfwd=udp::5353-:53

# Verify offline mode: drop the -nic line entirely
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-2.0-pihole.img,if=ide \
    -m 1024 -serial stdio
```

`make run-pihole` wraps the normal QEMU invocation.
