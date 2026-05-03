# Running SmolOS v0.1 in Proxmox

SmolOS is a BIOS-only legacy OS. UEFI/OVMF firmware will not boot it.

## One-time: upload the ISO

1. In the Proxmox UI: open the storage that holds your ISOs (`local`
   by default).
2. Pick the **ISO Images** tab → **Upload** → choose
   `versions/v0.1/smolos-win98-v0.1.iso` from this repo.

## Create the VM

1. **Create VM**.
2. **General** tab — give it a name (e.g. `smolos-v0.1`).
3. **OS** tab —
   - ISO image: the `smolos-win98-v0.1.iso` you just uploaded.
   - Type: `Other`. Version: leave blank.
4. **System** tab —
   - BIOS: **SeaBIOS** (NOT OVMF/UEFI).
   - Machine: **i440fx** (the default). q35 also works.
   - SCSI Controller: anything; SmolOS doesn't talk to it.
5. **Disks** tab — *delete* the default SCSI disk if you don't want
   persistence (v0.1 has no SmolFS-on-disk path because there's no .img
   shipped — the OS will run with its built-in ramfs).
   If you want a disk anyway, attach a small **IDE** disk (32 MiB is
   enough). SmolOS only sees IDE.
6. **CPU** tab — 1 core. Type: `kvm64` is fine.
7. **Memory** tab — 256 MiB.
8. **Network** tab — *no NIC*. v0.1 has no driver. (You can attach one;
   it'll just be ignored.)
9. **Confirm** → Finish.

## Boot it

1. **Start** the VM, then open its **Console**.
2. You should see, in order:
   - `SmolOS booting...` from the BIOS console.
   - The teal SMOLOS ASCII splash with a progress bar.
   - The Win98-style login dialog with `user` pre-filled. Press
     **Enter**.
   - The Welcome / Tour wizard. Click Skip or read it.
   - The desktop.

## If it doesn't boot

- "No bootable device" → BIOS is set to OVMF instead of SeaBIOS. Edit
  the VM's Hardware → BIOS, switch to SeaBIOS, restart.
- Black screen after the BIOS logo → confirm the boot order has the
  CD before the disk: VM → Options → Boot Order, drag the IDE/CDROM up.
- Triple-fault loop on real hardware (not Proxmox/QEMU) → v0.1's
  bootloader assumes 512-byte sector reads, which most BIOSes provide
  on IDE but not on CD. Use v0.2+ if you need CD boot on hardware.
