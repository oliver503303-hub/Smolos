# SmolOS v1.4 — Proxmox VM spec

**This image targets Proxmox (and plain QEMU/KVM) only.** Real
hardware is not supported — the bootloader assumes 512-byte IDE
sectors and the network stack is wired to the QEMU `virtio-net-pci`
device.

v1.4 ships **two artefacts** with deliberately different roles:

| File                          | Role                                                                                          |
| ----------------------------- | --------------------------------------------------------------------------------------------- |
| `smolos-ubuntu-v1.4.iso`      | Demo CD. Read-only. Boot it standalone and SmolFS falls back to ramfs (volatile, no disk).    |
| `smolos-ubuntu-v1.4.img`      | Writable raw disk. SmolFS region is **pre-formatted on the host** with the v1.4 doc set.     |

The boot banner and the GUI Explorer's status bar both label which
storage path the running kernel actually picked: `SmolFS on IDE disk`
vs `ramfs (volatile, no disk)`.

## Full VM spec (copy-paste)

| Field          | Value                                                   |
| -------------- | ------------------------------------------------------- |
| BIOS           | SeaBIOS (NOT OVMF / UEFI — SmolOS will not boot)        |
| Machine        | `pc` (i440fx). `q35` works but i440fx is the tested path. |
| CPU            | 1 socket × 1 core, type `kvm64` (or `host` if KVM)      |
| RAM            | 1024 MiB minimum. Less and the kheap allocator may fail to grow under load. |
| Boot order     | CD-ROM first, then IDE disk                             |
| CD-ROM (ide2)  | `local:iso/smolos-ubuntu-v1.4.iso`                      |
| Hard disk      | IDE bus, ide0 — at least **16 MiB**. The shipped `.img` is 16 MiB total. SmolFS now mounts a host-pre-seeded structure on first boot; v1.2's mount-time fsck still applies if the previous mount was unclean. |
| Network device | virtio (`virtio-net-pci`). Bridged to vmbr0 if you want internet from the Network app. **Required:** the kernel only knows this NIC. |
| Display        | std (default). vmware works too, cirrus is the fallback. |
| Keyboard       | en-us (PS/2 emulated)                                    |
| Mouse          | PS/2 (no USB tablet — the OS only knows PS/2 mouse)     |

## v1.4-specific notes

- **No-NIC boot.** New in v1.4: if you forget to attach a virtio-net
  device, the Desktop edition still booted in v1.3 — but the
  Pi-hole edition would panic. v1.4 lets the Pi-hole edition boot
  in a degraded offline mode too (the status panel shows
  `Status: no NIC`). Attach virtio-net and reboot to restore DNS.
  This change affects the Pi-hole edition specifically; the Desktop
  edition's offline boot was already graceful and is unchanged.

## Inherited from v1.3

- **BIOS memory map honored.** v1.4 reads the E820 table from SeaBIOS
  and only frees frames the BIOS marked usable. Expect serial lines
  `[pmm] e820[k] ... type=N (usable|reserved|...)` for each region
  (typically 5–7 entries on a 1 GiB Proxmox VM), followed by
  `[pmm] e820 freed N frames (M MiB usable...)`.
- **Persistence is real.** The shipped `.img` already has SmolFS
  formatted and seeded with README.TXT, VERSION.TXT, BOOT.TXT,
  LICENSE.TXT, CHANGELOG.TXT, welcome.txt, motd. Files you create
  in the running OS (Notepad, shell `write`, etc.) survive across
  reboots in the same `.img`.
- **Text-mode fallback.** If your hypervisor presents a VBE-less
  display (rare on Proxmox; common on a `-vga none` QEMU), v1.4 will
  drop to VGA text mode 0x03 and run a small recovery shell instead
  of hanging like v1.2 did. The fallback is clearly labelled on the
  serial log: `[boot] fb=0xb8000 80x25 0bpp flags=0x1`.
- **Panic with register dump.** A kernel panic now renders the full
  register state (RAX..R15, CR0/CR2/CR3/CR4, CS/SS, RIP+16, RBP
  backtrace) to both serial and the screen, and waits for
  Ctrl+Alt+Del to reboot. v1.2's "purple screen of death" is
  superseded.
- **Watchdog auto-reboot inherited from v1.2.** A new `kwd` kernel
  task watches the PIT IRQ stream. If the scheduler jams the box
  reboots itself after 20 s rather than waiting for an operator.
  Expect `[kwd] kernel alive: uptime=Ns heap=AK/BK` lines on the
  serial console roughly every 30 s — they're the heartbeat, not an
  error.

## Importing the raw image

```
qm importdisk <vmid> smolos-ubuntu-v1.4.img <storage-pool>
qm set <vmid> --ide0 <storage-pool>:vm-<vmid>-disk-0
qm set <vmid> --boot order=ide0
```

Proxmox will resize the imported disk up to the storage pool's
allocation but the SmolFS metadata only ever uses sectors
2048..18560 of the resulting volume.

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
- NIC models other than virtio-net (legacy PCI lookup matches that
  vendor/device pair specifically).
