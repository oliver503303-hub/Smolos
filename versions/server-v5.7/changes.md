# SmolOS Server v5.7 — changes

The owner asked (2026-09-25): "make it bootable with sata, and be able to
add different drives, also make ram cache and make it exfat, make room
for new features my proxmox has a intel cpu but my pc has ryzen which i
can run it on, make it able to run intel pls, Also fix the bugs". Asked
how, the owner chose: on the Ryzen PC SmolOS runs in a VM (AMD-V, nested),
and exFAT everywhere: on added disks, for C: on new servers, and a button
that converts the C: of a server that is already set up.

This release also carries what came after server-v5.6: **VM Station** and
**Container Manager** (Linux VMs and Docker containers on the server),
the fixes from their code review, and the app pack stored compressed.
Only the Server Edition changed: the Desktop Edition stays at v5.5 and
Pi-hole at pihole-v2.0 (both still build, with no new warnings).

## SATA and more disks

- **SATA** (`srv_ahci.c`): SATA disks and CD drives on AHCI adapters:
  Proxmox's SATA bus on the `pc` machine, and every disk and CD of the
  `q35` machine. The server starts from a SATA disk and Setup installs to
  one (with several disks it asks which).
- **A block layer** (`srv_bdev.c`): every disk and CD drive the drivers
  find, on any bus; the system disk is the one the BIOS started from (its
  sector 0 matches what the BIOS loaded). The disk cache keys its blocks
  by disk.
