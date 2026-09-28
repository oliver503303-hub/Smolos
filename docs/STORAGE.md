# Disks, volumes and the disk cache (SmolOS Server v5.7)

This page is about where the server keeps its files: the disks it can use,
volume C:, more volumes on other disks, the exFAT file system and the
memory cache in front of the disks.

## Disks the server can use

- **IDE and SATA disks.** In Proxmox a disk can be on the IDE bus or the
  SATA bus, on the `i440fx` (pc) machine or the `q35` machine. SCSI and
  VirtIO Block disks are not seen.
- **The system disk** is the one the server started from. It holds
  SmolOS itself and volume C:.
- **Every other disk** can hold one more volume (see below). Up to 7 more
  volumes can be mounted at once.
- Disks of up to 2 TiB work. The server uses 48-bit disk addresses, so a
  disk bigger than 128 GiB works on IDE too.

Setup (the installer CD) asks which disk to use when there is more than
one. The other disks are not touched.

## Volume C:

C: is the first partition of the system disk. It holds the system and all
files: accounts, web site, virtual machines, logs.

- **exFAT or FAT32.** New servers use exFAT. Setup formats C: as exFAT,
  and a server made from the disk image turns C: into exFAT at its first
  start, while it grows C: over the disk (import the image, make the disk
  bigger, then start it; on the 16 MiB image as it is, C: stays FAT32).
  exFAT holds files bigger than 4 GiB (VM Station's disks can be big),
  and Windows, macOS and Linux can read it.
- **Convert C: to exFAT** (Storage Manager, or `disk convert` in the
  Terminal) turns a FAT32 C: of a server that is already set up into
  exFAT at the next restart. Every file is copied to the end of the disk
  and checked, C: is formatted as exFAT over the whole disk, and the
  files are copied back and compared. A power cut in the middle does no
  harm: the next start finishes the job from the copy. The disk needs at
  least 64 MiB free after C: for the copy (make the virtual disk a
  little bigger first), and C: may hold at most 256 MiB of files.
- **Expand C:** (Storage Manager, or `disk grow`) makes C: use a disk
  that was made bigger in the hypervisor, the same way.
- Take a snapshot of the virtual machine before converting or expanding.

## More volumes (C:\Volumes)

Add a disk to the virtual machine (Proxmox: Hardware > Add > Hard Disk,
bus SATA or IDE) and start the server. Then, in Storage Manager:

- **Create volume...** on an empty disk: the disk gets one partition over
  all of it, formatted exFAT (or FAT32 when asked). Everything on that
  disk is erased.
- A disk that already holds a FAT32 or exFAT volume (made by another
  computer, or earlier by this server) is **mounted by itself** at start.
  Its volume can be on the whole disk or in its first partition of that
  kind.
- Each volume appears as the folder `C:\Volumes\<name>`. The name is the
  volume's label (FAT32 keeps labels in capitals).
- **Eject** takes a volume away until it is mounted again or the server
  restarts; its files stay on the disk and the disk can then be removed
  from the virtual machine. Files that are open on it must be closed first.
- **Mount** brings back an ejected volume.
- **Rename** (exFAT volumes) changes the label and the folder's name.
- **Check** (exFAT volumes, and C: when it is exFAT) looks the volume over
  and can repair it. A volume that was not put away cleanly (a power cut,
  a crash) is checked and repaired by itself at the next start.
- **Erase...** clears the partition table and the start of a disk whose
  volume is ejected.

Who may do what: everyone can see `C:\Volumes` and read the volumes;
only Administrators can write to them and use Storage Manager. The
folders `C:\Volumes` and `C:\Volumes\<name>` themselves cannot be
deleted or renamed. Moving a file from one volume to another is a copy
followed by a delete (File Station and the Terminal do that for you).

The Terminal has the same actions: `volume list`, `volume create DISK
NAME [exfat|fat32]`, `volume eject NAME`, `volume mount DISK`, `volume
rename NAME NEW`, `volume check NAME|C: [repair]`, `volume erase DISK`,
and `df` shows how full each volume is.

## The memory cache

- **The disk cache** keeps parts of files that were read in memory, so
  reading them again is quick. It only uses memory nobody else needs and
  gives it back when programs need it.
- **The write cache** (exFAT volumes): writes wait in memory for at most
  5 seconds, then go to the disk together, in order: first the files'
  data, then the file system's own records. Everything waiting is written
  before a shutdown, a restart, a backup (the guest agent's freeze), an
  eject, and before a VM's disk or the swap file is used.
- A power cut can lose the last few seconds of writes, never the volume:
  the next start finds the volume was not put away cleanly, checks it and
  repairs it. A file being written at that moment may be shorter than it
  was meant to be; it never holds another file's data.
- Turn the write cache off in Storage Manager (or `cache write off`) to
  write everything at once. That is slower. FAT32 volumes are always
  written at once.
- `C:\system\memory.cfg` keeps the settings: `cache=on|off|N` (MiB) and
  `wcache=on|off`.

## How it is tested

- `tools/test_sata.py`: the server starts from IDE, SATA and q35 disks,
  and grows C: over 300 GiB disks.
- `tools/test_volumes.py`: three more disks (an empty one, a FAT32 volume
  in a partition, one on the whole disk, and an exFAT volume made by
  exfatprogs), a volume made on the empty disk, files copied and moved,
  a Standard user's rights, eject, mount, restart; the disks are checked
  on the host with `fsck.exfat` and `tools/exfat.py` afterwards.
- `tools/test_wcache.py`: the write cache (speed on and off, the flush
  after 5 seconds, a power cut while writing).
- `tools/test_grow.py`: growing and converting C:, with power cuts.
- `tools/test_exfat.c`: the exFAT driver on the host, under the address
  and undefined-behaviour sanitizers: random operations checked against a
  model, a 64 GiB volume, power cuts at random points, damaged volumes,
  and volumes checked with exfatprogs' `fsck.exfat`.
