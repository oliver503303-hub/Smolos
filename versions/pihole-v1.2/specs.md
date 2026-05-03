# SmolOS Pi-hole Edition v1.2 — system requirements

Same kernel core as pihole-v1.1; v1.2 just behaves better when
something goes wrong. The blocklist size and disk image are
unchanged.

## Minimum (required)

| Component | Required                                                   |
| --------- | ---------------------------------------------------------- |
| Hypervisor| **Proxmox VE 8.x or QEMU 7.x+ / KVM.** Real hardware is not supported. |
| Firmware  | BIOS / SeaBIOS. UEFI is not supported.                     |
| CPU       | x86-64 with long mode. SMEP support is detected and used; absent SMEP just means that protection is unused. |
| RAM       | **1 GiB.** PMM caps at 1 GiB; kheap starts at up to 8 MiB and grows on demand from the rest. |
| Storage   | **16 MiB** — the shipped image. SmolFS uses sectors 2048..18560 of that and the MBR partition entry reflects it. v1.2 fsck-on-mount handles unclean shutdowns without operator intervention. |
| Display   | A VESA-capable adapter for 1024x768x24 (status panel).     |
| **NIC**   | **virtio-net-pci, REQUIRED.** No NIC = panic-on-boot.      |
| Network   | DHCP server reachable on the same L2 segment.              |
| Input     | PS/2 keyboard (unused in headless operation).              |

## Recommended

- 1 vCPU, `kvm64` or `host` CPU type. KVM acceleration strongly
  recommended. SMEP-capable hosts (`host` cpu type or any modern
  Intel/AMD) get the extra kernel-mode protection.
- 1 GiB RAM (matches the PMM cap).
- 16 MiB IDE disk (matches the shipped `smolos-pihole-v1.2.img`).
- virtio-net NIC **bridged** to your LAN, so downstream clients can
  reach UDP/53 on the VM's IP. v1.2 will renew its DHCP lease
  automatically at the 50% mark.
- Proxmox serial port attached for ops visibility. **More important
  in v1.2** because the new direct-serial panic mirror is the only
  way to capture a panic if the framebuffer is unreachable.

## What does NOT work

- **Real hardware.** Not a supported target.
- UEFI firmware.
- Multi-CPU (single-vCPU scheduler; v1.2 deliberately stays on
  8259 PIC + PIT).
- USB keyboard/mouse without legacy PS/2 emulation.
- TCP DNS — UDP-only stack.
- DNS-over-TLS / DNS-over-HTTPS — only plain port-53 UDP.
- NIC models other than virtio-net.
- Static IP configuration — DHCP only.
- Persistent state. Stats counters reset on each boot.
