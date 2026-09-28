# SmolOS Server v5.7

The third release on the **`server-vX.Y`** line. The owner asked for a
server that starts from SATA, takes more disks, keeps a write cache in
memory, uses exFAT, has room for new features and runs its virtual
machines on Intel processors too, with the bugs fixed. Everything else
works as in server-v5.6: set it up and run it from a web browser (the
DSM-like web admin), up to 8 cores, network services off until an
Administrator switches them on, the ACPI power button, the QEMU guest
agent, the serial console, update files.

What is new (details in `changes.md`):

- **SATA.** The server starts from, and installs to, a SATA disk as well
  as an IDE one (Proxmox's SATA bus, and the q35 machine). Disks of up
  to 2 TiB work, on IDE too.
- **More disks.** Each disk added to the VM can hold a volume, which
  appears as `C:\Volumes\<name>`. Storage Manager creates, ejects,
  mounts, renames, checks and erases them.
- **exFAT.** New volumes, and C: on new servers, use exFAT (files over
  4 GiB; Windows, macOS and Linux read it). Convert C: to exFAT changes
  the C: of a server that is already set up, at the next restart.
- **A write cache in memory.** Writes to exFAT volumes wait for at most 5
  seconds and go to the disk together, in order; a volume cut off by a
  power failure is checked and repaired at the next start.
- **VM Station and Container Manager** (first in a release): Linux VMs on
  cores kept free for them, and Docker containers in an Alpine Linux VM,
  on **AMD-V or Intel VT-x**. VT-x was tested in the Bochs emulator; no
  real Intel processor has run it yet.
- **Room for new features**: the programs are stored compressed (866 KiB
  of the 2 MiB program area free).
- **Faster uploads** (under emulation 0.86 MB/s instead of 0.2 at one
  core, 2.1 MB/s at four) and the bugs from the code review fixed.

## Files in this folder

| File                        | What                                                   |
| --------------------------- | ------------------------------------------------------ |
| `smolos-server-v5.7.img`    | 16 MiB raw disk, pre-installed, not set up yet (import it, make the disk bigger, start: C: grows and becomes exFAT) |
| `smolos-server-v5.7.iso`    | installer CD (Setup; C: as exFAT)                      |
| `smolos-server-v5.7.sup`    | update file for Control Panel > Update & Restore (a server-v5.6 updates to this; its C: stays FAT32 until Convert C: to exFAT) |
| `src/`, `user/`, `lib/`, `include/`, `scripts/`, `tools/`, `iso_root/`, `assets/`, `docs/`, `Makefile`, `STABILITY.md` | frozen source snapshot |
| `BUILD.md`                  | how to rebuild exactly these binaries                  |
| `proxmox.md`                | the VM in Proxmox (SATA or IDE, more disks, nested virtualization for VM Station on Intel and AMD), QEMU command lines |
| `specs.md`                  | minimum / recommended VM specs                         |
| `changes.md`                | what changed, what was tested and measured, what does not work yet |
| `screenshots/`              | Storage Manager with more disks (`storage-*`), and the web admin from the release test run (`ui-*`) |

## Try it

```
qemu-system-x86_64 -machine q35 -drive format=raw,file=smolos-server-v5.7.img,if=none,id=d0 \
    -device ide-hd,drive=d0,bus=ide.0 -m 1024 -smp 4 \
    -nic user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:5000-:5000,hostfwd=tcp:127.0.0.1:5001-:5001
```

(`ide.0` is the first port of q35's SATA adapter.) Then open
`http://127.0.0.1:5000` in a browser. On Proxmox: see `proxmox.md`
(import the image as a SATA or IDE disk, make it bigger, VirtIO network
card, up to 8 cores).
