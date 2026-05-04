                       SmolOS — read me first
                       ======================

Welcome to SmolOS, a small 64-bit hobby operating system. This release
ships two artefacts side by side; pick the one that fits how you want
to try the system.


smolos.iso  -- Bootable demo CD.
   - Boot it from a CD/DVD device or as a virtual ISO in QEMU /
     VirtualBox.
   - The CD is read-only by definition, so SmolOS comes up on its
     in-memory ramfs. ALL FILE STATE IS LOST AT POWER OFF.
   - Use this when you want a hands-off look at the system without
     committing a writable disk image to disk.

smolos.img  -- Writable raw disk image.
   - Boot it as an IDE disk in QEMU / VirtualBox.
   - The SmolFS partition has been pre-formatted on the host (see
     tools/mkfs.smolfs) and seeded with a starter file set
     (README.TXT, VERSION.TXT, welcome.txt, motd, license,
     notes.txt). FILES YOU CREATE OR EDIT SURVIVE REBOOTS as long
     as you keep the same .img file.

The boot banner and Explorer status bar both label which storage path
the running kernel actually picked: "SmolFS on IDE disk" vs "ramfs
(volatile, no disk)".


Documentation in this directory
-------------------------------
  README.TXT     this file
  VERSION.TXT    version number + build date
  BOOT.TXT       QEMU + VirtualBox commands for both .iso and .img
  CHANGELOG.TXT  what changed in each release
  LICENSE.TXT    MIT license

Source: see the GitHub repo. SmolOS is intentionally tiny; the kernel
is a few thousand lines of C and a couple of hundred of NASM.
