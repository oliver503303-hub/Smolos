# SmolOS Server v5.5

The first release on the **`server-vX.Y`** line: a SmolOS for a virtual
machine that you set up and run from a web browser, the way a new
Synology is set up with DSM. Built from the same source tree as the
Desktop Edition v5.5 (`versions/v5.5/`) with `SERVER=1`; the version
number follows the tree's (`include/smolos/version.h`), so the server
says "SmolOS Server 5.5" and its update files are `5.5`.

Start the VM, open the address its screen shows (or
`http://smolos.local:5000`), and the first visitor creates the
Administrator in a DSM-like wizard. After that the web admin answers on
HTTPS (port 5001) only, for Administrators: a desktop in the browser
with Control Panel (accounts, file sharing, SSH and the serial console,
the network, security, the sign-in page, time, the screen and power,
the guest agent, updates and a copy of the settings, the web site, Info
Center), File Station, Terminal, Resource Monitor, Log Center, Package
Center, Storage Manager and Help.

As a VM it does what Proxmox expects: the ACPI power button shuts it
down cleanly; with the QEMU guest agent Proxmox shows its address, shuts
it down through the agent and freezes C: around backups; Administrators
can sign in on the serial console; without a DHCP server it takes
192.168.1.250 after a minute and says so on its screen; and a disk made
bigger in Proxmox becomes a bigger C: (by itself on a new server, or
with Storage Manager > Expand C:). Updates come as a file uploaded in
Control Panel > Update & Restore.

Every network service except the web admin is OFF until an
Administrator switches it on; the server answers ping.

Before release the new code had a security check (the owner asked):
what it found and fixed is in `changes.md` ("Security check before
release"): forged log lines, a guest-agent freeze that could leave C:
frozen, mDNS name take-over, a time client that took any packet, one
big copy holding up every shell, and the sign-in cookie.

## Files in this folder

| File                        | What                                                   |
| --------------------------- | ------------------------------------------------------ |
| `smolos-server-v5.5.img`    | 16 MiB raw disk, pre-installed, not set up yet (import it, make the disk bigger, start) |
| `smolos-server-v5.5.iso`    | installer CD (Setup, as for the desktop)               |
| `smolos-server-v5.5.sup`    | update file for Control Panel > Update & Restore       |
| `src/`, `user/`, `lib/`, `include/`, `scripts/`, `tools/`, `iso_root/`, `assets/`, `docs/`, `Makefile` | frozen source snapshot (the same tree as `versions/v5.5/`) |
| `BUILD.md`                  | how to rebuild exactly these binaries                  |
| `proxmox.md`                | the VM in Proxmox, QEMU command lines                  |
| `specs.md`                  | minimum / recommended VM specs                         |
| `changes.md`                | what it does, what was tested, what does not work yet  |
| `screenshots/`              | from the release test run: the VM screen before and after setup (`00-`, `99-`), the web admin in Chromium from the first visit to sign-out (`ui-01` … `ui-32`: every Control Panel page), Expand C: (`storage-`), the fallback address on a LAN without DHCP (`lan-`), Setup from the CD (`cd-`), a VM without an IDE disk (`nodisk-`) |

## Try it

```
qemu-system-x86_64 -drive format=raw,file=smolos-server-v5.5.img,if=ide -m 1024 \
    -nic user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:5000-:5000,hostfwd=tcp:127.0.0.1:5001-:5001
```

then open `http://127.0.0.1:5000` in a browser. On Proxmox: see
`proxmox.md` (import the image as an IDE disk, VirtIO network card).
