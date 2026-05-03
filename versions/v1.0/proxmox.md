# SmolOS v1.0 — Proxmox VM spec

Boot the shipped `smolos-ubuntu-v1.0.iso` from the Proxmox CD on a fresh VM with
the spec below. The OS auto-formats the attached IDE disk on first
boot and persists files there afterwards (mount # increments per
boot — visible in the Files app).

## Full VM spec (copy-paste)

| Field          | Value                                                   |
| -------------- | ------------------------------------------------------- |
| BIOS           | SeaBIOS (NOT OVMF / UEFI — SmolOS will not boot)        |
| Machine        | `pc` (i440fx). `q35` works but the Win98-style PCI walk is calmer on i440fx. |
| CPU            | 1 socket × 1 core, type `kvm64` (or `host` if KVM)      |
| RAM            | 1024 MiB (this is the v1.0 minimum spec — anything less and the kheap allocator panics) |
| Boot order     | CD-ROM first, then IDE disk                             |
| CD-ROM (ide2)  | `local:iso/smolos-ubuntu-v1.0.iso` (the v1.0 image from this folder)|
| Hard disk      | IDE bus, ide0 — at least 64 MiB to fit the shipped layout. v1.0 spec asks for 32 GiB to leave room for v1.x SmolFS growth. Unformatted is fine; SmolFS auto-formats on first mount. |
| Network device | virtio (`virtio-net-pci`). Bridged to vmbr0 if you want internet from the Network app. |
| Display        | std (default). vmware works too, cirrus is the fallback. |
| Keyboard       | en-us (PS/2 emulated)                                    |
| Mouse          | PS/2 (no USB tablet — the OS only knows PS/2 mouse)     |

## Known to work

- Proxmox VE 8.x with SeaBIOS, kvm64 CPU, virtio-net, IDE disk.
- QEMU 7.x and 8.x with the equivalent CLI:
  ```
  qemu-system-x86_64 \
      -drive format=raw,file=smolos-ubuntu-v1.0.img,if=ide \
      -m 1024 \
      -nic user,model=virtio-net-pci \
      -boot order=c
  ```

## Known to NOT work

- OVMF / UEFI — the bootloader is BIOS-only.
- USB-only mouse/keyboard without legacy PS/2 emulation.
- 256 MiB RAM (panics in `kheap_init`: PMM exhausted before 8 MiB heap fill).
- v0.x disk images — SmolFS magic still matches but the layout shifted
  (inode region grew from 64 to 128 sectors). v1.0 detects this and
  reformats on first mount, which means losing v0.x files. Either
  back up first or run v0.x in a separate VM.
