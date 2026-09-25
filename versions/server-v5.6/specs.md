# SmolOS Server v5.6 — system requirements

The kernel is 668 932 bytes, stored LZ4-compressed as 425 525 bytes
(stage2 loads at most 574 KiB = 587 776 bytes and unpacks it); the
programs, including the web admin, live in the app pack on the disk
(2 061 568 bytes of the 2 MiB pack area).

## Minimum (required)

| Component  | Required                                                   |
| ---------- | ---------------------------------------------------------- |
| Hypervisor | **Proxmox VE 8.x or QEMU 7.x+ / KVM.** Real hardware is not supported. |
| Firmware   | BIOS / SeaBIOS. UEFI is not supported.                     |
| CPU        | x86-64 with long mode and a local APIC. **1 to 8 cores** are used (more are left idle). |
| RAM        | **64 MiB** is the least tested (every service starts; the swap file helps below 128 MiB). |
| Disk       | **IDE**, 16 MiB (the shipped image) to 128 GiB. C: grows to fill a bigger disk: a new server by itself at its first start, a set-up one with Storage Manager > Expand C:. One disk: a second virtual disk is not used. |
| Network    | **`virtio-net-pci`** (required to set the server up). DHCP, or a fixed address; without DHCP the server takes 192.168.1.250/24 after a minute. mDNS answers `<server name>.local`. |
| Display    | Any (std): the screen shows the address to open.           |
| Browser    | A desktop browser for the web admin; the release was tested with Chromium. |

## Recommended

| Component | Recommended |
| --------- | ----------- |
| CPU       | **4 cores** (core 0 the kernel, core 1 the network, the web admin and the programs on the others). 2 cores already move the network off core 0. |
| RAM       | **1 GiB**. Memory programs do not use holds the disk cache. |
| Disk      | 32 GiB or more: then the server makes an encrypted swap file (`C:\system\swapfile`, as big as the memory, 64 MiB to 1 GiB) at its first start. |

## Optional

- A serial port (a socket in Proxmox): Administrators sign in on it.
- The QEMU guest agent (Proxmox: Options > QEMU Guest Agent).

## Start times

From power-on until every network service listens (web admin on 5000
and 5001, SSH, file sharing, HTTPS hosting), measured in the release
runs under QEMU **without KVM** (software emulation on a 4-core host, far
slower than Proxmox with KVM):

| Cores | 64 MiB | 96 MiB | 128 MiB | 1 GiB |
| ----- | ------ | ------ | ------- | ----- |
| 1     | 15 s   | 16 s   | 16 s    | 16 s  |
| 4     | 10 s   | 10 s   | 11 s    | 11 s  |

With KVM it is faster; that was not measured here.

## What does NOT work

- Real hardware; UEFI firmware; more than 8 cores (the rest stay idle).
- Disks on SCSI, VirtIO Block or SATA; extra disks as volumes.
- NIC models other than virtio-net; IPv6.
- DMA for the disk; batching the file system's writes (every write is
  still flushed on its own: uploads are limited by that).
- Phones and tablets for the web admin (not designed or tested for them).
