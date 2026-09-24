# SmolOS Server edition — plan

A SmolOS for a virtual machine that you set up from a web browser, the
way a new Synology is set up with DSM: create the VM, start it, open its
address, and everything else (accounts, network, services, files, power,
updates) happens in a DSM-like desktop in the browser. It is a server,
not a NAS: the web UI controls the whole machine.

This plan follows the owner's 20 answers (listed in `HANDOFF.md`). It
comes first (answer 20); the build follows it in stages, each one tested
and shown with screenshots.

## Status (v5.5)

Built and tested (each with QEMU suites, host ASan/UBSan tests and
screenshots; see `STABILITY.md`, "v5.5"):

| Stage | State |
| ----- | ----- |
| 1. Server flavour, VM-screen status page, fallback address, mDNS | done (suite `lan`: no DHCP → 192.168.1.250, mDNS name conflict → `-2`, a DHCP server appearing later) |
| 2. webadmind, setup wizard, sign-in, sessions | done |
| 3. Web desktop | done |
| 4. Control Panel pages | done (every setting of the machine has a page; see the table in section 2 for the few exceptions below) |
| 5.–6. Resource Monitor, Log Center, Info Center, File Station, Terminal, Package Center | done |
| 7. Update & Restore | done: update files (`build*/smolos-5.5-<flavour>.sup`), settings export/import |
| 8. VM support | done: ACPI power button, QEMU guest agent, serial console (suite `vm`) |
| 9. Storage | **partly**: C: grows over a disk that was made bigger (suite `grow`); extra disks are **not** used yet |

Where the result differs from the plan below:

- **The serial console** does not show the status page: it carries the
  kernel log as before, and Enter gives a sign-in prompt for
  Administrators (the log then stays off the port during the session).
  It can be switched off in Terminal & SSH.
- **Grow C:** FAT32 cannot grow in place (its tables and cluster size
  fit the old size), so C: is made again over the whole disk: every
  file is copied to the end of the disk first (SHA-256, read back), a
  power cut in the middle is finished at the next start. A new server
  does this by itself at its first start; a set-up one when an
  Administrator presses Expand C: (applied at the next restart). Up to
  256 MiB of files.
- **Extra virtual disks** (`C:\Volumes\<name>`) and the other three IDE
  positions are not done: the FAT32 driver serves one volume. Storage
  Manager says so.
- **Your own certificate** is put in `C:\system\webadmin` with File
  Station (Security explains how); there is no upload button.
- **The power button** always shuts down cleanly (no setting).

## 1. What you will see

1. **Create the VM** (Proxmox or plain QEMU) from `smolos-server-v5.x.img`
   (or install it from the ISO onto a bigger disk). Start it.
