# SmolOS Server v5.7 — system requirements

The kernel is 860 580 bytes, stored LZ4-compressed as 545 915 bytes
(stage2 loads at most 574 KiB = 587 776 bytes and unpacks it); the
programs, including the web admin, live in the app pack on the disk
(1 210 224 bytes of the 2 MiB pack area, each program LZ4-compressed).

## Minimum (required)

| Component  | Required                                                   |
| ---------- | ---------------------------------------------------------- |
| Hypervisor | **Proxmox VE 8.x or QEMU 7.x+ / KVM.** Real hardware is not supported. |
| Firmware   | BIOS / SeaBIOS. UEFI is not supported.                     |
| Machine    | `pc` (i440fx) or `q35`.                                    |
| CPU        | x86-64 with long mode and a local APIC. **1 to 8 cores** are used (more are left idle). |
| RAM        | **64 MiB** is the least tested (every service starts; the swap file helps below 128 MiB). |
| Disk       | **IDE or SATA**, 16 MiB (the shipped image) to 2 TiB, 512-byte sectors. C: grows to fill a bigger disk: a new server by itself at its first start (and becomes exFAT), a set-up one with Storage Manager > Expand C:. |
| More disks | Optional, IDE or SATA, up to 2 TiB each: up to 7 volumes besides C:, at `C:\Volumes\<name>`. |
| Network    | **`virtio-net-pci`** (required to set the server up). DHCP, or a fixed address; without DHCP the server takes 192.168.1.250/24 after a minute. mDNS answers `<server name>.local`. |
| Display    | Any (std): the screen shows the address to open.           |
| Browser    | A desktop browser for the web admin; the release was tested with Chromium. |

## Recommended

| Component | Recommended |
| --------- | ----------- |
| CPU       | **4 cores** (core 0 the kernel, core 1 the network, the web admin and the programs on the others). 2 cores already move the network off core 0. |
| RAM       | **1 GiB** (more than 1 GiB for VM Station's VMs). Memory programs do not use holds the disk cache and the write cache. |
| Disk      | 32 GiB or more on SATA: C: becomes exFAT, and the server makes an encrypted swap file (`C:\system\swapfile`, as big as the memory, 64 MiB to 1 GiB) at its first start. |

## For VM Station and Container Manager

| Component | Needed |
| --------- | ------ |
| CPU       | AMD-V with nested paging, or Intel VT-x with EPT (CPU type `host` in Proxmox, nested virtualization on the host: `proxmox.md`). At least 3 cores: one is kept free for the VMs (`cpu set reserve=1`). |
| RAM       | More than 1 GiB (a VM's memory comes from above the first GiB). Container Manager's VM takes 1 GiB by default. |
| Disk      | Room on C: for the VMs' disks (up to 64 GiB each on an exFAT C:, 4095 MiB on FAT32). |

## Optional

- A serial port (a socket in Proxmox): Administrators sign in on it.
- The QEMU guest agent (Proxmox: Options > QEMU Guest Agent).

## What does NOT work

- Real hardware; UEFI firmware; more than 8 cores (the rest stay idle).
- Disks on SCSI or VirtIO Block; disks bigger than 2 TiB (MBR); 4K-sector
  disks; taking a disk away while its volume is mounted (eject it first).
- NIC models other than virtio-net; IPv6.
- DMA for IDE disks (SATA disks use DMA).
- Phones and tablets for the web admin (not designed or tested for them).
- VM Station on a real Intel processor: not tested yet (Bochs only).
