# Running SmolOS v2.3 in Oracle VirtualBox

SmolOS is a BIOS-booted, 64-bit toy OS. It was developed and tested
against QEMU/KVM and Proxmox, but it boots fine in **Oracle
VirtualBox** as long as you give it the legacy-PC devices it expects:
a BIOS (not EFI), an **IDE** disk with 512-byte sectors, a **PS/2**
mouse + keyboard, a **VESA**-capable display, and at least **1 GiB**
of RAM. This guide covers v2.3 of the Ubuntu desktop edition; the same
recipe works for any v1.x / v2.x desktop or Pi-hole image — just swap
the filename.

> **TL;DR** — VirtualBox can't attach a raw `.img` directly, so convert
> it to a VDI once, attach the VDI to an **IDE** controller, set
> firmware to **BIOS**, RAM to **1024 MB**, pointing device to **PS/2
> Mouse**, and boot. Do *not* boot from the `.iso` as a CD — see
> [CD boot](#why-not-the-iso) below. (VirtualBox can attach VDI / VMDK
> / VHD / HDD images, but never a bare `.img` — hence the one-time
> conversion.)

The artifacts you need ship in this repo:

| File                                       | Use                                              |
| ------------------------------------------ | ------------------------------------------------ |
| `versions/v2.3/smolos-ubuntu-v2.3.img`     | The raw 16 MiB bootable disk — **this is what you boot**. SmolFS is pre-seeded so files persist. |
| `versions/v2.3/smolos-ubuntu-v2.3.iso`     | Read-only CD image. Handy for reading the bundled docs on the host; **not a reliable boot medium** (see below). |

If you'd rather build from source first, see `versions/v2.3/BUILD.md`,
then use `build/smolos-2.3-ubuntu.img` in place of the shipped `.img`.

---

## Option A — the fast path (`VBoxManage` script)

`VBoxManage` ships with every VirtualBox install (Windows:
`C:\Program Files\Oracle\VirtualBox\VBoxManage.exe`; macOS/Linux: on
your `PATH`). This script builds the whole VM end-to-end. Run it from a
checkout of this repo (or edit `IMG` to point at the `.img`).

```bash
VM="SmolOS-v2.3"
IMG="versions/v2.3/smolos-ubuntu-v2.3.img"   # source raw image
VDI="$HOME/SmolOS-v2.3.vdi"                   # converted disk VirtualBox will boot

# 1. Convert the raw 16 MiB disk image into a VDI VirtualBox can attach.
#    (VirtualBox cannot attach a bare .img; it needs VDI/VMDK/VHD/HDD.)
VBoxManage convertfromraw "$IMG" "$VDI" --format VDI

# 2. Create and register a 64-bit VM.
VBoxManage createvm --name "$VM" --ostype Other_64 --register

# 3. Firmware = BIOS (NOT EFI), 1 GiB RAM, long mode, VESA-friendly GPU,
#    PS/2 input, boot from the hard disk.
VBoxManage modifyvm "$VM" \
    --firmware bios \
    --memory 1024 \
    --longmode on \
    --ioapic on \
    --graphicscontroller vboxvga --vram 16 \
    --mouse ps2 --keyboard ps2 \
    --boot1 disk --boot2 none --boot3 none --boot4 none

# 4. (Optional) virtio-net on NAT so the Network app can get online.
#    The desktop boots fine without this; skip it if you don't care.
VBoxManage modifyvm "$VM" --nic1 nat --nictype1 virtio

# 5. Add an IDE controller and attach the VDI as the PRIMARY MASTER.
#    SmolOS's ATA driver only talks to the primary IDE master, so this
#    port/device pairing matters.
VBoxManage storagectl "$VM" --name "IDE" --add ide --controller PIIX4 --bootable on
VBoxManage storageattach "$VM" --storagectl "IDE" \
    --port 0 --device 0 --type hdd --medium "$VDI"

# 6. Boot it.
VBoxManage startvm "$VM"
```

You should see `SmolOS stage1...` from the BIOS, then the graphics-mode
splash + progress bar, then the login dialog (username `ubuntu`
pre-filled — press **Enter**), the Welcome tour, and the desktop.

To remove it later: `VBoxManage unregistervm "$VM" --delete`.

