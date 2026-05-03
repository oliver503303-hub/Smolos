# SmolOS v1.2 — system requirements

Same boot/load envelope as v1.1; the kernel just behaves better when
something goes wrong.

## Minimum (required)

| Component | Required                                                   |
| --------- | ---------------------------------------------------------- |
| Hypervisor| **Proxmox VE 8.x or QEMU 7.x+ / KVM.** Real hardware is not supported. |
| Firmware  | BIOS / SeaBIOS. UEFI is not supported.                     |
| CPU       | x86-64 with long mode. SMEP support is detected and used; absent SMEP just means that protection is unused. |
| RAM       | **1 GiB.** PMM caps at 1 GiB; kheap claims up to 8 MiB up front and grows on demand from the rest. |
| Storage   | **16 MiB** — exactly the shipped image. SmolFS uses sectors 2048..18560 of that and the MBR table reflects it. |
| Display   | A VESA-capable graphics adapter that supports 1024x768x24 (or fallbacks 800x600x24, 640x480x24/16). |
| Input     | PS/2 keyboard and mouse (legacy emulation in BIOS is fine). |
| Network   | Optional. **`virtio-net-pci` only** for the Network app.    |

## Recommended

- 1 core, `kvm64` or `host` CPU type. KVM acceleration strongly
  recommended. SMEP-capable hosts get the kernel-mode protections
  enabled at boot; check the serial log for `[cpu] prot:`.
- 1 GiB RAM.
- 16 MiB IDE disk for SmolFS persistence — exactly the size of the
  shipped `smolos-ubuntu-v1.2.img`. Bigger volumes work but only
  the partitioned region (sectors 2048..18560) is used.
- virtio-net NIC bridged to your Proxmox vmbr0 for internet access.
  v1.2 will renew its DHCP lease at the 50% mark, so a long-running
  VM stays online across server-side lease cycles.

## What does NOT work

- **Real hardware.** Not a supported target.
- UEFI firmware.
- Multiple CPU cores (single-CPU scheduler).
- USB keyboard/mouse without legacy emulation in BIOS.
- TCP. ICMP + UDP only.
- NIC models other than virtio-net.
