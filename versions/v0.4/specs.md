# SmolOS v0.4 — system requirements

Identical to v0.3. v0.4 ships no new drivers or hardware requirements.

## Minimum

| Component | Required                                              |
| --------- | ----------------------------------------------------- |
| Firmware  | BIOS / SeaBIOS. UEFI is not supported.                |
| CPU       | x86-64 with long mode.                                |
| RAM       | 256 MiB. The PMM caps at 256 MiB.                     |
| Storage   | None required. IDE disk optional for SmolFS persistence. |
| Display   | A VESA-capable graphics adapter.                      |
| Input     | PS/2 keyboard and mouse.                              |
| Network   | Optional. virtio-net for the Network app.             |

## Recommended

Same as v0.3:

- 1 core, `kvm64` CPU type.
- 256 MiB RAM.
- 32 MiB IDE disk for SmolFS.
- virtio-net NIC bridged to your network for internet access.

## What does NOT work

- UEFI firmware.
- Multiple CPU cores (single-CPU scheduler).
- USB keyboard/mouse without legacy emulation in BIOS.
- TCP. Still ICMP + UDP only.
- NIC models other than virtio-net (legacy PCI).
