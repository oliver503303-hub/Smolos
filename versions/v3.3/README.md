# SmolOS v3.3 — Desktop Edition (classic-XP-style)

Fourth release on the **XP-style desktop line** (`v3.MINOR`), following
v3.2. Same desktop, same apps, same kernel heap; **the CD is now an
installer**, in the spirit of the classic blue text-mode Setup, and it
does the real work.

Headlines (full list in `changes.md`):

- **`smolos-xp-v3.3.iso` boots and runs Setup.** Setup finds the first
  IDE disk, writes the master boot record and partition table, copies
  stage2 and the kernel (CRC-verified copy from memory, every sector
  read back and compared), formats SmolFS, copies the starter
  documents and reboots. Repair mode rewrites the boot code and kernel
  and keeps your files. ESC runs SmolOS from the CD without installing.
- **First start after Setup** asks for a computer name, your name and a
  password; the Welcome screen checks the password from then on.
- **El Torito CD boot works** (it never did on QEMU/SeaBIOS before):
  stage1 carries the boot info table and both stages compute sectors
  from the device's sector size. The disk layout is 2048-byte aligned
  (stage2 at byte 2048, kernel at byte 34816); SmolFS is unchanged.
- **The bootloaders keep no run-time state in their own bytes**, so what
  Setup installs is byte-identical to `build/boot.bin`,
  `build/stage2.bin` and `build/kernel.bin`.
- `make run-cd` / `make run-installed` and three harness scripts
  (`tools/qemu_install.txt`, `qemu_firstboot.txt`, `qemu_login.txt`)
  test the whole path headlessly.

## Files in this folder

| File                    | What                                                   |
| ----------------------- | ------------------------------------------------------ |
| `smolos-xp-v3.3.iso`    | **Installer CD** (El Torito, ~0.8 MiB): boot with an empty IDE disk attached |
| `smolos-xp-v3.3.img`    | 16 MiB raw disk image with SmolOS pre-installed (what Setup produces, minus your account) |
| `src/`, `include/`, `scripts/`, `tools/`, `iso_root/`, `assets/`, `Makefile` | frozen source snapshot |
| `BUILD.md`              | how to rebuild exactly these binaries                  |
| `proxmox.md`            | full VM spec + QEMU command lines (install and run)    |
| `specs.md`              | minimum / recommended VM specs                         |
| `changes.md`            | everything that changed vs v3.2                        |
| `screenshots/`          | QEMU captures: Setup screens, first-boot account, login, desktop |
