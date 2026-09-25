# SmolOS Server v5.6 — Proxmox VM spec

**This release targets Proxmox (and plain QEMU/KVM) only.** Real
hardware is not supported: the bootloader needs an IDE disk (512-byte
sectors) or an El Torito CD, and the network driver is QEMU's
`virtio-net-pci`.

| File                       | Role                                                                     |
| -------------------------- | ------------------------------------------------------------------------ |
| `smolos-server-v5.6.img`   | Pre-installed 16 MiB disk: import it, resize the disk, start, set it up in a web browser. |
| `smolos-server-v5.6.iso`   | Installer CD: boot it with an empty IDE disk attached; Setup installs the server and restarts. |
| `smolos-server-v5.6.sup`   | Update file for a server that runs an earlier build (Control Panel > Update & Restore). |

## Full VM spec (copy-paste)

| Field            | Value                                                   |
| ---------------- | ------------------------------------------------------- |
| BIOS             | SeaBIOS (not OVMF / UEFI)                               |
| Machine          | `pc` (i440fx). **Not `q35`**: its disks sit on AHCI, which SmolOS cannot drive (the VM screen then says "No disk found") |
| CPU              | 1 socket × 1 to 8 cores, `kvm64` or `host`. v5.6 uses up to 8 (more are left idle); 4 is a good start. Core 0 runs the kernel, core 1 the network (with 2+ cores), the rest the programs: Control Panel > Hardware & Power > Processor |
| RAM              | 1024 MiB recommended; 64 MiB is the least tested (every service starts). Memory programs do not use holds the disk cache |
| Hard disk        | **IDE** (ide0), imported from `smolos-server-v5.6.img`, then resized to the size you want (up to 128 GiB): C: grows to fill it at the first start. Not SCSI / VirtIO Block / SATA (Proxmox's default for new disks is SCSI): without an IDE disk the server cannot start its programs, and the VM screen says "No disk found". |
| Network          | **VirtIO** (`virtio-net-pci`), bridged to `vmbr0`       |
| Display          | std (the screen shows the address to open)             |
| Serial port      | optional: Hardware > Add > Serial Port (socket); then Console > xterm.js gives Administrators a sign-in |
| QEMU Guest Agent | optional: Options > QEMU Guest Agent > Enabled (Proxmox then shows the IP, shuts down through the agent and freezes C: around backups) |

```
qm create <vmid> --name smolos-server --memory 1024 --cpu kvm64 --cores 4 --bios seabios --machine pc \
    --net0 virtio,bridge=vmbr0 --vga std --serial0 socket --agent enabled=1
qm importdisk <vmid> smolos-server-v5.6.img <storage-pool>
qm set <vmid> --ide0 <storage-pool>:vm-<vmid>-disk-0 --boot order=ide0
qm resize <vmid> ide0 32G          # any size up to 128G; C: grows to it at the first start
qm start <vmid>
```

Then open the address the VM screen shows (`http://<address>:5000`, or
`http://smolos.local:5000` from a computer that speaks mDNS) and follow
the wizard. Afterwards the web admin is `https://<address>:5001`
(a certificate the server made itself: compare its fingerprint with
Control Panel > Security). Without a DHCP server the server takes
`192.168.1.250/24` after a minute. Proxmox's **Shutdown** presses the
ACPI power button (a clean shutdown); **Reboot** and **Stop** behave as
on any VM.

A disk made bigger later (`qm resize`): Storage Manager > Expand C:
(applied at the next restart; take a snapshot first). Updates: Control
Panel > Update & Restore > Manual update... with a `.sup` file (take a
snapshot first: the boot area is rewritten in place).

## Cores, memory and the swap file (v5.6)

- **Cores.** Give the VM up to 8; `cpu` in the Terminal (or Info Center >
  Processor) shows what each does. `C:\system\cpu.cfg` (Control Panel >
  Hardware & Power > Processor) can start fewer (`cores=1` behaves as
  v5.5), keep the last cores free (`reserve=N`), put the network back on
  core 0 (`net=0`) or keep the old interrupt controller (`ioapic=off`);
  those take effect at the next start. A program can be given a home
  core at once (`pin.NAME=K`).
- **Memory.** Programs get memory when they touch it, share their code,
  and give freed memory back; memory nobody uses holds a copy of recently
  read disk blocks (the disk cache), which programs get back the moment
  they need it. `mem` in the Terminal (or Info Center > Memory) shows
  where it is.
- **The swap file.** On a disk with room (C: keeps a tenth of itself and
  256 MiB free), the server makes `C:\system\swapfile` at a start: as
  big as the memory, 64 MiB to 1 GiB. Its pages are encrypted with a key
  that exists only while the server runs, so backups and snapshots carry
  that file (up to 1 GiB) but nothing readable in it. On thin storage the
  file takes its full size once written. `swap=off` (or `swap=N`, MiB) in
  `C:\system\memory.cfg` changes it at the next start; `swap` in the
  Terminal shows it.
- **KVM.** Everything was measured under QEMU without KVM (TCG); with KVM
  the port-I/O disk and the moves between cores cost far less.

## Installing from the ISO instead

```
qm create <vmid> --name smolos-server --memory 1024 --cpu kvm64 --cores 4 --bios seabios --machine pc \
    --ide0 <storage-pool>:32 --ide2 <iso-storage>:iso/smolos-server-v5.6.iso,media=cdrom \
    --net0 virtio,bridge=vmbr0 --vga std --boot order=ide2;ide0
qm start <vmid>      # Setup runs in the console (ENTER, A, ENTER); after the restart:
qm set <vmid> --boot order=ide0
```

Setup formats the whole disk; the server then starts and shows its
address like the pre-installed image.

## Known to work

QEMU 8.2 (TCG, no KVM), headless, with the devices above, at 1, 2, 4, 8
and 12 cores (8 are used):

```
qemu-system-x86_64 -drive format=raw,file=smolos-server-v5.6.img,if=ide -m 1024 -smp 4 -vga std \
    -nic user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:5000-:5000,hostfwd=tcp:127.0.0.1:5001-:5001 \
    -chardev socket,path=/tmp/qga.sock,server=on,wait=off,id=qga0 \
    -device virtio-serial-pci -device virtserialport,chardev=qga0,name=org.qemu.guest_agent.0 \
    -serial unix:/tmp/ttyS0.sock,server=on,wait=off
```

`system_powerdown` on the QMP socket is Proxmox's Shutdown;
`socat - UNIX-CONNECT:/tmp/qga.sock` speaks to the guest agent
(`{"execute":"guest-network-get-interfaces"}`);
`socat -,raw,echo=0 UNIX-CONNECT:/tmp/ttyS0.sock` is the serial
console. A LAN without DHCP was tested with QEMU's `-netdev socket`
and raw Ethernet frames (`tools/test_lan.py`).

Not verified on a real Proxmox host for this release: the devices are
the ones Proxmox gives the VM with the settings above, but nobody has
clicked through Proxmox's own Summary, Shutdown and backup screens yet.

## Known to NOT work

- Real hardware; OVMF / UEFI; the `q35` machine type (tested: no disk
  is found; the VM screen says so).
- Disks on SCSI, VirtIO Block or SATA (IDE only); a second disk is not
  used; above 128 GiB the rest of the disk is not used.
- NIC models other than virtio-net.
- Phones and tablets for the web admin (desktop browsers; tested with
  Chromium).
