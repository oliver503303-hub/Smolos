# SmolOS v1.1 — Proxmox VM spec

**This image targets Proxmox (and plain QEMU/KVM) only.** v1.1 does
not boot on real hardware: the bootloader assumes 512-byte IDE
sectors and the network stack is wired to the QEMU `virtio-net-pci`
device. If you need a real-iron build, fall back to v0.x (no
networking) — but understand it is not a supported configuration.

Boot the shipped `smolos-ubuntu-v1.1.iso` from the Proxmox CD on a
fresh VM with the spec below, or import `smolos-ubuntu-v1.1.img` and
attach it as an IDE disk.

The disk image now carries a real DOS partition table — the SmolFS
region appears as partition 1 (`type=0xDA`) starting at sector 2048,
covering 30 720 sectors. `fdisk -l` and `parted` will recognise it.
Mounting it on the host isn't useful (SmolFS is custom), but the
disk is no longer flagged as "unpartitioned".

## Full VM spec (copy-paste)

| Field          | Value                                                   |
| -------------- | ------------------------------------------------------- |
| BIOS           | SeaBIOS (NOT OVMF / UEFI — SmolOS will not boot)        |
| Machine        | `pc` (i440fx). `q35` works but i440fx is the tested path. |
| CPU            | 1 socket × 1 core, type `kvm64` (or `host` if KVM)      |
| RAM            | 1024 MiB minimum. Less and the kheap allocator panics.  |
| Boot order     | CD-ROM first, then IDE disk                             |
| CD-ROM (ide2)  | `local:iso/smolos-ubuntu-v1.1.iso`                      |
| Hard disk      | IDE bus, ide0 — at least **16 MiB** (was 64 MiB in v1.0). The shipped `.img` is 16 MiB total. SmolFS auto-formats on first mount. |
| Network device | virtio (`virtio-net-pci`). Bridged to vmbr0 if you want internet from the Network app. **Required:** the kernel only knows this NIC. |
| Display        | std (default). vmware works too, cirrus is the fallback. |
| Keyboard       | en-us (PS/2 emulated)                                    |
| Mouse          | PS/2 (no USB tablet — the OS only knows PS/2 mouse)     |

## Importing the raw image

```
qm importdisk <vmid> smolos-ubuntu-v1.1.img <storage-pool>
qm set <vmid> --ide0 <storage-pool>:vm-<vmid>-disk-0
qm set <vmid> --boot order=ide0
```

Proxmox will resize the imported disk up to the storage pool's
allocation but the SmolFS metadata only ever uses sectors
2048..18560 of the resulting volume. The MBR partition entry will
*not* automatically grow — that's intentional.

## Known to work

- Proxmox VE 8.x with SeaBIOS, kvm64 CPU, virtio-net, IDE disk.
- QEMU 7.x and 8.x with the equivalent CLI:
  ```
  qemu-system-x86_64 \
      -drive format=raw,file=smolos-ubuntu-v1.1.img,if=ide \
      -m 1024 \
      -nic user,model=virtio-net-pci \
      -boot order=c
  ```

## Known to NOT work

- **Real hardware.** Not a supported target.
- OVMF / UEFI — the bootloader is BIOS-only.
- USB-only mouse/keyboard without legacy PS/2 emulation.
- 256 MiB RAM (panics in `kheap_init`).
- NIC models other than virtio-net (legacy PCI lookup matches that
  vendor/device pair specifically).
