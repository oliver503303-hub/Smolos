# SmolOS v5.2 — system requirements

Same boot/load envelope as v5.1. The desktop kernel is ~435 KiB; the
programs (now including the Web Browser and the HTTPS server) live in
the 1.6 MiB app pack on the disk (the pack area holds 2 MiB); the
Pi-hole kernel is 571849 bytes, inside the CD's 574 KiB load window.

## Minimum (required)

| Component | Required                                                   |
| --------- | ---------------------------------------------------------- |
| Hypervisor| **Proxmox VE 8.x or QEMU 7.x+ / KVM.** Real hardware is not supported. |
| Firmware  | BIOS / SeaBIOS. UEFI is not supported.                     |
| CPU       | x86-64 with long mode. SMEP support is detected and used; absent SMEP just means that protection is unused. |
| RAM       | **32 MiB minimum, no maximum below 64 GiB.** The kernel maps every byte the BIOS reports; programs and windows use RAM above 1 GiB, the kernel heap stays below it. |
| Storage   | **16 MiB** minimum (the shipped image size). The FAT32 partition starts at 3 MiB and runs to the end of the disk, so a bigger disk gives a bigger C:. |
| Display   | A VESA-capable adapter with 1024x768x32 (or fallbacks 800x600x32, 1024x768x24, 800x600x24). **If none is available** the kernel falls through to VGA text 0x03 and runs the recovery shell — no desktop. |
| Input     | PS/2 keyboard and mouse (legacy emulation in BIOS is fine). |
| Network   | Optional. **`virtio-net-pci` only**. Needed for the Web Browser, Web Hosting (TCP 80 and, with HTTPS, 443, or the ports you set), File Sharing (TCP 445) and Remote Shell (TCP 22); every server is off until switched on in Control Panel. |

## Recommended

- 1 core, `kvm64` or `host` CPU type. KVM acceleration strongly
  recommended (TCG works — that is how the release was tested — but
  the 60 Hz desktop loop is noticeably smoother under KVM).
- 1 GiB RAM.
- 16 MiB or larger IDE disk; Setup formats the whole rest of it as FAT32.
- virtio-net NIC bridged to your Proxmox vmbr0 for internet access.

## What does NOT work

- **Real hardware.** Not a supported target.
- UEFI firmware.
- Multiple CPU cores (single-CPU scheduler).
- USB keyboard/mouse without legacy emulation in BIOS.
- IPv6 (the browser opens IPv4 addresses only).
- TLS 1.3 (BearSSL speaks TLS 1.2; sites that require 1.3 cannot be opened).
- JavaScript and style sheets in the browser.
- NIC models other than virtio-net.
- VBE versions older than 2.0; on those, v5.2 drops to text mode
  (functional, but no GUI).
