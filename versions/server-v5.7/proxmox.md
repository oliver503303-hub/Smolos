# SmolOS Server v5.7 — Proxmox VM spec

**This release targets Proxmox (and plain QEMU/KVM) only.** Real
hardware is not supported: the bootloader needs a BIOS (SeaBIOS) and a
disk with 512-byte sectors, and the network driver is QEMU's
`virtio-net-pci`.

| File                       | Role                                                                     |
| -------------------------- | ------------------------------------------------------------------------ |
| `smolos-server-v5.7.img`   | Pre-installed 16 MiB disk: import it, make the disk bigger, start, set it up in a web browser. |
| `smolos-server-v5.7.iso`   | Installer CD: boot it with an empty IDE or SATA disk attached; Setup installs the server and restarts. |
| `smolos-server-v5.7.sup`   | Update file for a server that runs an earlier build (Control Panel > Update & Restore). |

## Full VM spec (copy-paste)

| Field            | Value                                                   |
| ---------------- | ------------------------------------------------------- |
| BIOS             | SeaBIOS (not OVMF / UEFI)                               |
| Machine          | `pc` (i440fx) or `q35` (v5.7: q35's disks sit on its AHCI adapter, which SmolOS now drives) |
| CPU              | 1 socket × 1 to 8 cores; 4 is a good start. `kvm64` is enough for the server; **`host`** for VM Station (below) |
| RAM              | 1024 MiB recommended (more for VM Station's VMs); 64 MiB is the least tested |
| Hard disk        | **SATA** (sata0) or **IDE** (ide0), imported from `smolos-server-v5.7.img`, then made bigger (up to 2 TiB): at the first start C: grows to fill it and becomes exFAT. Not SCSI / VirtIO Block (Proxmox's default for new disks is SCSI): without an IDE or SATA disk the VM screen says "No disk found". |
| More disks       | optional: Hardware > Add > Hard Disk, **bus SATA or IDE**, any size up to 2 TiB; each can hold a volume (Storage Manager > Create volume...), seen as `C:\Volumes\<name>` |
| Network          | **VirtIO** (`virtio-net-pci`), bridged to `vmbr0`       |
| Display          | std (the screen shows the address to open)             |
| Serial port      | optional: Hardware > Add > Serial Port (socket); then Console > xterm.js gives Administrators a sign-in |
| QEMU Guest Agent | optional: Options > QEMU Guest Agent > Enabled (Proxmox then shows the IP, shuts down through the agent and freezes the disks around backups) |

```
qm create <vmid> --name smolos-server --memory 2048 --cpu host --cores 4 --bios seabios --machine q35 \
    --net0 virtio,bridge=vmbr0 --vga std --serial0 socket --agent enabled=1
                                    # (1024 MiB and --cpu kvm64 are enough without VM Station)
qm importdisk <vmid> smolos-server-v5.7.img <storage-pool>
qm set <vmid> --sata0 <storage-pool>:vm-<vmid>-disk-0 --boot order=sata0
qm resize <vmid> sata0 32G          # any size up to 2T; at the first start C: grows to it, as exFAT
qm set <vmid> --sata1 <storage-pool>:100      # optional: a second disk (100 GiB) for a volume
qm start <vmid>
```

(With `--machine pc` and `--ide0` / `--boot order=ide0` instead it works
the same way.) Then open the address the VM screen shows
(`http://<address>:5000`, or `http://smolos.local:5000` from a computer
that speaks mDNS) and follow the wizard. Afterwards the web admin is
`https://<address>:5001` (a certificate the server made itself: compare
its fingerprint with Control Panel > Security). Without a DHCP server
the server takes `192.168.1.250/24` after a minute. Proxmox's
**Shutdown** presses the ACPI power button (a clean shutdown: the write
cache is written and the volumes are put away); **Reboot** and **Stop**
behave as on any VM (Stop is a power cut: the volumes are checked at the
next start).

A disk made bigger later (`qm resize`): Storage Manager > Expand C:
(applied at the next restart; take a snapshot first). A server set up
with an earlier version has a FAT32 C:: Storage Manager > Convert C: to
exFAT (at the next restart; the disk needs 64 MiB free after C:, and C:
may hold at most 256 MiB of files; take a snapshot first). Updates:
Control Panel > Update & Restore > Manual update... with a `.sup` file
(take a snapshot first: the boot area is rewritten in place).

## More disks and volumes (v5.7)

- Add the disk to the VM (bus **SATA** or **IDE**), start the server, and
  in Storage Manager press **Create volume...** on the new, empty disk:
  it gets one partition, formatted exFAT (or FAT32), and appears as
  `C:\Volumes\<name>` in File Station, the Terminal, SMB, SFTP.
- A disk that already holds a FAT32 or exFAT volume is mounted by itself
  at the start. Up to 7 volumes besides C:.
- **Eject** a volume before taking its disk away from the VM (Proxmox:
  Hardware > the disk > Detach), or shut the server down first.
- Only Administrators write to volumes; everyone else can read them.

## The write cache (v5.7)

Writes to exFAT volumes (C: included when it is exFAT) wait in memory for
at most 5 seconds and go to the disk together. A power cut (Proxmox:
Stop, or the host losing power) can lose the last few seconds of writes,
never a volume: the next start checks and repairs it. Storage Manager >
Memory cache turns the write cache off (every write goes to the disk at
once, slower). A backup (with the guest agent on) writes everything
first.

## VM Station on the Proxmox host (v5.7: Intel too)

VM Station runs Linux VMs inside the SmolOS VM, so the host must pass
hardware virtualization through (nested virtualization):

1. On the Proxmox host, check it is on:
   - Intel: `cat /sys/module/kvm_intel/parameters/nested` says `Y` (or 1).
     If not: `echo "options kvm-intel nested=Y" > /etc/modprobe.d/kvm-intel.conf`,
     then stop every VM and `modprobe -r kvm_intel && modprobe kvm_intel`
     (or reboot the host).
   - AMD (Ryzen, EPYC): `cat /sys/module/kvm_amd/parameters/nested` says 1
     (the default); if not, the same with `kvm-amd` and `kvm_amd`.
2. The SmolOS VM's CPU type must be **`host`** (Hardware > Processors >
   Type), so the VM sees VT-x (with EPT) or AMD-V (with nested paging).
3. Give the VM at least 3 cores and more than 1 GiB of memory: each VM
   runs on a core kept free for it (Control Panel > Hardware & Power >
   Processor, or `cpu set reserve=1`, then restart), and a VM's memory
   comes from above the first GiB.
4. In the SmolOS Terminal, `vm probe` says what it found: `hv=VT-x` or
   `hv=AMD-V`, and `probe=passed` once a test guest ran.

On Intel, VM Station was tested in the Bochs emulator only (its test
guests, and Alpine Linux booting to a shell): no real Intel processor has
run it yet. If `vm probe` fails on your host, its `svm_text=` line says
why.

On a Ryzen PC: run SmolOS itself in a VM there (Proxmox, or QEMU/KVM on
Linux with `-cpu host` and `kvm_amd nested=1`), the same way.

## Cores, memory and the swap file

As in v5.6: up to 8 cores (`cpu` in the Terminal, Control Panel >
Hardware & Power > Processor), memory managed by the server (`mem`,
Info Center > Memory), and on a disk with room an encrypted swap file
`C:\system\swapfile` (`swap`). See `versions/server-v5.6/proxmox.md`.

## Installing from the ISO instead

```
qm create <vmid> --name smolos-server --memory 1024 --cpu host --cores 4 --bios seabios --machine pc \
    --sata0 <storage-pool>:32 --ide2 <iso-storage>:iso/smolos-server-v5.7.iso,media=cdrom \
    --net0 virtio,bridge=vmbr0 --vga std --boot order=ide2;sata0
qm start <vmid>      # Setup runs in the console (ENTER, A, ENTER); after the restart:
qm set <vmid> --boot order=sata0
```

Setup formats the whole disk (C: as exFAT); with more than one disk it
asks which one. The server then starts and shows its address like the
pre-installed image.

## Known to work

QEMU 8.2 (TCG, no KVM), headless: the disk on IDE, on SATA (an AHCI
adapter on `pc`) and on `q35`, 300 GiB disks on IDE and SATA, three more
disks as volumes, at 1 and 4 cores (8 are used):

```
qemu-system-x86_64 -machine q35 -drive format=raw,file=smolos-server-v5.7.img,if=none,id=d0 \
    -device ide-hd,drive=d0,bus=ide.0 -m 1024 -smp 4 -vga std \
    -nic user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:5000-:5000,hostfwd=tcp:127.0.0.1:5001-:5001
```

(On `q35`, `bus=ide.0` is the first port of its AHCI adapter; on `pc`,
`-device ahci,id=ahci -device ide-hd,drive=d0,bus=ahci.0` is a SATA disk
and `if=ide` an IDE one.) VM Station was tested with QEMU's `-cpu EPYC`
(AMD-V emulated) and under Bochs 2.7 (Intel VT-x, `tools/bochs_drive.py`).

Not verified on a real Proxmox host for this release: the devices are the
ones Proxmox gives the VM with the settings above, but nobody has clicked
through Proxmox's own screens yet.

## Known to NOT work

- Real hardware; OVMF / UEFI.
- Disks on SCSI or VirtIO Block (IDE and SATA only); disks bigger than
  2 TiB (the partition table is MBR); 4K-sector disks.
- NIC models other than virtio-net.
- Phones and tablets for the web admin (desktop browsers; tested with
  Chromium).
