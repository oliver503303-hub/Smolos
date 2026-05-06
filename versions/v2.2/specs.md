# SmolOS v2.2 — system requirements

Same boot/load envelope as v2.1. v2.2 is a tiny code release on the
Desktop side; the VM specs that worked for v2.1 work unchanged.

## Minimum (required)

| Component | Required                                                   |
| --------- | ---------------------------------------------------------- |
| Hypervisor| **Proxmox VE 8.x or QEMU 7.x+ / KVM.** Real hardware is not supported. |
| Firmware  | BIOS / SeaBIOS. UEFI is not supported.                     |
| CPU       | x86-64 with long mode. SMEP support is detected and used; absent SMEP just means that protection is unused. |
| RAM       | **1 GiB.** PMM caps at 1 GiB; the BIOS-reported usable region is what gets handed out. kheap claims up to 8 MiB up front and grows on demand. |
| Storage   | **16 MiB** — exactly the shipped image size. SmolFS uses sectors 2048..18560 of that, host-pre-seeded with the v2.2 doc set. |
| Display   | A VESA-capable graphics adapter that supports 1024x768x24 (or fallbacks 800x600x24, 640x480x24/16). **If none is available**, v2.2 falls through to VGA text 0x03 and runs the recovery shell. |
| Input     | PS/2 keyboard and mouse (legacy emulation in BIOS is fine). |
| Network   | Optional. **`virtio-net-pci` only** for the Network app.    |

## Recommended

- 1 core, `kvm64` or `host` CPU type. KVM acceleration strongly
  recommended.
- 1 GiB RAM.
- 16 MiB IDE disk for SmolFS persistence.
- virtio-net NIC bridged to your Proxmox vmbr0 for internet access.

## What does NOT work

- **Real hardware.** Not a supported target.
- UEFI firmware.
- Multiple CPU cores (single-CPU scheduler).
- USB keyboard/mouse without legacy emulation in BIOS.
- TCP. ICMP + UDP only.
- NIC models other than virtio-net.
- VBE versions older than 2.0; on those, v2.2 drops to text mode
  (functional, but no GUI).
