# SmolOS Pi-hole Edition v2.0 — system requirements

Same boot/load envelope as pihole-v1.4, with the v2 subsystems
adding ~600 KiB of static state (cache, qdb ring, audit ring,
DHCP lease table, ARP buckets, fragment slots, TCP conn slots) on
top of the existing v1 footprint. The 1 GiB RAM minimum is
unchanged because the kernel still caps PMM at 1 GiB.

## Minimum (required)

| Component | Required                                                   |
| --------- | ---------------------------------------------------------- |
| Hypervisor| **Proxmox VE 8.x or QEMU 7.x+ / KVM.** Real hardware is not supported. |
| Firmware  | BIOS / SeaBIOS. UEFI is not supported.                     |
| CPU       | x86-64 with long mode. SMEP support detected and used.     |
| RAM       | **1 GiB.** PMM caps at 1 GiB; the v2 modules' static state fits comfortably. |
| Storage   | **16 MiB.** The shipped `.img` is exactly that. SmolFS region is host-pre-formatted; v2's audit/qdb/policy/blocklist files write to the same SmolFS partition. |
| Display   | A VESA-capable adapter for the framebuffer status panel. If unavailable, v2.0 falls through to VGA text mode 0x03 (same as v1.3+). |
| Input     | PS/2 keyboard (used only during shutdown / panic-reboot).  |
| Network   | **`virtio-net-pci`. Required for DNS service** and the web UI. NOT required for boot — v1.4's offline-mode behaviour carries forward. |
| Serial    | **Strongly recommended.** All v2 banners + audit log + heartbeat go to COM1. |

## Recommended

- 1 core, `kvm64` or `host` CPU type. KVM acceleration strongly
  recommended.
- 1 GiB RAM (2 GiB if you plan to fill the qdb's 256-entry ring with
  long names — qdb stays in PMM).
- 16 MiB IDE disk for SmolFS persistence (audit + qdb + policy +
  runtime blocklist all persist there).
- Bridged virtio-net to your Proxmox vmbr0 with DHCP available — if
  you want DNS service or the web UI.
- `qm terminal <vmid>` (Proxmox) or `-serial stdio` (QEMU) so you
  see boot banners, audit-log tee, and heartbeats.

## What does NOT work in v2.0

- **Real hardware.** Not a supported target.
- UEFI firmware.
- Multiple CPU cores (single-CPU scheduler).
- USB-only NICs / non-virtio NICs (count as "no NIC").
- **TLS** anywhere (web UI is HTTP-only; DoH/DoT upstream stubs
  return -1; HTTPS clients can't reach the UI).
- **DNSSEC validation** (validator stub returns INDETERMINATE).
- **DHCP server in production** — RX hook into `net_proto.c` is the
  one-line follow-up patch documented in `BUILD.md` / `README.md`.
- **TCP outbound active connect** — listener-only. The web UI's
  passive accept + reply path is fully wired; pihole can't *originate*
  a TCP connection (so e.g. a TCP-DNS upstream is out of scope).
- **Real-hardware IPv6**: link-local address is computed but the
  RX/TX wiring is scaffolded.
- Static IP configuration. DHCP client only.
- More than 256 runtime blocklist entries.
- More than 16 policy groups.

## Boot scenarios at a glance

| Scenario                                | Boot result                         | DNS service | Web UI    | Status panel       |
| --------------------------------------- | ----------------------------------- | ----------- | --------- | ------------------ |
| `virtio-net-pci` attached, link up      | Online                              | Working     | Reachable on http://&lt;ip&gt;/ | `Status: online`   |
| `virtio-net-pci` attached, link down    | Online (waits for link)             | Stalled     | Stalled   | `Status: link down`|
| No NIC at all                           | Offline (carried forward from v1.4) | None        | Listener inactive | `Status: no NIC`   |
| Non-virtio NIC (e1000, rtl8139, ...)    | Offline (carried forward from v1.4) | None        | Listener inactive | `Status: no NIC`   |
| `net_task` spawn fails (allocator OOM)  | Offline (carried forward from v1.4) | None        | Listener inactive | `Status: no NIC`   |
| `pihole_main_task` spawn fails          | Panic (broken build)                | —           | —         | —                  |
| `pihole2_*` task spawn fails            | Online, that v2 module degraded     | Working     | Maybe     | `Status: online`   |

## Memory budget (per-module, approx)

| Module                          | RAM cost  | Notes                                     |
| ------------------------------- | --------- | ----------------------------------------- |
| pihole2_cache (128 ent)         | ~12 KiB   | Static array                              |
| pihole2_querydb (256 ent ring)  | ~40 KiB   | Static array                              |
| pihole2_audit (128 ent ring)    | ~22 KiB   | Static array                              |
| pihole2_dhcpd (32 leases)       | ~3 KiB    | Static array                              |
| pihole2_arp (16 buckets)        | < 1 KiB   |                                           |
| pihole2_udpfrag (4 slots × 4K)  | ~17 KiB   | Static array                              |
| pihole2_tcp (4 conns)           | < 1 KiB   |                                           |
| pihole2_webui (4 × 4K req bufs) | ~16 KiB   | Static array                              |
| pihole2_policy (16 groups)      | < 1 KiB   |                                           |
| pihole2_blocklist (256 × 64)    | ~16 KiB   | Static array                              |
| **Total**                       | **~130 KiB** | well under 1 GiB                          |
