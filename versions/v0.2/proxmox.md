# Running SmolOS v0.2 in Proxmox

SmolOS is a BIOS-only legacy OS. UEFI/OVMF firmware will not boot it.

## One-time: upload the ISO

1. Open the storage that holds your ISOs (`local` by default).
2. **ISO Images** tab → **Upload** → choose `versions/v0.2/smolos-win98-v0.2.iso`.

## Create the VM

1. **Create VM**.
2. **General** — name it (`smolos-v0.2`).
3. **OS** — ISO image: `smolos-win98-v0.2.iso`. Type: `Other`.
4. **System** — BIOS: **SeaBIOS**. Machine: **i440fx** (default).
5. **Disks** — *delete* the default SCSI disk. If you want SmolFS
   persistence, attach a small **IDE** disk (32 MiB is plenty) — but
   easier is to upload `smolos-win98-v0.2.img` to a content storage and import
   it (see "Persistent storage" below).
6. **CPU** — 1 core. Type: `kvm64` is fine.
7. **Memory** — 256 MiB.
8. **Network** —
   - Bridge: your normal Proxmox bridge (`vmbr0` is typical).
   - Model: **VirtIO (paravirtualized)**. **This matters** — SmolOS's
     driver only handles virtio-net, not Intel E1000 or Realtek 8139.
   - Firewall: leave default.
9. **Confirm** → Finish.

## Boot it

1. **Start** the VM, open **Console**.
2. The boot sequence is the same as v0.1 (splash → login → desktop).
   `user` is pre-filled; press Enter.
3. Within ~2 seconds of reaching the desktop the OS will DHCP-acquire
   an address from Proxmox's bridge. Open the **Network** app to see it.

## Persistent storage (optional)

To run with SmolFS persistence, you need to make `smolos-win98-v0.2.img` the
boot disk instead of (or alongside) the ISO:

```
qm importdisk <VMID> versions/v0.2/smolos-win98-v0.2.img <storage>
```

Then in the VM's Hardware tab, attach the imported disk as **IDE 0**
and set the boot order so IDE 0 boots first. Now anything you save
through Notepad, Files, Paint etc. survives reboots.

## Verifying networking

In the **Network** app on the desktop:

- **Status** should reach `online` within a few seconds.
- **Address** should show an IP from your bridge's DHCP range.
- Type a hostname or IP into the Ping field and press Enter. A reply
  appears in the log on the next 100 ms tick.

If it stays at `DHCP discover` indefinitely:

- Check the VM's NIC model is **VirtIO**, not E1000/Realtek.
- Check the bridge has a working DHCP server. If your environment uses
  static addressing only, SmolOS won't get an IP — it has no manual-
  config UI yet.
- The serial log (the QEMU console accessible via `qm terminal <VMID>`)
  will print `[net] virtio-net at ...` if the device was found, or
  `[net] no virtio-net device on PCI` if not.

## If it doesn't boot

Same checks as v0.1:

- BIOS must be **SeaBIOS**, not OVMF.
- Boot order must put the CD/IDE before any other drive.
- Real-hardware CD boot may still not work (the bootloader assumes
  512-byte sectors). Use the IMG-on-IDE path on hardware.
