                       SmolOS — read me first
                       ======================

Welcome to SmolOS, a small 64-bit hobby operating system. This release
ships two artefacts side by side; pick the one that fits how you want
to try the system.


smolos.iso  -- Installer CD.
   - Boot it from a CD/DVD device or as a virtual ISO in QEMU /
     VirtualBox with an empty IDE hard disk attached.
   - SmolOS Setup runs: it partitions the disk, writes the boot code
     and kernel, formats the FAT32 file system, copies these
     documents and reboots. The first start of the installed system
     asks for a computer name, your name and a password.
   - Press ESC at the first Setup screen to run SmolOS from the CD
     without installing (in-memory ramfs; nothing is kept).
   - If the disk already has SmolOS, Setup offers Repair (rewrite the
     boot code and kernel, keep your files) or a fresh install.

smolos.img  -- Writable raw disk image (pre-installed system).
   - Boot it as an IDE disk in QEMU / VirtualBox.
   - The FAT32 partition has been pre-formatted on the host (see
     tools/mkfs_fat32.py) and seeded with a starter file set
     (Docs\README.TXT, VERSION.TXT, welcome.txt, motd.txt,
     Documents\notes.txt, the C:\www web folder). FILES YOU CREATE
     OR EDIT SURVIVE REBOOTS as long as you keep the same .img file.
     It is exactly what Setup produces on a fresh disk, minus the
     account you would choose.

The boot banner and Explorer status bar both label which storage path
the running kernel actually picked: "FAT32 on the IDE disk" vs "ramfs
(volatile, no disk)".


Network services (all OFF until you switch them on)
---------------------------------------------------
  Control Panel > Web Hosting    serves C:\www (read C:\www\README.txt)
  Control Panel > File Sharing   \\SMOLOS-PC\C for Windows/macOS/Linux
                                 (needs a sharing password; C:\system
                                 is never shared)
  Control Panel > Remote Shell   ssh user@<address> for the Terminal's
                                 commands (needs the account password)
  Control Panel > Services       every switch in one place; the ping
                                 reply is on so LAN scans see the PC


Documentation in this directory
-------------------------------
  README.TXT     this file
  (the desktop programs live in the app pack on the disk, not here)
  VERSION.TXT    version number + build date
  BOOT.TXT       QEMU + VirtualBox commands for both .iso and .img
  CHANGELOG.TXT  what changed in each release
  LICENSE.TXT    MIT license

Source: see the GitHub repo. SmolOS is intentionally tiny; the kernel
is a few thousand lines of C and a couple of hundred of NASM.
