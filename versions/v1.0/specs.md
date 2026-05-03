# SmolOS v1.0 — system requirements

v1.0 is the first release that asks for serious resources. The PMM
now tracks a full 1 GiB and the bump-kheap is 8 MiB, so the OS can
actually use what you give it instead of capping at 256 MiB like
v0.x. Disk requirements moved from "any" to a fixed minimum so the
larger SmolFS revisions in the v1.x line can land without breaking
existing deployments.

## Minimum (required)

| Component | Required                                                   |
| --------- | ---------------------------------------------------------- |
| Firmware  | BIOS / SeaBIOS. UEFI is not supported.                     |
| CPU       | x86-64 with long mode.                                     |
| RAM       | **1 GiB.** PMM caps at 1 GiB and kheap claims 8 MiB up front. |
| Storage   | **32 GiB host disk.** Only the first 64 MiB are touched today, but the v1.x SmolFS revision plan reserves the rest for inline data. |
| Display   | A VESA-capable graphics adapter that supports 1024x768x24 (or fallbacks 800x600x24, 640x480x24/16). |
| Input     | PS/2 keyboard and mouse.                                   |
| Network   | Optional. virtio-net for the Network app.                  |

## Recommended

- 1 core, `kvm64` CPU type. KVM acceleration strongly recommended —
  pure TCG with the v1.0 1024x768x24 framebuffer is functional but
  slow because every MMIO byte goes through QEMU's softMMU.
- 1 GiB RAM (matches the PMM cap; more is fine, the cap will use 1
  GiB and ignore the rest).
- 64 MiB IDE disk for SmolFS persistence — that's the size of the
  shipped `smolos-ubuntu-v1.0.img`. Allocating the full 32 GiB minimum is fine
  if you want to leave room for future SmolFS growth.
- virtio-net NIC bridged to your network for internet access.

## What does NOT work

- UEFI firmware.
- Multiple CPU cores (single-CPU scheduler).
- USB keyboard/mouse without legacy emulation in BIOS.
- TCP. Still ICMP + UDP only.
- NIC models other than virtio-net (legacy PCI).
- v0.x disk images — SmolFS layout changed, see README.md for
  details.
