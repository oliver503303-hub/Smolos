# SmolOS Pi-hole Edition v1.3 — system requirements

Same boot/load envelope as pihole-v1.2; the kernel is just more
honest about memory and more useful when something faults.

## Minimum (required)

| Component | Required                                                   |
| --------- | ---------------------------------------------------------- |
| Hypervisor| **Proxmox VE 8.x or QEMU 7.x+ / KVM.** Real hardware is not supported. |
| Firmware  | BIOS / SeaBIOS. UEFI is not supported.                     |
| CPU       | x86-64 with long mode. SMEP support detected and used; absent SMEP just means that protection is unused. |
| RAM       | **1 GiB.** PMM caps at 1 GiB; v1.3 honours the BIOS E820 map so the actual usable RAM in `[4 MiB..1 GiB)` is whatever the BIOS reports as type=1. |
| Storage   | **16 MiB.** The shipped `.img` is exactly that. SmolFS region is host-pre-formatted via `tools/mkfs.smolfs`; v1.2's mount-time fsck still applies. |
| Display   | A VESA-capable adapter for the framebuffer status panel. **If unavailable**, v1.3 falls through to VGA text mode 0x03 — the DNS responder still serves queries; the status panel just doesn't render. |
| Input     | PS/2 keyboard (used only during shutdown / panic-reboot).  |
| Network   | **`virtio-net-pci`. Required.** The Pi-hole edition refuses to boot without a NIC. Bridged DHCP only (no static config). |
| Serial    | **Strongly recommended.** v1.3's panic dump (RAX..R15, CRn, RIP+16, RBP backtrace) goes to COM1 byte-by-byte before any printf/gfx, so a wedged framebuffer doesn't hide the actionable diagnostic. |

## Recommended

- 1 core, `kvm64` or `host` CPU type. KVM acceleration strongly
  recommended.
- 1 GiB RAM. v1.3 reports the BIOS-honored usable region at boot;
  expect a slightly lower number than v1.2 (which assumed flat).
- 16 MiB IDE disk for SmolFS persistence — exactly the shipped `.img`.
- Bridged virtio-net to your Proxmox vmbr0 with DHCP available.
- `qm terminal <vmid>` (Proxmox) or `-serial stdio` (QEMU) so you
  see the panic dump and the heartbeats.

## What does NOT work

- **Real hardware.** Not a supported target.
- UEFI firmware.
- Multiple CPU cores (single-CPU scheduler).
- USB-only NICs / non-virtio NICs.
- TCP DNS, DNS-over-HTTPS, DNS-over-TLS — UDP/53 only.
- Static IP configuration. DHCP only.
- Persistent stats. Counters reset on reboot.
- Runtime blocklist override. Compiled-in only.
