# SmolOS v5.5 — Desktop Edition

v5.5 is mostly the release of the **Server Edition**, a new line built
from the same source tree (`versions/server-v5.5/`: a SmolOS for a
virtual machine that you set up and run from a web browser, like a
Synology with DSM). This folder is the **Desktop Edition** from that
tree: the classic-XP-style desktop of v5.4, plus what the server work
added to the shared code.

**Fixes to code that shipped before:**

- Text that did not fit its buffer could freeze a shell for minutes
  (since v1.2): a long unknown command in the Terminal or over SSH
  stopped every shell.
- A restarted network service could lose its port for good (a dead
  program's task slot was reused before it was cleaned up).
- The free space of C: is remembered across clean restarts instead of
  being counted at every start (on a 128 GiB C: a start is about a
  minute shorter).
- Setup never saw an installed system: with the CD left in, the
  installed SmolOS did not start by itself, Repair found nothing to
  repair, and a new installation over a C: with files did not ask for
  F first.

**Security check of the new code** (the owner asked; details in
`changes.md`): forged kernel log lines, a guest-agent freeze that could
leave C: frozen, mDNS answering other networks and giving up its name
to one forged packet, the time client taking any packet as the time,
and one big `copy` holding up every shell are fixed.

**New on the desktop too (shared with the Server Edition):**

- Proxmox's **Shutdown** (the ACPI power button) shuts SmolOS down
  cleanly, and the **QEMU guest agent** answers: Proxmox shows the
  address, shuts down through the agent and freezes C: around backups.
  `services qga off` switches the agent off.
- **Update files**: `smolos-xp-v5.5.sup` is installed with
  `update apply` in a Terminal (Administrators; `update check` first).
- **A bigger disk**: after the virtual disk was made bigger,
  `disk grow` in a Terminal (Administrators) grows C: over it at the
  next restart.
- Terminal commands: `net` (DHCP or a fixed address, fallback address,
  mDNS), `hostname`, `timezone`, `date set`, `log` (the kernel log
  kept in memory), `services restart`, `shutdown`, `restart`,
  `update`, `disk`.

As before, every network server is OFF until you switch it on.

## Files in this folder

| File                     | What                                                   |
| ------------------------ | ------------------------------------------------------ |
| `smolos-xp-v5.5.iso`     | installer CD                                           |
| `smolos-xp-v5.5.img`     | 16 MiB raw disk, pre-installed (no account yet)        |
| `smolos-xp-v5.5.sup`     | update file (`update apply` in a Terminal)             |
| `src/`, `user/`, `lib/`, `include/`, `scripts/`, `tools/`, `iso_root/`, `assets/`, `docs/`, `Makefile` | frozen source snapshot |
| `BUILD.md`               | how to rebuild exactly these binaries                  |
| `proxmox.md`             | the VM in Proxmox, QEMU command lines                  |
| `specs.md`               | minimum / recommended VM specs                         |
| `changes.md`             | everything that changed vs v5.4, and what was tested   |
| `screenshots/`           | from the release test run: the desktop, the Welcome screen, Setup, the CD left in (the installed system starts), Repair of a v5.4 disk, the F guard before formatting |
