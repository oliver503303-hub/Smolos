# SmolOS Server v5.5 — system requirements

The kernel is 566 452 bytes (stage2 loads at most 574 KiB = 587 776
bytes); the programs, including the web admin, live in the app pack on
the disk (1 961 248 bytes of the 2 MiB pack area).

## Minimum (required)

| Component  | Required                                                   |
| ---------- | ---------------------------------------------------------- |
| Hypervisor | **Proxmox VE 8.x or QEMU 7.x+ / KVM.** Real hardware is not supported. |
| Firmware   | BIOS / SeaBIOS. UEFI is not supported.                     |
| CPU        | x86-64 with long mode; one CPU is used.                    |
| RAM        | **1 GiB** (what was tested; less was not tried). Growing C: holds a copy of all files in memory (up to 256 MiB of files). |
| Disk       | **IDE**, 16 MiB (the shipped image) to 128 GiB. C: grows to fill a bigger disk: a new server by itself at its first start, a set-up one with Storage Manager > Expand C:. Above 128 GiB the rest is not used (the IDE driver's 28-bit addresses). One disk: a second virtual disk is not used. |
| Network    | **`virtio-net-pci`** (required to set the server up). DHCP, or a fixed address set in Control Panel > Network; without DHCP the server takes 192.168.1.250/24 after a minute. mDNS answers `<server name>.local`. |
| Display    | Any (std): the screen shows the address to open. The desktop can be switched on in Control Panel > Hardware & Power and then needs what the Desktop Edition needs (VESA 1024x768, PS/2 keyboard and mouse). |
| Browser    | A desktop browser for the web admin; the release was tested with Chromium. |

## Optional

- A serial port (a socket in Proxmox): Administrators sign in on it.
- The QEMU guest agent (a virtio-serial port named
  `org.qemu.guest_agent.0`; Proxmox: Options > QEMU Guest Agent).

## Start times

Measured under QEMU without KVM (TCG, slower than Proxmox with KVM):
about 20 s until the web admin answers; the first start on a 32 GiB
disk (growing C:) under 45 s, on a 128 GiB disk about 70 s; later
starts on a 128 GiB C: about 11 s after a clean shutdown (after a power
cut the free space is counted again: about a minute more on 128 GiB).

## What does NOT work

- Real hardware; UEFI firmware; more than one CPU.
- Disks on SCSI, VirtIO Block or SATA; extra disks as volumes.
- NIC models other than virtio-net; IPv6.
- Phones and tablets for the web admin (not designed or tested for them).
