# SmolOS v5.5 — Proxmox VM spec

**This release targets Proxmox (and plain QEMU/KVM) only.** Real
hardware is not supported — the bootloader assumes an IDE disk (512-byte
sectors) or an El Torito CD, and the network stack is wired to the QEMU
`virtio-net-pci` device.

| File                  | Role                                                                                       |
| --------------------- | ------------------------------------------------------------------------------------------ |
| `smolos-xp-v5.5.iso`  | Installer CD. Boot it with an empty IDE disk attached; Setup installs SmolOS on the disk and reboots. ESC at the first screen runs SmolOS from the CD without installing (ramfs). |
| `smolos-xp-v5.5.img`  | Pre-installed raw disk.                                                                    |
| `smolos-xp-v5.5.sup`  | Update file: `update apply` in a Terminal, on a system that already has the `update` command (v5.5 or later). |

The Server Edition (set up and run from a web browser) is in
`versions/server-v5.5/`.

## Full VM spec (copy-paste)

| Field          | Value                                                   |
| -------------- | ------------------------------------------------------- |
| BIOS           | SeaBIOS (NOT OVMF / UEFI — SmolOS will not boot)        |
| Machine        | `pc` (i440fx) only. **Not `q35`**: its disks sit on an AHCI controller SmolOS cannot drive, so it finds no disk and C: becomes a RAM disk (everything is lost at power off; checked for v5.5). |
| CPU            | 1 socket × 1 core, type `kvm64` (or `host` if KVM)      |
| RAM            | 1024 MiB minimum.                                       |
| Boot order     | To install: CD first, empty ide0 disk attached. Afterwards IDE disk first (leaving the CD in is fine: Setup starts the installed system after 10 s). |
| Hard disk      | **IDE** bus, ide0 — at least **10 MiB** for Setup (32 MiB recommended); the shipped `.img` is 16 MiB. Not SCSI, VirtIO Block or SATA (Proxmox's default for new VMs is SCSI: change it to IDE). |
| Network device | virtio (`virtio-net-pci`). Bridged to vmbr0 if you want internet from the Network app. Optional — no NIC just means "no NIC" in the tray/Network app. |
| Display        | std (default). 1024x768x32 is picked by stage2; 800x600 and 24 bpp are fallbacks; VGA text is the last resort. |
| Keyboard       | en-us (PS/2 emulated)                                    |
| Mouse          | PS/2 (no USB tablet — the OS only knows PS/2 mouse)     |

## As a virtual machine (new in v5.5)

| Field            | Value                                                   |
| ---------------- | ------------------------------------------------------- |
| QEMU Guest Agent | optional: Options > QEMU Guest Agent > Enabled. Proxmox then shows the IP, shuts down through the agent and freezes C: around backups. `services qga off` in a Terminal switches the agent off. |
| Shutdown         | Proxmox's Shutdown presses the ACPI power button: SmolOS stops its services and programs, puts C: away and turns off. |
| Bigger disk      | `qm resize <vmid> ide0 <size>` (up to 128 GiB), then `disk grow` in a Terminal as an Administrator and restart: C: grows over the disk (up to 256 MiB of files on C:; take a snapshot first). |
| Updates          | copy a `.sup` file to `C:\system\update.sup` (or anywhere) and run `update check`, then `update apply` in a Terminal as an Administrator; restart (take a snapshot first: the boot area is rewritten in place). |

After an install from the CD, the first start asks for the computer
name and the first account on the VM's screen; the power button and the
guest agent start once those questions are answered.

```
qm set <vmid> --agent enabled=1        # the guest agent (adds the virtio-serial port)
```

## v5.4 notes (still true)

- **Accounts:** Control Panel > User Accounts makes more accounts
  (Administrator or Standard user); each has `C:\Users\<name>`. The
  Welcome screen lists them; Start > Log Off switches user. The
  pre-installed `.img` has no account yet: it runs as the Administrator
  "user" without a password until you make one.
- **File transfer over SSH:** with Control Panel > Remote Shell on,
  `sftp user@<address>` starts in the account's own folder;
  `scp file user@<address>:/Users/<user>/Documents/` works over TCP 22.
  `/` is `C:\`; what an account may reach is what it may reach on the
  desktop. SSH keys: `C:\Users\<user>\.ssh\authorized_keys`.
- **File sharing:** each account logs on with its own sharing password
  (User Accounts > Sharing password).
- **Web Browser:** Start > Web Browser. It needs the virtio NIC and a
  DHCP server with DNS (Proxmox bridge: your router). Secure sites use
  TLS 1.2 and are checked against Mozilla's root list; the RTC must be
  right (Proxmox sets it from the host) or every certificate looks
  expired / not yet valid.
- **Secure web hosting:** Control Panel > Web Hosting > "Also serve it
  securely" answers on TCP 443 (allow it in the Proxmox firewall if
  that is enabled). Browsers warn once about the self-made certificate:
  compare its SHA-256 fingerprint with the one on the page.

- **Installing:** attach the ISO and an empty IDE disk, boot from the
  CD. Setup (blue text screens): ENTER → A (licence) → ENTER (or F if
  the disk already has files) → progress → "restart in 15 s". Remove
  the CD or leave it; either way the installed system starts. First
  start: computer name, your name, password (twice), Enter.
- **What you see at boot afterwards:** black splash with "SmolOS
  Desktop Edition" and sliding blue blocks → blue "Welcome" screen
  showing the account you created (type its password; a wrong one is
  rejected) → the desktop with the hills wallpaper and the tour
  wizard. The pre-installed `.img` has no account: press Enter (make
  accounts in Control Panel > User Accounts; SSH needs a password).
- **Network services (v5.1):** with the VM on a bridge (`vmbr0`), the
  services answer on the LAN on their normal ports once switched on:
  web 80, SMB 445 (`\\SMOLOS-PC\C` or `\\<ip>\C`), SSH 22. SmolOS
  gets its address by DHCP; Control Panel > Network shows it. Nothing
  listens until you tick the box on the service's Control Panel page.
  The Proxmox firewall, if enabled for the VM, must allow those ports.
- **Repair:** boot the CD again, press a key during the countdown,
  then R. Setup rewrites the boot code, kernel and app pack and keeps
  FAT32.
- **Programs are processes (since v4.0):** Task Manager lists windows; End
  Task on a program's window ends the process. A program that stops
  responding is ended by clicking its X a second time after 2 s.
  `All Programs → Crash Test` shows the isolation.
- **Start menu:** click the green **start** button. Left column =
  pinned programs (32 px icons); right column = My Documents, Recent
  Documents ▸, My Computer, Network, Control Panel, Games ▸, Help and
  Support, Search, Run…; footer = Log Off / Turn Off Computer.
  All Programs ▸ at the bottom-left lists every app. Hovering a row
  with ▸ opens its submenu; Esc or a click outside closes the menu.
- **Turn Off Computer** opens a small dialog with Turn Off / Restart /
  Cancel. Turn Off uses the
  QEMU/Bochs ACPI port; Restart pulses the 8042 reset line.
- **Taskbar:** clicking the active window's button minimizes it
  (XP behaviour); clicking a minimized one restores it. The tray
  shows a 12-hour clock from the CMOS RTC (QEMU: pass `-rtc
  base=localtime` if you want your wall-clock time).
- **Serial console** (`-serial stdio`) still carries the full boot
  log, `[kwd] kernel alive` heartbeats every 30 s, a `[kwd] WARN:
  desktop (wm task) has not iterated…` line if an app handler ever
  wedges the desktop, and the `[sshd]` / `[smbd]` / `[auth]` lines of
  the network servers (their logs are also in `C:\system\ssh\sshd.log`
  and `C:\system\smb\smbd.log`).

## Installing on Proxmox from the ISO

```
# upload smolos-xp-v5.5.iso to a Proxmox ISO storage, then:
qm create <vmid> --name smolos --memory 1024 --cpu kvm64 --bios seabios --machine pc \
    --ide0 <storage-pool>:1 --ide2 <iso-storage>:iso/smolos-xp-v5.5.iso,media=cdrom \
    --net0 virtio,bridge=vmbr0 --vga std --boot order=ide2;ide0
qm start <vmid>      # Setup runs in the console; after the reboot:
qm set <vmid> --boot order=ide0
```

## Importing the pre-installed raw image instead

```
qm importdisk <vmid> smolos-xp-v5.5.img <storage-pool>
qm set <vmid> --ide0 <storage-pool>:vm-<vmid>-disk-0
qm set <vmid> --boot order=ide0
```

## Known to work

- QEMU 8.2 (TCG, no KVM) with:
  ```
  qemu-system-x86_64 \
      -drive format=raw,file=smolos-xp-v5.5.img,if=ide \
      -m 1024 -vga std \
      -nic user,model=virtio-net-pci \
      -serial stdio -rtc base=localtime
  ```
  and the installer path:
  ```
  qemu-img create -f raw disk.img 32M
  qemu-system-x86_64 -cdrom smolos-xp-v5.5.iso -drive format=raw,file=disk.img,if=ide \
      -m 1024 -vga std -boot d -nic user,model=virtio-net-pci -serial stdio
  ```
  To reach the network services from the host under user networking,
  forward their ports (this is how the release tests ran):
  ```
  -nic user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:18080-:80,hostfwd=tcp:127.0.0.1:10443-:443,hostfwd=tcp:127.0.0.1:10445-:445,hostfwd=tcp:127.0.0.1:10022-:22
  ```
  then `curl http://127.0.0.1:18080/`, `curl -k https://127.0.0.1:10443/`,
  `smbclient //127.0.0.1/C -p 10445 -U <user>`, `ssh -p 10022 <user>@127.0.0.1`.
  Inside SmolOS, the host is 10.0.2.2 for the Web Browser (the release's
  browser tests loaded `tools/browser_testsite.py` from there).
  These are exactly the configurations the release was verified on
  (headless, driven over QMP; screenshots and the host-side
  transcripts in `screenshots/`).
- Proxmox VE 8.x with SeaBIOS, kvm64 CPU, virtio-net, IDE disk
  (same envelope as every release since v1.1; not re-tested on a Proxmox host for v5.5: the guest agent, the power button and the bigger disk were tested under QEMU with the devices Proxmox uses).

## Known to NOT work

- **Real hardware.** Not a supported target.
- OVMF / UEFI — the bootloader is BIOS-only.
- USB-only mouse/keyboard without legacy PS/2 emulation.
- 256 MiB RAM (kheap will fail to grow; the wallpaper cache alone is 3 MiB).
- NIC models other than virtio-net.
