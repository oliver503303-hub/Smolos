# SmolOS v2.2 — Proxmox VM spec

**This image targets Proxmox (and plain QEMU/KVM) only.** Real
hardware is not supported — the bootloader assumes 512-byte IDE
sectors and the network stack is wired to the QEMU `virtio-net-pci`
device.

v2.2 ships **two artefacts** with the same roles as v2.1:

| File                          | Role                                                                                          |
| ----------------------------- | --------------------------------------------------------------------------------------------- |
| `smolos-ubuntu-v2.2.iso`      | Demo CD. Read-only. Boot it standalone and SmolFS falls back to ramfs (volatile, no disk).    |
| `smolos-ubuntu-v2.2.img`      | Writable raw disk. SmolFS region is pre-formatted on the host with the v2.2 doc set.          |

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
| CD-ROM (ide2)  | `local:iso/smolos-ubuntu-v2.2.iso`                      |
| Hard disk      | IDE bus, ide0 — at least **16 MiB**. The shipped `.img` is 16 MiB total. |
| Network device | virtio (`virtio-net-pci`). Bridged to vmbr0 if you want internet from the Network app. **Required:** the kernel only knows this NIC. |
| Display        | std (default). vmware works too, cirrus is the fallback. |
| Keyboard       | en-us (PS/2 emulated)                                    |
| Mouse          | PS/2 (no USB tablet — the OS only knows PS/2 mouse)     |

## v2.2-specific notes

- **Two-line release on the Desktop side.** The change vs v2.1 is:
  (1) the version-string bump (`2.1` → `2.2`), (2) a SmolFS
  atomicity ordering fix in `sfs_write` / `sfs_unlink` so a
  mid-flight allocation or write failure no longer leaves the
  in-memory bitmap and the on-disk inode out of sync, and (3) two
  new shell built-ins: `head [-n N] <file>` and `tail [-n N]
  <file>`. All v2.1 features carry over unchanged.
- **Boot banner now reads** `=== SmolOS Desktop Edition v2.2 …`.
  About dialog, sysinfo app, terminal `ver`, and shell `ver` all
  pick up `v2.2` from the version macros.
- **Smoke test the new commands** from the in-window terminal:
  ```
  smolos$ head readme.txt
  smolos$ tail -n 2 readme.txt
  smolos$ head -n 1 readme.txt
  ```

Everything else from `versions/v2.1/proxmox.md` (BIOS memory map,
persistence, text-mode fallback, panic with register dump,
watchdog) applies unchanged.

## Importing the raw image

```
qm importdisk <vmid> smolos-ubuntu-v2.2.img <storage-pool>
qm set <vmid> --ide0 <storage-pool>:vm-<vmid>-disk-0
qm set <vmid> --boot order=ide0
```

## Known to work

- Proxmox VE 8.x with SeaBIOS, kvm64 CPU, virtio-net, IDE disk.
- QEMU 7.x and 8.x with the equivalent CLI:
  ```
  qemu-system-x86_64 \
      -drive format=raw,file=smolos-ubuntu-v2.2.img,if=ide \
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