2. **The VM screen** shows a status page, not a desktop (answer 1):

       SmolOS Server 5.x                     [server name]
       Set me up in a web browser:   http://192.168.1.57:5000
                                     http://smolos.local:5000
       (after setup:                 https://192.168.1.57:5001)
       Network: DHCP, link up        Uptime 0:02

   The serial port shows the same, and after setup a text console (log
   on with an Administrator account) runs the Terminal's commands
   (answer 17).
3. **The address** comes from DHCP. Without DHCP after 60 seconds, the
   fallback address `192.168.1.250/24` is used (changeable later), and
   the name `<server name>.local` answers on the LAN through mDNS
   (answer 2).
4. **Setup wizard** at `http://<address>:5000` (plain HTTP, answer 4; no
   code, the first visitor sets it up, answer 3). Worded and ordered
   like DSM's (answer 6):
   1. *Welcome to SmolOS Server* — "Set up" button.
   2. *Create an administrator account* — server name, user name,
      password, confirm password (a strength bar, the same rules as the
      desktop's User Accounts).
   3. *Update options* — how updates are installed here (upload an
      update file in Control Panel > Update & Restore; answer 14).
   4. *Recommended packages* — SSH, file sharing and web hosting, each
      off unless ticked (the owner's rule: network services start off).
   5. *Your SmolOS Server is ready* — "Go" opens the sign-in page on
      HTTPS.
   After setup the HTTP port only redirects to HTTPS, and the wizard can
   never be shown again.
5. **Sign in** at `https://<address>:5001` (answer 5): a DSM-like sign-in
   page (big wallpaper, a centred card with the server name, user name,
   password, "Sign in"). Administrators only (answer 7). The certificate
   is made by the server itself the first time (the browser warns once);
   your own certificate can be uploaded.
6. **The web desktop** (answer 8, desktop browsers only, answer 16): a
   top bar (main-menu button, one button per open window, on the right
   notifications, the signed-in user with Sign out / Restart / Shut
   down, and a clock), a wallpaper with icons, windows that move,
   resize, minimise, maximise and close, a main menu with every app, and
   widgets on the right (System health, Resource monitor, Storage) —
   the look of DSM 7, drawn with our own CSS and icons (nothing copied
   from Synology).

## 2. The apps (every setting on the machine, answer 10)

| App | What it does |
| --- | --- |
| **Control Panel** | DSM-style grid of pages: |
| &nbsp; User & Group | Add / remove accounts, Administrator or Standard, passwords, sharing passwords, who may edit the web site |
| &nbsp; File Services | File sharing (SMB) on/off, share name, read-only |
| &nbsp; Terminal & SSH | Remote shell on/off, its port, key logins |
| &nbsp; Web Station | Web hosting on/off, HTTP/HTTPS ports, home page, 404 page, listings, request log, certificate |
| &nbsp; Network | Server name, DHCP or static address, gateway, DNS, fallback address, mDNS on/off, ping on/off |
| &nbsp; Login Portal | Admin UI ports (5000/5001), HTTP → HTTPS redirect, session timeout, sign-in attempts before a pause |
| &nbsp; Regional Options | Time zone, date and time, NTP server and sync |
| &nbsp; Hardware & Power | Restart, shut down, show the desktop on the VM screen (answer 1), what the power button does |
| &nbsp; Update & Restore | Upload an update file (answer 14); export / import all settings as one file (answer 15) |
| &nbsp; Info Center | Version, CPU, memory, uptime, disks, network, services |
| &nbsp; Security | Certificate (make a new one / upload yours), sign-in log |
| **Resource Monitor** | Live graphs: CPU, memory, network in/out, disk reads/writes (answer 9) |
| **Log Center** | System log, sign-ins, SSH / file sharing / web logs, with a filter (answer 9) |
| **File Station** | Browse every volume, upload (drag and drop, large files streamed), download, new folder, rename, move, copy, delete (answer 11) |
| **Terminal** | The SmolOS Terminal's commands in a browser window, Administrators only (answer 12) |
| **Package Center** | The built-in services as packages: install (switch on), run, stop, open settings; your own programs later (answer 13) |
| **Storage Manager** | Disks and volumes: use and health; grow C: after the virtual disk was enlarged; format an extra virtual disk as a new volume (answer 18) |
| **Help** | What each app does |

## 3. How it is built

- **Same kernel, new flavour.** `make SERVER=1` builds
  `smolos-server.img/.iso`: the desktop edition's code with the server
  defaults (no desktop on the VM screen, the admin UI on). The
  desktop edition does not change.
- **The admin UI is a ring-3 program, `webadmind`**
  (`user/daemons/webadmind/`), like sshd and httpsd: it runs as SYSTEM,
  serves HTTP on 5000 and HTTPS on 5001 (BearSSL, as httpsd), and for a
  signed-in Administrator switches to that account (`plat_become`)
  before touching files, so the kernel's permission rules apply to the
  web UI exactly as to the desktop. It is the one service that is on by
  default, in the Server edition only: without it the machine cannot be
  set up.
- **What the UI changes goes through the Terminal's commands** (via
  `SYS_SHELL`, as the SSH shell does), so anything the web UI can do an
  Administrator can also do over SSH, and the kernel keeps one
  implementation of each setting. Commands that do not exist yet are
  added to the Terminal (`users add/remove/type/passwd/sharepw`,
  `net set ...`, `hostname`, `timezone`, `ntp`, `desktop on/off`,
  `power off/restart`, ...). Status for the dashboard comes from
  syscalls (`SYS_SYSINFO`, `SYS_NETINFO`, a new `SYS_STATS` with CPU,
  network and disk counters).
- **The web desktop** is plain HTML, CSS and JavaScript written for
  SmolOS (no frameworks), embedded in `webadmind`; JSON calls under
  `/webapi/`. Sessions: a random token in an `HttpOnly; Secure;
  SameSite=Strict` cookie, a CSRF token on every change, a pause after
  failed sign-ins, sessions ending after 15 minutes idle.
- **VM support** (answer 17): ACPI — find the FADT, enable the power
  button, shut down cleanly (services stopped, disk flushed) when
  Proxmox presses it; the QEMU guest agent — a virtio-serial driver and
  the agent's JSON commands Proxmox uses (ping, info, OS info, network
  interfaces, shutdown, time, file-system freeze/thaw); the serial
  console as above.
- **Storage** (answer 18): the IDE driver learns all four drives; the
  FAT32 driver serves several volumes (extra disks appear as
  `C:\Volumes\<name>`); "grow C:" extends the partition and the file
  system when the FAT has room, and says clearly when it has not.
- **Updates** (answer 14): an update file (`smolos-update-5.x.sup`:
  header, version, kernel, app pack, SHA-256 of each part) uploaded in
  Update & Restore is checked, written like the installer writes the
  system (verified read-back), and the machine restarts.
- **Settings file** (answer 15): one file with the accounts, network,
  services, web site and admin UI settings; importing it on a new VM
  restores them.

## 4. Stages (each tested before the next; screenshots in the chat)

1. Server flavour, VM-screen status page, fallback address, mDNS.
2. `webadmind`: HTTP 5000 + HTTPS 5001, the setup wizard, sign-in,
   sessions.
3. The web desktop: top bar, main menu, windows, widgets.
4. Control Panel pages (all of section 2), with the Terminal commands
   behind them.
5. Resource Monitor, Log Center, Info Center.
6. File Station, Terminal, Package Center.
7. Update & Restore (update upload, settings export/import).
8. VM support: ACPI power button, serial console, guest agent.
9. Storage Manager: more disks, volumes, grow C:.

Tests for every stage: host builds of `webadmind` under ASan/UBSan with
its API fuzzed (it parses outside input), QEMU suites driving the real
UI in headless Chromium (setup, sign-in, every app) with screenshots,
and the existing 19 suites still passing.

## 5. Limits (said now, so nobody is surprised)

- TLS 1.2 only (BearSSL); the first certificate is self-signed.
- One CPU; the admin UI is meant for one or a few people at a time.
- One IDE disk (Proxmox: choose IDE for the disk; SATA/SCSI/VirtIO
  block are not supported). C: can grow over it (up to 128 GiB, up to
  256 MiB of files at the time of growing); extra disks are not used.
- Updates are not signed: the SHA-256 in an update file finds damage,
  not authorship. Whoever may sign in as an Administrator may install
  anything (as on any server they run). The boot area is written in
  place: take a VM snapshot before updating.
- Tested in Chromium only (the build machine has no other browser).
- "Your own programs" in Package Center and scheduled backups come
  later (answers 13 and 15).