- **48-bit disk addresses** on IDE and SATA: disks bigger than 128 GiB
  work, up to 2 TiB (the MBR partition table's limit).
- **Volumes** (`srv_vol.c`): every other disk with a FAT32 or exFAT
  volume (on the whole disk or in its first partition of that kind) is
  mounted at `C:\Volumes\<label>`; up to 7 besides C:. Storage Manager
  lists the disks and volumes and creates (exFAT or FAT32), ejects,
  mounts, renames (exFAT), checks and erases them; the Terminal has
  `volume ...` and `df`. Everyone may read the volumes, Administrators
  write to them; `C:\Volumes` and the volumes' folders themselves cannot
  be deleted or renamed. File Station, SMB and SFTP show each volume's
  own free space (a new system call, `SYS_VOL_SPACE`).

## exFAT

- **The driver** (`srv_exfat.c`, from Microsoft's 2019 specification):
  files and folders, names in any language (UTF-16, compared through the
  volume's up-case table), files far bigger than 4 GiB, contiguous files
  without FAT chains, UTC times, the allocation bitmap in memory, and a
  check that repairs (`volume check NAME [repair]`). Only 512-byte
  sectors.
- **Safe against a power cut**: the first change after a mount marks the
  volume dirty before anything else is written; writes whose order
  matters wait for the disk in between; a freed cluster is used again
  only once everything written before it is on the disk. A volume that
  was not put away cleanly is checked and repaired at the next mount.
- **C: as exFAT**: Setup formats C: as exFAT; a server made from the
  disk image turns C: into exFAT at its first start, as it grows C: over
  the bigger disk. **Convert C: to exFAT** (Storage Manager, `disk
  convert`) does the same for a server that is already set up, at the
  next restart: the files are copied to the end of the disk and checked,
  C: is formatted, the files are copied back and compared; a power cut
  in the middle is finished at the next start. VM Station's disks may be
  up to 64 GiB on an exFAT C: (4095 MiB on FAT32).

## The write cache

- Writes to exFAT volumes wait in memory (`srv_bcache.c`, write-back) and
  go to the disk together, in order: the files' data first, then the file
  system's records, each followed by a flush of the disk. A flush task
  writes what waited 5 seconds (or once 16 MiB wait); a writer that finds
  32 MiB waiting writes them itself.
- Everything waiting is written before a shutdown or restart, a backup's
  freeze (the guest agent), an eject, and before a file's sectors are
  used directly (a VM's disk, the swap file).
- Storage Manager > Memory cache (or `cache write on|off`,
  `C:\system\memory.cfg` `wcache=`) turns it off. FAT32 volumes are always
  written through, as before.

## Room for new features

- The app pack's programs are stored **LZ4-compressed** (`tools/mkpak.py
  --lz4`, unpacked at boot by `srv_lz4.c`): 1 210 224 of the region's
  2 097 152 bytes, 866 KiB free (it had 27 KiB). The disk layout stays, so
  a server-v5.6 takes the new pack with a normal update file.
- `kernel.bin` is 545 915 bytes of stage2's 587 776.

## VM Station and Container Manager (first in a release)

- **VM Station** (`srv_vm.c`, `srv_vm_dev.c`): 64-bit Linux VMs, each on
  a core kept free for virtual machines, with a small PC (8259 pair, 8254,
  two serial ports, CMOS, kvmclock, virtio disks and network); disks are
  files in `C:\system\vms\NAME\`, read and written directly; a network
  card bridged to the server's; a console in the web admin. See
  `docs/VM_STATION.md`.
- **Intel VT-x** (`srv_vmx.c`, new in this release): the same VMs on Intel
  processors, with EPT (and VPID when there). `vm probe` says `hv=VT-x`
  or `hv=AMD-V`. Tested under the Bochs emulator (see below); no real
  Intel processor has run it yet.
- **Container Manager**: Docker in an Alpine Linux VM it downloads and
  checks by SHA-256, driven by an agent on the VM's second serial port.

## Bugs fixed

- Deleting a VM with a big disk froze the server for minutes (its FAT
  chain was freed an entry at a time, each a flushed write): chains are
  now freed in runs of FAT sectors (`fat32.c`, Server only).
- `fetch` could keep a failed or cut-short download as the file: the
  reply goes into `NAME.part` and becomes `NAME` only when all of it came.
  Container Manager's download could then not be put in place (a rename
  in `C:\system`, which the access rules refuse): renames inside a VM's
  own folder are allowed to Administrators now.
- A VM could be given the password records or a private key as its disk
  or initrd (its files were checked as SYSTEM): they are checked as the
  Administrator who asked.
- A guest could write past the table of its interrupt lines (the PCI
  interrupt-line register was writable).
- From the code review of VM Station and Container Manager: read-only
  disks, a random MAC for new VMs, settings with control characters,
  terminal escape codes from a guest's console, cut output lines, the
  log of who did what, Container Manager's checks of its files; in the
  web admin: menus that could not be reached, a VM made in two steps, the
  console, Container Manager's downloads and agent requests.
- A disk that forgot SET MULTIPLE when the CD drive was probed (the probe
  resets the IDE channel) refused to read (seen under Bochs): it is sent
  again.
- The disk cache's flush task was started before the scheduler.
- Uploads (File Station, SMB, SFTP) were held by an 8 KiB TCP receive
  window: it is 32 KiB (Server only). A 48 MiB upload through File
  Station at one core: 0.2 MB/s before, 0.86 MB/s now (2.1 MB/s at four
  cores).
- The Terminal (web admin, SSH, serial console) kept 11 words of a line
  and dropped the rest silently: `write FILE` with a long text lost its
  end. The Server build keeps 32 words and refuses a longer line.
- File Station showed C:'s free space in every volume's folders.

## Tests

- New QEMU suites in `tools/run_regression.sh`: `sata` (the server on
  IDE, SATA and q35 disks, with a second disk; 300 GiB disks on IDE and
  SATA; Setup from the CD onto SATA disks), `volumes` (three more disks:
  an empty one, FAT32 in a partition, FAT32 on the whole disk, and an
  exFAT volume made by exfatprogs; a volume created, files copied and
  moved, a Standard user's rights, eject, mount, restart; the disks
  checked on the host with `fsck.exfat` and `tools/exfat.py`), `wcache`
  (the write cache: held writes, the flush, a copy with it on and off, a
  power cut while writing, the repair, the host's `fsck.exfat`).
- `grow` converts C: to exFAT (and cuts the power while it does); `vm`
  installs from the CD onto an exFAT C:.
- Host: `tools/test_exfat.sh` (the driver under ASan and UBSan: random
  operations against a model, a 64 GiB volume, power cuts, damaged
  volumes, `fsck.exfat`; and volumes written by the driver, by
  `tools/exfat.py` and by `mkfs.exfat` read by the others).
- Bochs (Intel VT-x, which QEMU cannot emulate): `tools/bochs_drive.py`
  with `tools/bochs_vmtiny.txt` (VM Station's test guests; for Bochs's
  AMD-V `tools/bochs_vmtiny_amd.txt`) and `tools/bochs_alpine.py` (Alpine
  Linux in a VM). Bochs 2.7 gets some things wrong that QEMU and the
  processors get right: it never ends a guest spinning with interrupts
  off (both), and on AMD-V it refuses a CR0 value before the intercept
  and resets itself at a guest's triple fault. Those test guests run
  under QEMU only.

## Verified for this release

On the released build (the binaries in this folder), QEMU 8.2 without
KVM on a 4-core host, and Bochs 2.7:

| Test | Result |
| ---- | ------ |
| `SMP=4 tools/run_regression.sh` (every Server suite, each VM with 4 cores) | 16 of 16 suites pass (726 checks) |
| `SMP=1 tools/run_regression.sh` (one core: as v5.5) | 16 of 16 pass (726 checks) |
| `sata`: IDE, SATA and q35 boots, 300 GiB disks on IDE and SATA, Setup onto SATA disks | 34 checks pass (at 1 and 4 cores) |
| `volumes`: three more disks, a volume made, copies and moves, a Standard user, eject, mount, restart, the host's `fsck.exfat` | 44 pass |
| `wcache`: the write cache, a power cut, the repair, the host's `fsck.exfat` | 24 pass |
| `grow`: C: grown and converted to exFAT, power cuts | 57 pass |
| `vm`: guest agent, power button, serial console, an update, Setup from the CD (C: exFAT, `fsck.exfat` clean) | 92 pass |
| `srvupgrade`: server-v5.6's image updated to this build through its web admin | 23 pass |
| `server` (the web admin in Chromium, every page) and `srvweb` | 70 and 84 pass |
| `vmstation` (QEMU's AMD-V: 12 test guests, Alpine with a disk and the network, the web pages) | 53 pass |
| `containers` (Container Manager: Docker in its VM, a container answering, the web pages) | 38 pass |
| Bochs, Intel VT-x: `tools/bochs_vmtiny.txt` | all 12 checks pass |
| Bochs, AMD-V: `tools/bochs_vmtiny_amd.txt` | all 9 checks pass |
| Bochs, Intel VT-x and AMD-V: `tools/bochs_alpine.py` | both pass: Alpine's shell in about a minute, a typed line answered in 6 s |
| `tools/test_exfat.sh` (ASan + UBSan, `fsck.exfat`, three implementations) | 141 491 driver checks and 29 cross checks pass; `fsck.exfat` clean on 279 images |
| host tests: `test_access.c` (both builds), `test_lz4.c`, `test_update.c` on `smolos-server-v5.7.sup`, `fuzz_netproto.c` (both builds), `fuzz_fat32.c` (Server), `test_fat_free.c`, `test_fakedisk.c` | 4 000 931 ×2, 502 720, 7 545 checks; 300 000 frames ×2, 20 000 rounds; the same image both ways; 45: all pass |
| `tools/test_webadmin.sh` (ASan + UBSan, 30 000 fuzzed requests) | 150 checks pass |
| Desktop Edition (`make`) and Pi-hole Edition (`make PIHOLE=1`) | still build, with only their two old warnings |

Not tested: a real Proxmox host, KVM, a real Intel processor (VM Station
on VT-x ran under Bochs only).

## The numbers

QEMU 8.2 without KVM on a 4-core host (rough, for comparing builds):

| What | 1 core | 4 cores |
| ---- | -----: | ------: |
| upload of 48 MiB through File Station (HTTPS) into an exFAT volume, MB/s | 0.86 (0.2 before) | 2.11 |
| a 48 MiB copy on an exFAT volume, write cache on, s | 1.9 | 1.2 |
| the same copy, write cache off, s | 12.9 | 7.9 |
| a VM's disk (VM Station, QEMU's AMD-V): 16 MiB written, read | | 2 s, 3 s |
| Container Manager: Docker's first start in its VM | | 153 s |
