# SmolOS Pi-hole Edition v1.0 — system requirements

The Pi-hole edition shares the v1.0 kernel, so the resource floor is
identical to the desktop edition. The only meaningful difference is
that the network is **mandatory** — without a NIC the kernel panics
during boot.

## Minimum (required)

| Component | Required                                                   |
| --------- | ---------------------------------------------------------- |
| Firmware  | BIOS / SeaBIOS. UEFI is not supported.                     |
| CPU       | x86-64 with long mode.                                     |
| RAM       | **1 GiB.** PMM caps at 1 GiB; kheap claims 8 MiB up front. |
| Storage   | **32 GiB host disk** (only the first 64 MiB are touched).  |
| Display   | A VESA-capable adapter for 1024x768x24 (status panel).     |
| **NIC**   | **virtio-net-pci, REQUIRED.** No NIC = panic-on-boot.      |
| Network   | DHCP server reachable on the same L2 segment.              |
| Input     | PS/2 keyboard (unused in headless operation).              |

## Recommended

- 1 vCPU, `kvm64` CPU type. KVM acceleration strongly recommended;
  pure TCG works but the framebuffer redraws are slower.
- 1 GiB RAM (matches the PMM cap; more is fine, the cap will use
  1 GiB and ignore the rest).
- 64 MiB IDE disk (matches the shipped `smolos-pihole-v1.0.img`). The Pi-hole
  edition v1.0 does not write to disk, but a future pihole-v1.x will
  load a persistent `pihole.blocklist` from SmolFS.
- virtio-net NIC **bridged** to your LAN, so downstream clients can
  reach UDP/53 on the VM's IP without source NAT mangling the packet
  to make passive ARP learning incorrect.
- Proxmox serial port attached for ops visibility. The status panel
  is the primary UI; serial is the secondary log.

## What does NOT work

- UEFI firmware.
- Multi-CPU (single-vCPU scheduler).
- USB keyboard/mouse without legacy PS/2 emulation.
- TCP DNS — the SmolOS stack is UDP-only. Replies that don't fit in
  a single UDP datagram (rare for blocked-domain workloads) are
  truncated by the upstream and forwarded as-is; no TCP fallback.
- DNS-over-TLS / DNS-over-HTTPS — only plain port-53 UDP.
- NIC models other than virtio-net (legacy PCI only).
- Static IP configuration — DHCP only in v1.0.
- Persistent state. v1.0 stats counters reset on each boot.
