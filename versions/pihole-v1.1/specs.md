# SmolOS Pi-hole Edition v1.1 — system requirements

Same kernel core as v1.0; storage figure drops because the shipped
image is now 16 MiB instead of 64 MiB. The much-bigger blocklist
lives inside the kernel binary (~490 KiB), not on disk, so it
doesn't push the storage requirement up.

## Minimum (required)

| Component | Required                                                   |
| --------- | ---------------------------------------------------------- |
| Hypervisor| **Proxmox VE 8.x or QEMU 7.x+ / KVM.** Real hardware is not supported. |
| Firmware  | BIOS / SeaBIOS. UEFI is not supported.                     |
| CPU       | x86-64 with long mode.                                     |
| RAM       | **1 GiB.** PMM caps at 1 GiB; kheap claims 8 MiB up front. |
| Storage   | **16 MiB** — the shipped image. SmolFS uses sectors 2048..18560 of that and the MBR partition entry reflects it. |
| Display   | A VESA-capable adapter for 1024x768x24 (status panel).     |
| **NIC**   | **virtio-net-pci, REQUIRED.** No NIC = panic-on-boot.      |
| Network   | DHCP server reachable on the same L2 segment.              |
| Input     | PS/2 keyboard (unused in headless operation).              |

## Recommended

- 1 vCPU, `kvm64` CPU type. KVM acceleration strongly recommended.
- 1 GiB RAM (matches the PMM cap).
- 16 MiB IDE disk (matches the shipped `smolos-pihole-v1.1.img`).
- virtio-net NIC **bridged** to your LAN, so downstream clients can
  reach UDP/53 on the VM's IP.
- Proxmox serial port attached for ops visibility. The status panel
  is the primary UI; serial is the secondary log.

## What does NOT work

- **Real hardware.** Not a supported target.
- UEFI firmware.
- Multi-CPU (single-vCPU scheduler).
- USB keyboard/mouse without legacy PS/2 emulation.
- TCP DNS — UDP-only stack.
- DNS-over-TLS / DNS-over-HTTPS — only plain port-53 UDP.
- NIC models other than virtio-net.
- Static IP configuration — DHCP only.
- Persistent state. Stats counters reset on each boot.
