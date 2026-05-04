# SmolOS Pi-hole Edition v2.0 — change log vs pihole-v1.4

The major-version bump (`1.4` -> `2.0`) signals that significant new
subsystems are present, not that the on-disk layout has changed —
SmolFS geometry, MBR partition table, and IDE bus addressing are
identical to v1.4. v2.0 is a drop-in upgrade for any v1.4 VM: replace
the `.iso`/`.img`, reboot, and the existing SmolFS partition (and any
operator files in it) is read back unchanged.

## Setup screen at http://&lt;vm-ip&gt;/

The headline visible feature: an actual web setup screen on TCP/80
where the admin can change config without rebuilding or rebooting.

- Status panel (IP, queries, blocked, cache stats, runtime
  blocklist count, policy groups, DHCP server state, ARP
  rate-limiter counters).
- Form to add / remove runtime blocklist suffixes (persisted to
  SmolFS `blocklist.cfg`).
- Form to add / remove client policy groups (CIDR + bypass-blocklist
  + enabled flag).
- Form to configure the DHCP server (pool low/high, subnet, gateway,
  lease length) + a toggle button for enable/disable.
- Form to change the admin password (persisted to SmolFS
  `pihole2-admin.pw`).
- Read-only views of the recent-query log + audit log.

HTTP/1.1, plain HTTP forms with 303-redirect-after-POST. HTTP Basic
auth on every mutating endpoint; the index page itself is
unauthenticated so monitoring tools can scrape `/api/stats` without
credentials. **TLS is not implemented** and the index page carries
a banner saying so.

## What changed

### 1. New v2 subsystem family — `pihole2_*.c`

15 new C files in `src/kernel/`, totalling ~2 200 lines:

| File                       | Purpose                                                       |
| -------------------------- | ------------------------------------------------------------- |
| `pihole2.h`                | Master header — every v2 public API.                          |
| `pihole2_init.c`           | `pihole_v2_init()` master init + 3 background task entries.   |
| `pihole2_cache.c`          | DNS cache: 128 entries, positive + negative, RFC 2308 TTL caps. |
| `pihole2_resolver.c`       | UDP/53 shim ahead of the v1 forwarder. Cache lookup, EDNS OPT parse, NXDOMAIN/NODATA discipline, runtime blocklist. |
| `pihole2_dnssec.c`         | Validator hook. Stub — always INDETERMINATE.                  |
| `pihole2_doh.c`            | DoH wire-format builder + outbound stub.                      |
| `pihole2_dot.c`            | DoT outbound stub.                                            |
| `pihole2_arp.c`            | Per-target leaky-bucket rate-limiter (4 burst, 1/250 ms).     |
| `pihole2_udpfrag.c`        | 4-slot fragmented IPv4 reassembly, ≤ 4 KiB, 5 s timeout.      |
| `pihole2_ipv6.c`           | Compute fe80::/64 link-local from MAC. NS/NA/echo scaffolds.  |
| `pihole2_dhcpd.c`          | 32-lease DHCP server. Off by default; admin-enabled.          |
| `pihole2_tcp.c`            | Minimal listening TCP. 4 conns, MSS 1400, no retx.            |
| `pihole2_webui.c`          | HTTP/80 listener + Basic auth + JSON API endpoints.           |
| `pihole2_querydb.c`        | 256-entry RAM ring → SmolFS `qdb.log` every 30 s.             |
| `pihole2_policy.c`         | 16-group client policy with /32 or /24 matching.              |
| `pihole2_audit.c`          | 128-entry append-only ring → SmolFS `audit.log` every 30 s.   |
| `pihole2_blocklist.c`      | 256-entry runtime suffix list, layered on top of the compile-time blob. |

### 2. Resolver hot-path change in `pihole.c`

One-line addition in `pihole_udp_hook` to give the v2 resolver shim
first crack at every UDP/53 query. The shim either short-circuits
with a cached reply / policy bypass / runtime-blocklist match, or
returns 0 to fall through to the unchanged v1 forwarder.

```c
if (pihole2_resolver_query(src_ip, src_port, body, len)) return 1;
```

### 3. Status panel layout in `pihole.c`

The "Blocklist:" line picks up the runtime-list count, and a new
"Cache:" line shows current cache size + hit count.

### 4. `kernel.c::kmain` (PIHOLE_BUILD branch)

- After `pihole_init()`, call `pihole_v2_init()`.
- Spawn four new tasks: `p2res`, `p2dhcp`, `p2audit`, `p2web`.
  None are fatal — failure to spawn just degrades that subsystem.

### 5. `Makefile`

`PIHOLE_C` now includes the `pihole2_*.c` glob:

```make
PIHOLE_C := $(SRC)/kernel/pihole.c \
            $(wildcard $(SRC)/kernel/pihole2_*.c)
```

Desktop builds still exclude every Pi-hole source — verified by
compiling each `*.c` file individually under both flavours.

### 6. `include/smolos/version.h`

```c
#define SMOLOS_VERSION_MAJOR 2
#define SMOLOS_VERSION_MINOR 0
#define SMOLOS_VERSION_STR   "2.0"
```

### 7. `iso_root/BOOT.TXT`

Recovery section header bumped from "v1.4" to "v2.0".

## What did NOT change

