# SmolOS v3.2 — Proxmox VM spec

**This image targets Proxmox (and plain QEMU/KVM) only.** Real
hardware is not supported — the bootloader assumes 512-byte IDE
sectors and the network stack is wired to the QEMU `virtio-net-pci`
device.

v3.2 ships **two artefacts** with the same roles as v2.3:

| File                      | Role                                                                                       |
| ------------------------- | ------------------------------------------------------------------------------------------ |
| `smolos-xp-v3.2.iso`      | Demo CD. Read-only. Boot it standalone and SmolFS falls back to ramfs (volatile, no disk). |
| `smolos-xp-v3.2.img`      | Writable raw disk. SmolFS region is pre-formatted on the host with the v3.2 doc set.       |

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
| Boot order     | IDE disk first (the `.img`); CD only for the demo ISO   |
| Hard disk      | IDE bus, ide0 — at least **16 MiB**. The shipped `.img` is 16 MiB total. |
| Network device | virtio (`virtio-net-pci`). Bridged to vmbr0 if you want internet from the Network app. Optional — no NIC just means "no NIC" in the tray/Network app. |
| Display        | std (default). 1024x768x32 is picked by stage2; 800x600 and 24 bpp are fallbacks; VGA text is the last resort. |
| Keyboard       | en-us (PS/2 emulated)                                    |
| Mouse          | PS/2 (no USB tablet — the OS only knows PS/2 mouse)     |

## v3.2-specific notes

- **What you see at boot:** black splash with "SmolOS Desktop
  Edition" and sliding blue blocks → blue "Welcome" screen (press
  Enter; any password is accepted; Tab lets you edit the user name)
  → the desktop with the hills wallpaper and the tour wizard.
- **Start menu:** click the green **start** button. Left column =
  pinned programs (32 px icons); right column = My Documents, Recent
  Documents ▸, My Computer, Network, Control Panel, Games ▸, Help and
  Support, Search, Run…; footer = Log Off / Turn Off Computer.
  All Programs ▸ at the bottom-left lists every app. Hovering a row
  with ▸ opens its submenu; Esc or a click outside closes the menu.
- **Turn Off Computer** opens a small dialog with Turn Off / Restart /
  Cancel. Turn Off flushes SmolFS (`sfs_sync_clean`) and uses the
  QEMU/Bochs ACPI port; Restart pulses the 8042 reset line.
- **Taskbar:** clicking the active window's button minimizes it
  (XP behaviour); clicking a minimized one restores it. The tray
  shows a 12-hour clock from the CMOS RTC (QEMU: pass `-rtc
  base=localtime` if you want your wall-clock time).
- **Serial console** (`-serial stdio`) still carries the full boot
  log, `[kwd] kernel alive` heartbeats every 30 s, and — new in
  v3.2 — a `[kwd] WARN: desktop (wm task) has not iterated…` line if
  an app handler ever wedges the desktop.

## Importing the raw image

```
qm importdisk <vmid> smolos-xp-v3.2.img <storage-pool>
qm set <vmid> --ide0 <storage-pool>:vm-<vmid>-disk-0
qm set <vmid> --boot order=ide0
```

## Known to work

- QEMU 8.2 (TCG, no KVM) with:
  ```
  qemu-system-x86_64 \
      -drive format=raw,file=smolos-xp-v3.2.img,if=ide \
      -m 1024 -vga std \
      -nic user,model=virtio-net-pci \
      -serial stdio -rtc base=localtime
  ```
  This is exactly the configuration the release was verified on
  (headless, driven over QMP; screenshots in `screenshots/`).
- Proxmox VE 8.x with SeaBIOS, kvm64 CPU, virtio-net, IDE disk
  (same envelope as every release since v1.1; not re-tested for v3.2).

## Known to NOT work

- **Real hardware.** Not a supported target.
- OVMF / UEFI — the bootloader is BIOS-only.
- USB-only mouse/keyboard without legacy PS/2 emulation.
- 256 MiB RAM (kheap will fail to grow; the wallpaper cache alone is 3 MiB).
- NIC models other than virtio-net.
