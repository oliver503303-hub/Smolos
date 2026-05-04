# SmolOS v1.4 — Proxmox VM spec

**This image targets Proxmox (and plain QEMU/KVM) only.** Real
hardware is not supported — the bootloader assumes 512-byte IDE
sectors and the network stack is wired to the QEMU `virtio-net-pci`
device.

v1.4 ships **two artefacts** with the same roles as v1.3:

| File                          | Role                                                                                          |
| ----------------------------- | --------------------------------------------------------------------------------------------- |
| `smolos-ubuntu-v1.4.iso`      | Demo CD. Read-only. Boot it standalone and SmolFS falls back to ramfs (volatile, no disk).    |
| `smolos-ubuntu-v1.4.img`      | Writable raw disk. SmolFS region is pre-formatted on the host with the v1.4 doc set.         |

The boot banner and the GUI Explorer's status bar both label which
storage path the running kernel actually picked: `SmolFS on IDE disk`
vs `ramfs (volatile, no disk)`.

## Full VM spec (copy-paste)

| Field          | Value                                                   |
| -------------- | ------------------------------------------------------- |
| BIOS           | SeaBIOS (NOT OVMF / UEFI — SmolOS will not boot)        |
| Machine        | `pc` (i440fx). `q35` works but i440fx is the tested path. |
| CPU            | 1 socket × 1 core, type `kvm64` (or `host` if KVM)      |
| RAM            | 1024 MiB minimum.                                       |
| Boot order     | CD-ROM first, then IDE disk                             |
| CD-ROM (ide2)  | `local:iso/smolos-ubuntu-v1.4.iso`                      |
| Hard disk      | IDE bus, ide0 — at least **16 MiB**. The shipped `.img` is 16 MiB total. |
| Network device | virtio (`virtio-net-pci`). Bridged to vmbr0 if you want internet from the Network app. **Required:** the kernel only knows this NIC. |
| Display        | std (default). vmware works too, cirrus is the fallback. |
| Keyboard       | en-us (PS/2 emulated)                                    |
| Mouse          | PS/2 (no USB tablet — the OS only knows PS/2 mouse)     |

## v1.4-specific notes

- **Single-line release on the Desktop side.** The change vs v1.3 is
  the version-string bump (1.3 → 1.4) and one cleanup in the
  text-mode recovery shell's welcome banner. All v1.3 features (BIOS
  E820 honored, persistence story, SmolFS shell + GUI commands,
  text-mode fallback, panic dump, doc-set in ISO root) carry over
  unchanged.
- **Boot banner now reads** `=== SmolOS Desktop Edition v1.4 …`.
  About dialog, sysinfo app, terminal `ver`, and shell `ver` all
  pick up `v1.4` from the version macros.
- **Text-mode fallback banner** now reads `Type 'help' for commands.
  This is the v1.4 text-mode fallback.` — derived from the macro
  rather than a hardcoded literal.
- **BOOT.TXT** in the ISO root and SmolFS seed area references v1.4
  in the VESA-fallback recovery section.

Everything else from `versions/v1.3/proxmox.md` (BIOS memory map,
persistence, text-mode fallback, panic with register dump,
watchdog) applies unchanged.

## Importing the raw image

```
qm importdisk <vmid> smolos-ubuntu-v1.4.img <storage-pool>
qm set <vmid> --ide0 <storage-pool>:vm-<vmid>-disk-0
qm set <vmid> --boot order=ide0
```

## Known to work

- Proxmox VE 8.x with SeaBIOS, kvm64 CPU, virtio-net, IDE disk.
- QEMU 7.x and 8.x with the equivalent CLI:
  ```
  qemu-system-x86_64 \
      -drive format=raw,file=smolos-ubuntu-v1.4.img,if=ide \
      -m 1024 \
      -nic user,model=virtio-net-pci \
      -boot order=c
  ```

## Known to NOT work

- **Real hardware.** Not a supported target.
- OVMF / UEFI — the bootloader is BIOS-only.
- USB-only mouse/keyboard without legacy PS/2 emulation.
- 256 MiB RAM (kheap will fail to grow).
- NIC models other than virtio-net.