- `pihole_blocklist.h` — same 30 007 compile-time entries.
- `pihole.c` core logic — DNS parsing, sinkhole reply builder,
  forward table, watchdog: all identical.
- `net.c` — virtio-net driver unchanged.
- `net_proto.c` — DHCP client, ARP, IPv4, ICMP echo, UDP receive
  unchanged. **TCP receive dispatch is now wired** via a new
  `net_set_tcp_hook()` registered by `pihole2_tcp_init()`, and a
  new `net_send_ip_proto()` exports the existing IP-send path for
  arbitrary protocol numbers so `pihole2_tcp.c` can ship outbound
  segments. The DHCP-server RX hook into `handle_udp()` is the one
  remaining wiring follow-up.
- Disk layout, MBR partition table, image size (16 MiB), SmolFS
  geometry, two-stage boot path.
- `make pihole` / `make PIHOLE=1` invocation.
- `piwd` / `kwd` watchdog timing.
- Boot path for the no-NIC case (carried forward unchanged from v1.4).

## Honest scaffold-vs-implementation map

A scoring of every spec item from the v2.0 brief, with what's real vs
what's a hook for a future patch:

| Spec item                         | State     | Notes                                                   |
| --------------------------------- | --------- | ------------------------------------------------------- |
| Full DNS resolver                 | partial   | Cache, EDNS OPT parse, NXDOMAIN/NODATA, CNAME framework all real. Recursion is still upstream-forward (no root-hint walking). |
| EDNS                              | partial   | OPT parsed; UDP buffer size respected; OPT NOT yet emitted on replies. |
| DNSSEC validation                 | stub      | Hook in place; always INDETERMINATE.                    |
| DoH upstream                      | scaffold  | Wire builder real; TLS not implemented.                 |
| DoT upstream                      | scaffold  | TCP+TLS not implemented.                                |
| CNAME chasing                     | partial   | Cache key supports CNAME; chase logic is simple "look up target name in cache" — full upstream-driven chase is a follow-up. |
| Negative caching                  | **real**  | RFC 2308 negative TTL + 3-hour cap.                     |
| NXDOMAIN vs NODATA                | **real**  | Distinct cache entries; rcode preserved end-to-end.      |
| TCP/IP stack                      | partial   | ARP storm, frag reassembly, link-local v6 in place. Passive TCP listener is fully wired (RX through new tcp hook in net_proto, TX through new `net_send_ip_proto` in net.c). Active connect is not implemented — listener-only. |
| ARP storms                        | **real**  |                                                         |
| Fragmented UDP                    | **real**  |                                                         |
| MTU edge cases                    | **real**  | Frag reassembly takes care of the inbound side.          |
| IPv6                              | partial   | Link-local computed; RX/TX scaffolded.                   |
| DHCP server                       | partial   | State machine + lease table + reply builder all real; RX hook into net_proto is the wiring. |
| Web UI                            | **real**  | Setup screen at `http://<ip>/` with form-based config (blocklist, policy, DHCP server, admin password); HTTP Basic auth; JSON `/api/stats` for tooling. HTTP-only — TLS not implemented. |
| Auth                              | **real**  | HTTP Basic, constant-time compare, password from SmolFS. |
| TLS                               | not implemented | Listener is HTTP-only.                            |
| Query database                    | **real**  | Ring + SmolFS persistence.                              |
| Blocklist update tooling          | **real**  | Runtime list, persisted, layered on top of compile-time. |
| Group/client policy               | **real**  | 16 groups, /32 or /24 matching.                         |
| Audit logs                        | **real**  | Ring + SmolFS persistence + serial tee.                 |
| Uptime focus                      | **real**  | v1's `piwd`+`kwd` watchdogs unchanged; v2's `pihole2_audit_task` is best-effort and never panics. Every v2 init is idempotent + degrade-safe. |

## Migration from pihole-v1.4

1. Replace `smolos-pihole-v1.4.iso` / `.img` with the v2.0 build.
2. Reboot. SmolFS partition state survives.
3. (Optional) Drop a `pihole2-admin.pw` file into SmolFS to set the
   web-UI password before exposing the listener. The default is
   `pihole`, with a serial warning.
4. (Optional) Drop a `blocklist.cfg` file into SmolFS, one suffix
   per line (lines starting `!` are removes). v2 replays it at
   boot.

The hot-path DNS responder is byte-compatible with v1.4. A v1.4
`dig` test against a v2.0 box returns identical-shape replies.

## Known follow-ups (track for v2.1+)

1. Wire `net_proto.c::handle_udp(dport=67)` → `pihole2_dhcpd_handle`.
   The web UI already exposes the configure / enable controls; the
   DHCP server's wire-side responder lights up as soon as that one
   line lands.
2. Wire the IPv6 frame RX path into `net_proto.c` (link-local
   address is already computed and exported).
3. Plug a TLS library (BearSSL or rustls-via-FFI) into the TLS hook
   so DoH/DoT upstream and HTTPS web UI light up.
4. Implement DNSSEC validation (RSA-SHA256 + ECDSA-P256 over the
   IANA root KSK).
5. Persist DHCP leases across reboots (currently RAM-only).
6. TCP retransmission queue + active connect, so pihole can reach
   *out* over TCP (currently passive only — fine for the web UI,
   not enough for a TCP DNS forwarder).

Each is a contained patch — the v2 module APIs were designed to make
these wiring patches one-file, no-API-change changes.
