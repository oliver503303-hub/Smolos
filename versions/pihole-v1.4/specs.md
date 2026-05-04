# SmolOS Pi-hole Edition v1.4 — system requirements

Same boot/load envelope as pihole-v1.3, with one important spec
relaxation: **a NIC is no longer required for the box to boot.** It's
still required for the box to do its job (serve DNS), but the kernel
no longer panics during boot when one is absent.

## Minimum (required)

| Component | Required                                                   |
| --------- | ---------------------------------------------------------- |
| Hypervisor| **Proxmox VE 8.x or QEMU 7.x+ / KVM.** Real hardware is not supported. |
| Firmware  | BIOS / SeaBIOS. UEFI is not supported.                     |
| CPU       | x86-64 with long mode. SMEP support detected and used; absent SMEP just means that protection is unused. |
| RAM       | **1 GiB.** PMM caps at 1 GiB; v1.3's E820 walk still applies. |
| Storage   | **16 MiB.** The shipped `.img` is exactly that. SmolFS region is host-pre-formatted. |
| Display   | A VESA-capable adapter for the framebuffer status panel. **If unavailable**, v1.4 falls through to VGA text mode 0x03. |
| Input     | PS/2 keyboard (used only during shutdown / panic-reboot).  |
| Network   | **`virtio-net-pci`. Required for DNS service**, but NOT required for boot. v1.4 boots into offline mode when no NIC is present and the operator can attach one and reboot to bring DNS up. |
| Serial    | **Strongly recommended.** `[boot] warning: no NIC ...` plus the v1.3 panic dump infrastructure all go to COM1. |

## Recommended

- 1 core, `kvm64` or `host` CPU type. KVM acceleration strongly
  recommended.
- 1 GiB RAM.
- 16 MiB IDE disk for SmolFS persistence.
- Bridged virtio-net to your Proxmox vmbr0 with DHCP available — if
  you want DNS service. Otherwise the box will boot offline and idle.
- `qm terminal <vmid>` (Proxmox) or `-serial stdio` (QEMU) so you
  see the offline-mode warning and the heartbeats.

## What does NOT work

- **Real hardware.** Not a supported target.
- UEFI firmware.
- Multiple CPU cores (single-CPU scheduler).
- USB-only NICs / non-virtio NICs (those count as "no NIC" — the
  kernel won't panic, but it won't drive them either).
- TCP DNS, DNS-over-HTTPS, DNS-over-TLS — UDP/53 only.
- Static IP configuration. DHCP only.
- Persistent stats. Counters reset on reboot.
- Runtime blocklist override. Compiled-in only.

## Boot scenarios at a glance

| Scenario                                | Boot result               | DNS service | Status panel    |
| --------------------------------------- | ------------------------- | ----------- | --------------- |
| `virtio-net-pci` attached, link up      | Online                    | Working     | `Status: online`|
| `virtio-net-pci` attached, link down    | Online (waits for link)   | Stalled     | `Status: link down` |
| No NIC at all                           | **Offline (new in v1.4)** | None        | `Status: no NIC`|
| Non-virtio NIC (e1000, rtl8139, ...)    | **Offline (new in v1.4)** | None        | `Status: no NIC`|
| `net_task` spawn fails (allocator OOM)  | **Offline (new in v1.4)** | None        | `Status: no NIC`|
| `pihole_main_task` spawn fails          | Panic (broken build)      | —           | —               |
| `piwd` spawn fails                      | Panic (broken build)      | —           | —               |
