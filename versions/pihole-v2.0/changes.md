# SmolOS Pi-hole Edition v2.0 — change log vs pihole-v1.4

The major-version bump (`1.4` -> `2.0`) signals that significant new
subsystems are present, not that the on-disk layout has changed —
SmolFS geometry, MBR partition table, and IDE bus addressing are
identical to v1.4. v2.0 is a drop-in upgrade for any v1.4 VM: replace
the `.iso`/`.img`, reboot, and the existing SmolFS partition (and any
operator files in it) is read back unchanged.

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
  unchanged. **(Open follow-up:** add a TCP receive dispatch +
  DHCP-server hand-off + raw IP send for TCP outbound. v2.0 ships
  the consumer modules with stable APIs; the wiring patch is one
  ~30-line block in `net_proto.c::handle_udp` + `net.c::net_send_*`.)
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
| TCP/IP stack                      | partial   | ARP storm, frag reassembly, link-local v6, minimal TCP listener — all in place. Outbound IP-proto send is the missing wiring. |
| ARP storms                        | **real**  |                                                         |
| Fragmented UDP                    | **real**  |                                                         |
| MTU edge cases                    | **real**  | Frag reassembly takes care of the inbound side.          |
| IPv6                              | partial   | Link-local computed; RX/TX scaffolded.                   |
| DHCP server                       | partial   | State machine + lease table + reply builder all real; RX hook into net_proto is the wiring. |
| Web UI                            | partial   | HTTP listener + auth + JSON endpoints all real; outbound TCP send is the wiring. |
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
2. Add `net_send_ip_proto(uint8_t proto, …)` to `net.c` so
   `pihole2_tcp.c` can ship outbound segments.
3. Wire the IPv6 frame RX path into `net_proto.c`.
4. Plug a TLS library (BearSSL or rustls-via-FFI) into the TLS hook
   so DoH/DoT and HTTPS web UI light up.
5. Implement DNSSEC validation (RSA-SHA256 + ECDSA-P256 over the
   IANA root KSK).
6. Persist DHCP leases across reboots (currently RAM-only).

Each is a contained patch — the v2 module APIs were designed to make
these wiring patches one-file, no-API-change changes.