---

## Option B — the VirtualBox GUI

### 1. Convert the disk image once

The GUI's "use an existing virtual hard disk" picker only accepts
VirtualBox's own disk formats (VDI / VMDK / VHD / HDD), never a raw
`.img`, so do this conversion first from a terminal:

```bash
VBoxManage convertfromraw versions/v2.3/smolos-ubuntu-v2.3.img \
    "$HOME/SmolOS-v2.3.vdi" --format VDI
```

### 2. Create the VM

1. **Machine ▸ New** (skip the "unattended install" wizard — click
   **Expert Mode** or just leave install media empty).
2. **Name**: `SmolOS-v2.3`.
3. **Type**: `Other`. **Version**: `Other/Unknown (64-bit)`.
   (A 64-bit profile is required — SmolOS runs in long mode.)
4. **Memory size**: **1024 MB** (the amount SmolOS is built and tested
   against; the PMM caps usable RAM at 1 GiB, so more isn't used).
5. **Hard disk**: choose **Use an existing virtual hard disk file**,
   click the folder icon, **Add**, and select the
   `SmolOS-v2.3.vdi` you converted in step 1. Finish.

### 3. Fix the VM settings before first boot

Open **Settings** for the new VM and change these (defaults are wrong
for SmolOS):

| Page                          | Setting                          | Value                                         |
| ----------------------------- | -------------------------------- | --------------------------------------------- |
| **System ▸ Motherboard**      | Enable EFI                       | **OFF** (SmolOS is BIOS-only)                 |
| System ▸ Motherboard          | Pointing Device                  | **PS/2 Mouse** (default is USB Tablet — the mouse won't work otherwise) |
| System ▸ Motherboard          | Base Memory                      | 1024 MB                                        |
| System ▸ Processor            | Processor(s)                     | 1 (SmolOS is single-core)                     |
| **Display ▸ Screen**          | Graphics Controller              | **VBoxVGA** (full legacy VESA/VBE support)    |
| Display ▸ Screen              | Video Memory                     | 16 MB or more                                  |
| **Storage**                   | Controller                       | The disk must hang off an **IDE** controller (PIIX4) as **Primary Master**. If the wizard put the VDI on a SATA controller, remove it and re-add it under the IDE controller. |
| **Network ▸ Adapter 1**       | (optional) Attached to          | NAT                                            |
| Network ▸ Adapter 1          | (optional) Adapter Type          | **Paravirtualized Network (virtio-net)** — the only NIC SmolOS knows |

Leave ACPI enabled (default) — SmolOS uses the VirtualBox ACPI port for
**Start ▸ Shut Down**, so a clean shutdown powers the VM off.

### 4. Boot

**Start** the VM. Same boot sequence as Option A.

---

## Why these settings (the SmolOS hardware contract)

Every setting above maps to something the kernel actually assumes.
Nothing here is cargo-cult:

| VirtualBox setting          | Why SmolOS needs it                                                                 |
| --------------------------- | ---------------------------------------------------------------------------------- |
| **BIOS firmware (not EFI)** | `src/boot/boot.asm` is a 16-bit real-mode MBR that uses BIOS `INT 13h` / `INT 10h`. There is no UEFI loader; EFI firmware never reaches stage 1. |
| **IDE disk, primary master**| `src/kernel/ata.c` is an ATA-PIO driver bound to the **primary IDE master** at the legacy I/O ports. On a SATA/AHCI-only setup the OS still *boots* (via BIOS), but it can't find the disk for SmolFS and falls back to volatile ramfs — your files won't persist. |
| **512-byte sectors**        | Stage 1 (`src/boot/boot.asm`) queries the boot device's native sector size and reads stage 2 / the kernel in LBA units of that size. IDE hard disks report 512-byte sectors — which the on-disk layout and SmolFS assume — while the CD path reports 2048-byte sectors and is unreliable (see below). |
| **1 GiB RAM**               | 1 GiB is the spec'd and tested amount. The physical memory manager caps usable RAM at 1 GiB; the kernel heap claims up to 8 MiB up front, degrading to a 1 MiB floor, and only panics if the PMM can't supply even that. Give the VM 1024 MB to match what SmolOS is built against. |
| **PS/2 mouse + keyboard**   | `src/kernel/mouse.c` / `src/kernel/kbd.c` drive the 8042 PS/2 controller only. A USB tablet/keyboard with no PS/2 emulation gives you a dead cursor. |
| **VBoxVGA / VESA**          | `src/boot/stage2.asm` sets a VESA linear-framebuffer mode via VBE `INT 10h AX=4F02h` (1024×768×24, falling back to 800×600 / 640×480). VBoxVGA exposes those modes; if none are available SmolOS drops to VGA text mode + a recovery shell. |
| **virtio-net (optional)**   | `src/kernel/net.c` only knows the `virtio-net-pci` device. With any other NIC model the Network app just reports "no NIC". The desktop boots fine without networking. |
| **Single CPU**              | The scheduler is built around the 8259 PIC + PIT on one core; extra cores are unused. |

## Why not the `.iso`?

You *can* attach `smolos-ubuntu-v2.3.iso` as a CD, but don't try to
**boot** from it. SmolOS uses a `-no-emul-boot` El Torito CD, and under
that path the BIOS presents the boot device with **2048-byte** sectors
while the boot file isn't 2048-aligned. Stage 1 can't reliably re-read
stage 2 / the kernel from that layout, so CD boot lands in garbage. This
is documented directly in `src/boot/boot.asm` and the Makefile's
`run-cd` comment — the IDE/HDD path is the supported one on every
hypervisor, VirtualBox included.

The ISO is still useful: mount it on your **host** to read the bundled
`README.TXT` / `BOOT.TXT` / `CHANGELOG.TXT` / `LICENSE.TXT` without
booting anything.

## Persistence

Because you boot the **writable VDI** (converted from the pre-seeded
`.img`), SmolFS is mounted read-write off the IDE disk. Anything you
save through Notepad, WordPad, Paint, the Files app, or the shell
survives a reboot of the VM. The boot banner and the Explorer status
bar tell you which storage path the kernel picked: `SmolFS on IDE disk`
(good) vs `ramfs (volatile, no disk)` (the disk wasn't found — recheck
that the VDI is on the IDE primary master).

A snapshot of the VM, or a copy of the `.vdi`, is the easiest way to
back up your SmolFS state.

## Troubleshooting

| Symptom                                            | Cause / fix                                                                                          |
| -------------------------------------------------- | --------------------------------------------------------------------------------------------------- |
| `VT-x is not available` / VM won't start 64-bit    | 64-bit guests need hardware virtualization. Enable VT-x/AMD-V in your host BIOS, and disable Hyper-V / WSL2 on Windows if they're holding VT-x. Don't run VirtualBox itself inside another VM without nested virtualization. |
| Boots to a text screen / recovery shell, no desktop| The guest couldn't set a VESA mode. Switch Graphics Controller to **VBoxVGA** and give it 16 MB+ VRAM. |
| Mouse cursor doesn't move                          | Pointing device is still **USB Tablet**. Set it to **PS/2 Mouse** under System ▸ Motherboard.        |
| Panic mentioning `kheap_init` / `PMM` at boot       | The VM was given far too little RAM to seed the kernel heap. Set Base Memory to **1024 MB**.          |
| Desktop is fine but files vanish after reboot      | The disk is on a SATA controller (ramfs fallback). Re-attach the VDI to the **IDE** controller as Primary Master. |
| Network app says "no NIC"                          | Adapter Type isn't virtio. Set Adapter 1 to **Paravirtualized Network (virtio-net)**. (Desktop-only feature; ignore if you don't need it.) |
| Nothing boots; black screen after `stage1`         | You're booting the **CD/ISO**. Remove the optical medium from the boot order and boot the **VDI hard disk** instead. |

## Sources

VirtualBox specifics in this guide were checked against Oracle's
official documentation:

- [`VBoxManage convertfromraw`](https://docs.oracle.com/en/virtualization/virtualbox/6.0/user/vboxmanage-convertfromraw.html)
- [`VBoxManage modifyvm`](https://docs.oracle.com/en/virtualization/virtualbox/6.0/user/vboxmanage-modifyvm.html) (`--firmware bios`, `--nictype1 virtio`, `--mouse ps2`, `--graphicscontroller`)
