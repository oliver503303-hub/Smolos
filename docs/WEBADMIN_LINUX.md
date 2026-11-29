# The SmolOS web admin on Linux (Debian): the spec

The owner (2026-09-28): "explain [the web UI] so i can tell my next ai to
build it but in linux". This file is that explanation. It describes the
SmolOS Server web admin as it is in server-v5.7 (every screen, button,
setting, check and request) and says what each part must do on Debian.
It is written for the AI (or person) who builds it.

Contents: 0 the prompt to give the next AI · 1 what it is · 2 what to
reuse · 3 how it is built on Debian · 4 security rules · 5 the desktop ·
6 the apps · 7 the API the browser code speaks · 8 new API for Linux ·
9 changes to the browser code · 10 accounts and folders · 11 packaging ·
12 build order · 13 tests · 14 later · 15 where things are in this repo.

## 0. The prompt to give the next AI

Copy this:

```text
Build "SmolOS Server for Debian": the SmolOS web admin (a desktop in the
browser, like Synology DSM) running on a normal Debian 12 or 13 server
and managing Debian's own software: OpenSSH, Samba, Caddy, chrony,
avahi, NetworkManager, disks (parted, mkfs, mount), libvirt with
QEMU/KVM, and Docker.

The spec is docs/WEBADMIN_LINUX.md in
https://github.com/oliver503303-hub/Smolos. Read all of it before you
write code. Reuse the browser code in user/daemons/webadmind/ui/ (plain
JavaScript, no build step; add only the two libraries the spec names,
xterm.js and noVNC, served by the server itself). The screenshots in
versions/server-v5.7/screenshots/ show how it must look. Do not port the
SmolOS kernel or its C servers: Debian does that work now.

Rules:
- The security rules in section 4 of the spec are required.
- The process that talks HTTP never runs as root (section 3).
- Never build a shell command line from what a user typed. Run programs
  with an argument list, and check every value against a rule first.
- Build in the order of section 12. Each step ends with its tests
  (section 13) passing in a Debian VM. Report honestly what was tested
  and what was not.
- Work in a new repository (for example smolos-debian).
- Plain, simple English in the pages, messages and docs.
```

## 1. What it is

SmolOS Server is a small operating system with its own kernel. People
set it up and run it from a web browser: its **web admin**. On the first
visit a setup wizard creates the Administrator. After that,
Administrators sign in over HTTPS to a desktop in the browser: a
wallpaper, a top bar, desktop icons, widgets, and apps in windows that
move, resize, minimize and maximize. It looks and works like Synology
DSM, in our own design.

On Debian the web admin stays the same for the user. Behind it, Debian's
mature software does the work, and the web admin only sets it up, starts
and stops it, and shows its state.

What the user sees (`versions/server-v5.7/screenshots/`):

| Screenshots | What |
| --- | --- |
| `ui-01` to `ui-05` | The setup wizard: welcome, the Administrator, updates, services, ready |
| `ui-06`, `ui-07` | Sign-in: the account, then the password |
| `ui-08`, `ui-09`, `ui-33`, `ui-34` | The desktop, the Main Menu, two windows, the user menu |
| `ui-10` to `ui-23` | Control Panel and its pages |
| `ui-24`, `ui-25` | File Station and its menu |
| `ui-26` to `ui-32` | Terminal, Resource Monitor, Log Center, Package Center, Storage Manager, Help |
| `storage-*` | Storage Manager with more disks and volumes |
| `00-console-*`, `99-console-*` | The server's own screen, showing the address to open |
| `vmstation-*`, `containers-*` | VM Station, the VM console, Container Manager |

## 2. What to reuse, what to build

**Reuse** (copy into the new repository and keep the look):

| File in `user/daemons/webadmind/ui/` | Lines | What it is |
| --- | ---: | --- |
| `index.html` | 19 | The page: wallpaper, `#root`, the three scripts |
| `style.css` | 502 | Every style. Colors are variables in `:root` (`--blue: #0a6ed1`, `--text: #1f2d3d`, ...) |
| `icons.js` | 70 | The app icons and line icons, as inline SVG (`icon(name)`, `line(name)`) |
| `app.js` | 696 | Talking to the server (`api()`), toasts, dialogs, menus, the wizard, sign-in, the desktop, the windows |
| `apps.js` | 1573 | Every app |
| `favicon.svg` | 1 | The tab icon |

In SmolOS these files are gzipped into the program (`tools/gen_webui.py`
makes `ui_assets.c`). On Debian, serve them from
`/usr/share/smolos/ui/` (gzip and an ETag are nice to have).

**Read, don't port** (they define the behaviour; the Linux code is new):

| File | What to take from it |
| --- | --- |
| `user/daemons/webadmind/webadmind.c` | HTTP rules: listeners, limits, timeouts, headers, the host-name check, the HTTP-to-HTTPS rule |
| `user/daemons/webadmind/api.c` | Sessions, setup, sign-in, the pause after failed sign-ins, Info, the Resource Monitor sampler, the log |
| `user/daemons/webadmind/settings.c` | Every Control Panel setting, its checks and messages; accounts; export and import |
| `user/daemons/webadmind/files.c` | File Station: list, upload, download, new folder, rename, copy, move, delete |
| `user/daemons/webadmind/cert.c` | The self-signed certificate |
| `src/kernel/acc.c` | Who may do what in which folder (section 10) |

**Build new**: the Debian backend (section 3), the new requests
(section 8), the changes to the browser code (section 9), the package
(section 11).

**Leave behind**: the SmolOS kernel (`src/`), its Terminal commands,
its SSH, SMB and HTTPS servers (`user/daemons/sshd`, `smbd`, `httpsd`:
OpenSSH, Samba and Caddy replace them), `.sup` update files, the FAT32
and exFAT drivers, VM Station's hypervisor, Container Manager's Alpine
VM.

## 3. How it is built on Debian

### Three programs

```text
browser ──HTTP 5000 / HTTPS 5001──▶ smolos-web       runs as user smolos-web, no privileges
                                      │ the page files, the sign-in, sessions,
                                      │ CSRF / Origin / host-name checks, limits
                                      │
                 sign-in (PAM) ──────▶ smolos-helper   runs as root, no network
                                      │ checks the password with PAM and that the
                                      │ account is an Administrator, then starts:
                                      ▼
                                   smolos-worker     one per sign-in, runs AS that Linux user
                                      │ File Station (as the user), the Terminal,
                                      │ D-Bus: systemd, NetworkManager, hostname1,
                                      │   timedate1, login1, UDisks2 (polkit decides),
                                      │ libvirt, the Docker API, /proc
                                      └──▶ smolos-helper for the few root-only jobs
                                           (a fixed list; the caller is checked with SO_PEERCRED)
```

- **smolos-web** parses HTTP, so it must never have privileges. It keeps
  the sessions in memory (a restart signs everyone out, as in SmolOS).
  It takes Resource Monitor's samples itself (every 2 s from `/proc`,
  which needs no privilege), so the graphs have history when a window
  opens. For every other signed-in request it passes the job to that
  session's worker.
- **smolos-helper** is small and has no HTTP. It does two things:
  1. **Sign-in.** smolos-web sends it the account and password. It
     checks them with PAM, checks that the account is in the group
     `smolos-admin`, starts a smolos-worker as that user (with their
     groups), and hands smolos-web the worker's socket (`SCM_RIGHTS`).
     It also runs the setup wizard's one request (section 5).
  2. **Root-only jobs**, a closed list (below). It asks the kernel who is
     calling (`SO_PEERCRED`) and serves only members of `smolos-admin`.
     Each job checks its values against a rule and runs programs with an
     argument list, never through a shell.
- **smolos-worker** runs as the signed-in Administrator and ends with the
  session. Because File Station and the Terminal run as that user, an
  Administrator sees in the web admin exactly what they would see over
  SSH or SMB. SmolOS had the same principle: one set of rules for every
  door.
- A **polkit rule** lets members of `smolos-admin` use the D-Bus services
  (systemd units, NetworkManager, hostname, time, power, UDisks2) without
  a password prompt. That covers most settings without the helper.

The helper's root-only jobs:

| Job | What it may do |
| --- | --- |
| `setup` | Only while no Administrator exists, from smolos-web, with the right setup code (section 5) |
| `write-config` | Write one of the files the web admin manages (the list in section 6), after checking it (`sshd -t`, `testparm -s`, `caddy validate`) |
| `account` | `useradd`, `userdel`, `usermod`, `chpasswd`, `smbpasswd`: only accounts in the group `smolos-users` |
| `volume` | Partition, format, mount, unmount, label, check a disk that is not the system disk; edit `/etc/fstab` lines the web admin made |
| `apt` | `apt-get update`, upgrade, and install from a fixed list of package names |
| `sysctl` | The ping switch |
| `kill` | End a process that is not pid 1 or a kernel thread |

**Language.** Any memory-safe language. Go is a good fit: one binary per
program, `net/http` and `crypto/tls` in the standard library,
`github.com/godbus/dbus/v5`, `libvirt.org/go/libvirt`, and the Docker API
is plain HTTP and JSON over `/var/run/docker.sock`. PAM needs a small
cgo call (or `github.com/msteinert/pam`). If you would rather reuse
SmolOS's C server (`user/daemons/webadmind/*.c` already builds on Linux
through `plat.h`, see `tools/daemon_host.c`), it may only be smolos-web:
unprivileged, behind the helper and the workers.

### Where things live

| In SmolOS | On Debian |
| --- | --- |
| `C:\` (what File Station shows) | `/srv/smolos`, the data root |
| `C:\Users\<name>` | `/srv/smolos/Users/<name>`: the account's Linux home |
| `C:\Users\Public` | `/srv/smolos/Users/Public` |
| `C:\www` | `/srv/smolos/www` (Web Station's site) |
| `C:\Volumes\<name>` | `/srv/smolos/Volumes/<name>` (mount points of the other disks) |
| `C:\system\webadmin\webadmin.cfg` | `/etc/smolos/webadmin.conf` |
| `C:\system\webadmin\cert.pem`, `key.pem` | `/var/lib/smolos/cert.pem`, `key.pem` (owner smolos-web, mode 0600) |
| `C:\system\logs\system.log` | journald (kept across restarts: `Storage=persistent`) |
| `C:\system\vms\NAME\` | libvirt's storage pool, e.g. `/var/lib/libvirt/images/` |
| the VM's screen showing the address | `/etc/issue.d/smolos.issue` on the console: `Open https://\4:5001` |

## 4. Security rules (required)

These come from SmolOS and its tests. Keep every one.

1. **Nothing is switched on behind the owner's back.** The web admin
   never starts a service unless an Administrator chose it (in the
   wizard or later). It shows the real state of each service.
2. **Only Administrators sign in** (members of `smolos-admin`). Standard
   users use SMB, SSH and SFTP. A Standard user who tries gets "Only
   Administrators can sign in to SmolOS Server." (403) and a log line.
3. **Sessions**: a random 256-bit token in a cookie that is `HttpOnly`,
   `SameSite=Strict`, `Path=/`, and `Secure` on HTTPS. Its name is
   `smolos_sid_` plus 8 random hex digits, new at each start (two servers
   behind one address keep their own). A session belongs to the address
   it signed in from (the cookie from another address is refused), ends
   after the idle time (default 15 minutes) or 24 hours, and ends when
   the account stops being an Administrator. At most 16 sessions: a new
   one replaces the least recently used.
4. **CSRF**: every POST and upload needs the session's CSRF token
   (256-bit, in the `X-CSRF-Token` header; the browser code sends it),
   and every WebSocket sends it as its first message. When the browser
   sends `Origin`, it must be exactly this server's `scheme://host:port`
   (a WebSocket must send it). Otherwise 403 "The request was refused
   (bad or missing CSRF token)."
5. **Failed sign-ins**: after `attempts` (default 5) failures from one
   address within `pause` minutes, that address waits `pause` (default
   5) minutes: 429 "Too many failed sign-ins. Try again in N minutes."
   Each failure is logged with the account and the address.
6. **Host names** (against DNS rebinding): answer only when `Host:` is an
   IPv4 address, `localhost`, the server's name, `<name>.local`,
   `<name>-N.local`, or a name the Administrator added (Login Portal).
   Anything else gets 421 "Wrong address" and nothing more.
7. **HTTP is for the wizard only.** Before setup, port 5000 serves the
   wizard. After setup (with "Send HTTP visitors to HTTPS" on, the
   default), plain HTTP sends browsers to `https://<host>:5001/` and
   refuses API requests (403 "Use the secure address (HTTPS).") except
   `GET /webapi/state`, which the wizard's last page polls.
8. **Headers on every answer**: `X-Content-Type-Options: nosniff`,
   `X-Frame-Options: DENY`, `Referrer-Policy: no-referrer`,
   `Cross-Origin-Opener-Policy: same-origin`,
   `Cross-Origin-Resource-Policy: same-origin`, and
   `Content-Security-Policy: default-src 'self'; script-src 'self';
   style-src 'self' 'unsafe-inline'; img-src 'self' data: blob:;
   connect-src 'self'; frame-ancestors 'none'; base-uri 'none';
   form-action 'self'; object-src 'none'`. API answers also get
   `Cache-Control: no-store`.
9. **TLS**: TLS 1.2 or newer, forward secrecy and AEAD ciphers only. With
   no certificate, the server makes a P-256 key and a self-signed
   certificate for its name, `<name>.local` and its address; it makes a
   new one when the name or address changes (only its own, never one the
   owner put there). The SHA-256 fingerprint is shown in Control Panel >
   Security and logged, so people can compare it with the browser's
   warning.
10. **Limits**: request head at most 8 KiB (431), one `Content-Length`
    only (two: 400), no chunked request bodies (411), form bodies at most
    256 KiB (413), 24 connections (16 per address, the oldest idle one is
    closed first), 20 s to send a head, 60 s idle, 60 s for a body or an
    answer to make progress.
11. **Uploads** stream into a hidden file next to the target
    (`.<name>.upload`), are renamed into place when complete, and leave
    nothing behind when cut off. The free space is checked first (507
    "There is not enough free space for this file.").
12. **Paths and names**: File Station paths start with `/` inside the
    data root and never leave it (open with `openat2` and
    `RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS`, so no `..` and no symlink
    leads out). Names may not hold control characters or
    `/ \ : * ? " < > |`, may not be `.` or `..`, may not start with a
    space or end with a dot or a space (Windows clients over SMB cannot
    use those), and are at most 200 bytes; a whole path at most 250.
13. **Every value is checked** against a rule before use (ports 1 to
    65535, names by regular expression, addresses digit by digit), and
    programs are run with argument lists. Nothing a user typed ever
    reaches a shell.
14. **An audit log**: every change is logged as `'<user>' did X` (for
    example `'anna' changed the SSH settings (port 22)`). Log Center and
    the notifications show it.
15. **Passwords**: at least 8 characters; never logged; wiped from memory
    after use where the language allows it.
16. **The browser code never inserts text from the server as HTML.** It
    uses `textContent` (`h()` in `app.js`); only the built-in icons are
    SVG markup. Keep that rule in every change.
17. **Setup is open only until the first Administrator exists** (409
    "This server is already set up." afterwards). New for Debian: the
    wizard also asks for a one-time setup code that the package prints
    on the console and in the journal, so nobody else on the network can
    claim the server first.

## 5. The desktop (`app.js`)

### Starting

The page asks `GET /webapi/state`. No answer: "Cannot reach the server"
with Try again. Not set up: the wizard. Signed in (a valid cookie): the
desktop. Otherwise: sign-in. The tab title is `<name> - SmolOS Server`.

### The setup wizard (4 steps and a last page)

1. **Welcome**: the logo, "Welcome to SmolOS Server", a line of text,
   **Set up**, and "Server address: host · SmolOS version".
2. **Create your administrator account**: server name (1 to 15 letters,
   digits or `-`, not first or last; default `SmolServer`), account (1 to
   20 of letters, digits, `.`, `_`, `-`), password and confirm (at least
   8; a strength bar: Weak, Fair, Good, Strong). Back, Next. Debian: also
   the setup code, and account names in lower case (section 10).
3. **Choose how to update**: "Notify me and let me install updates
   myself" (chosen) or "Install updates automatically" (off in SmolOS).
   Debian: both work; automatic means `unattended-upgrades` for
   security updates.
4. **Recommended packages**: switches for Time sync (NTP, on by
   default), Terminal & SSH (port 22), File Services (SMB, port 445),
   Web Station (port 80). "Everything else stays off until you switch it
   on in Package Center." **Create** sends `POST /webapi/setup`.
5. **Your server is ready**: links to `https://<host>:5001/` and
   `https://<name>.local:5001/`. **Go** stays disabled ("Preparing the
   secure connection...") until `GET /webapi/state` says
   `https_ready: 1` (polled every 1.5 s).

The setup request (helper job `setup`): checks the setup code, sets the
host name, creates the first Administrator (a Linux user in
`smolos-users`, `smolos-admin` and the other Administrator groups of
section 10), switches on the chosen services and automatic updates if
chosen, makes the certificate for the new name, and logs "the server was
set up from ADDRESS: name 'N', Administrator 'A'".

### Sign-in

Two steps. The account (the last one used is remembered in the
browser's `localStorage`, `smolos.lastuser`), then the password with the
account's initial and a Change link. Errors come from the server. On
plain HTTP a warning links to HTTPS. When any request answers 401, the
desktop closes and sign-in shows "Your sign-in has ended. Please sign in
again."

### The desktop

- **Top bar**: Main Menu (a grid of every app that is not hidden, with a
  search over titles and keywords; Enter opens the first), a task button
  per open window (click: restore, focus or minimize), and on the right:
  the notifications bell (with a count of new ones), the user button, the
  widgets button, the clock (hours and minutes; the full date on hover).
- **Desktop icons** (double-click or Enter): Package Center, Control
  Panel, File Station, Terminal, Resource Monitor, Log Center, Storage
  Manager, Help.
- **Widgets** (right side, can be hidden): **System Health** ("Healthy"
  or "Needs attention" with the first problem: no network address, the
  disk almost full (under 10 % free), no DHCP server; plus name,
  address, uptime, time), **Resource Monitor** (CPU and memory meters,
  connections, programs), **Storage** (the system volume, its file
  system and a used meter). Meters turn orange at 75 % and red at 90 %.
- The desktop asks `GET /webapi/info` every 5 s (widgets, and pages that
  show live state) and the log every 15 s for notifications.
- **Notifications**: the last 20 web-admin log lines that match
  `signed in|failed|paused|set up|restart|shut|certificate|imported|renamed`,
  newest first; the bell shows how many arrived since the list was last
  opened; a Log Center link.
- **User menu**: the account ("Administrator · server name"), Personal
  (change your own password: current, new, confirm), Restart, Shut down,
  Sign out.
- **Restart / Shut down** ask first ("Everyone connected ... is
  disconnected"). Restart shows "Restarting NAME...", waits 15 s, then
  asks `/webapi/state` every 3 s (up to 6 minutes) and reloads when it
  answers. Shut down shows "Shutting down NAME... You can close this
  page."
- A welcome toast once per browser session. Escape closes menus.

### Windows

Each app opens in a window, placed in the middle and a little lower and
to the right for each open window. One window per app, except Terminal
and VM console (several). The title bar has the icon, the title, a Help
button (for apps with help), minimize, maximize/restore and close. Drag
by the title, resize from the bottom-right corner (at least 380 × 240),
double-click the title to maximize. The window clicked comes to the
front; the others are dimmed. A window's timers pause while it is
minimized and stop when it closes.

### Dialogs and messages

`dialog()`, `confirmBox()` (Cancel and OK; red for destructive ones),
`formDialog()` (text, password, number, select, checkbox fields with
hints; Enter is OK, Escape is Cancel), `popupMenu()` (the right-click
menus), toasts (3.5 s; errors in red for 6 s).

## 6. The apps (`apps.js`), and what each does on Debian

### Control Panel

A side list in four groups, and a home page with the same items as big
icons:

- File Sharing: **File Services**, **User & Group**
- Connectivity: **Network**, **Security**, **Terminal & SSH**
- System: **Info Center**, **Login Portal**, **Regional Options**,
  **Hardware & Power**, **Update & Restore**
- Services: **Web Station**

A page loads `GET /webapi/settings` (User & Group and Info Center load
their own). Each section has an **Apply** button that sends
`POST /webapi/settings` with `section=...`, shows the answer's message
as a toast, and reloads the page.

| Page | What it shows and does | On Debian |
| --- | --- | --- |
| **File Services** | Enable SMB (with its status), share name (default `C`; shows `\\address\share`), read only, SMB signing (Required, or Enabled for older clients). Apply saves the share, then switches the service | Samba: one share over the data root, `valid users = @smolos-users`, `read only`, `server signing = mandatory` or `auto`; the web admin's part of the settings in `/etc/samba/smolos.conf` (one `include =` line in `smb.conf`), checked with `testparm -s`; `systemctl enable --now smbd` or `disable --now`. Add `wsdd` so Windows finds the server |
| **User & Group** | A table: name, type (Administrator / Standard user), password set, sharing password set, "You". Create (name, password, confirm, type), Edit (type), Password (the current one too when it is your own), Sharing password (empty removes it; "File sharing uses its own password, so the account password never has to be stored in the weaker form SMB needs"), Delete (and optionally the home folder). A switch: "Standard users may edit the web site". Rules: passwords of 8 or more, always at least one Administrator, you cannot delete yourself | Linux accounts (section 10) |
| **Network** | Server name. The network card: status, address and mask, source (DHCP, fixed, fallback, none), gateway, DNS, MAC. IPv4: DHCP or a fixed address (`192.168.1.20/24`, gateway, DNS; a DNS server needs a gateway), a fallback address used when no DHCP server answers within a minute (default `192.168.1.250/24`), answering as `name.local` (mDNS). Asks before switching to a fixed address ("this page loses the server: open it again at ...") | `hostnamectl` (hostname1 on D-Bus), NetworkManager on the wired connection (D-Bus or `nmcli`); the fallback is a second profile with a lower `autoconnect-priority` that NetworkManager uses when DHCP fails; mDNS is `avahi-daemon` on or off. A new name makes a new certificate |
| **Security** | The web admin's certificate: made by the server or your own, its SHA-256 fingerprint, **Make a new certificate** (the page reloads after 1.5 s). Answer ping (ICMP echo). A link to Login Portal | The same certificate code; ping through `net.ipv4.icmp_echo_ignore_all` in `/etc/sysctl.d/60-smolos.conf` |
| **Terminal & SSH** | Enable SSH (with status), port (22), password logins (off: keys only), sessions at the same time (1 to 8), the host key's fingerprint. Serial console: allow sign-in on the serial port | OpenSSH: `/etc/ssh/sshd_config.d/50-smolos.conf` with only what the page shows (`Port`, `PasswordAuthentication`), checked with `sshd -t`, then reload `ssh`. Write nothing else (no `AllowGroups`, no `PermitRootLogin`): the owner may be signed in over SSH with an account the web admin does not manage, and must not be locked out. Before a new port or keys-only, ask and say how to get back in. There is no exact match for "sessions at the same time": leave it out, or explain `MaxStartups`. The fingerprint: `ssh-keygen -lf /etc/ssh/ssh_host_ed25519_key.pub`. Serial console: `serial-getty@ttyS0` |
| **Info Center** | Tabs. General: name, product, CPU, cores, memory, used memory, time, uptime, programs, accounts, web sessions. Network: status, address, mask, gateway, DNS, MAC, settings, fallback, mDNS name, the web admin's addresses. Memory: total, programs, disk cache, kernel, free, swap. Processor. Storage: the system volume. Services: each service, running or stopped, details | `/proc/cpuinfo`, `/proc/meminfo`, `/proc/uptime`, `/etc/os-release` ("SmolOS Server 1.0 on Debian 12.7"), `uname -r`, NetworkManager, `systemctl is-active`. Processor: the CPU model and each core's use. Drop "kernel tasks" and "desktop on the server's screen" |
| **Login Portal** | HTTP port (5000), HTTPS port (5001), send HTTP visitors to HTTPS, more host names (comma separated, letters, digits, `.`, `-`); end a sign-in after N idle minutes (1 to 1440), failed sign-ins before a pause (1 to 100), pause minutes (1 to 1440). After the HTTPS port changes, the page moves there | The same, in `/etc/smolos/webadmin.conf`; smolos-web listens on the new ports at once |
| **Regional Options** | Current time, time sync status, time zone (UTC offsets in SmolOS), sync with an NTP server (on/off), the NTP server (`pool.ntp.org`). Set the time by hand (only when sync is off) | `timedatectl` (timedate1 on D-Bus): real time zones (`Europe/Amsterdam`, from `timedatectl list-timezones`), `set-ntp`, `set-time`; the NTP server in a chrony or timesyncd drop-in |
| **Hardware & Power** | SmolOS: Processor (cores, cores kept free for VMs, the network's core, interrupts, where the services run), Screen (the desktop on the server's screen), Power (Restart, Shut down), Virtual machine (answer the QEMU guest agent) | Keep Power (login1 on D-Bus, or `systemctl reboot` / `poweroff`) and the guest agent (`qemu-guest-agent` on or off). Drop Screen. Replace Processor with "Cores for virtual machines" (section 14) |
| **Update & Restore** | SmolOS: a manual update (upload a `.sup` file with a progress bar; the server checks it; a dialog shows version, build, installed version, size and "take a snapshot first"; Update now installs and restarts; Cancel removes the file). Configuration backup: Export (a text file) and Import (confirm, then "N settings applied, M skipped") | Updates through apt (section 8): the installed versions, what can be updated, Check now, Install updates (asks first; says when a restart is needed), and automatic security updates on or off. Keep Export and Import |
| **Web Station** | HTTP and HTTPS on/off (with status), Open the site, Edit the files (File Station at `/www`). Site: name, HTTP port (80), HTTPS port (443), home page (`index.html`), not-found page (empty: a built-in page), list folders without a home page, request log. The two ports must differ and may not be the web admin's | Caddy: a Caddyfile the web admin writes (`file_server` with `root /srv/smolos/www`, `browse` for listings, a 404 page, a log file), checked with `caddy validate`, then reload. HTTPS with the server's certificate, or later Let's Encrypt |

Settings the SmolOS pages send (all `POST /webapi/settings`):

| `section=` | Fields | Answer on success |
| --- | --- | --- |
| `name` | `name` | "The server name was changed." |
| `network` | `mode` (`dhcp` or `fixed`), `ip` (`a.b.c.d/bits`), `gateway`, `dns`, `fallback` (`a.b.c.d/bits`, empty: off), `mdns` (1/0) | "The network settings were saved." |
| `services` | any of `ssh`, `smb`, `http`, `https`, `icmp`, `ntp`, `serial`, `qga` = 1/0 | "Saved." |
| `ssh` | `port`, `password_login`, `max_sessions` | "Saved. The remote shell was restarted if it was on." |
| `smb` | `share`, `read_only`, `signing` (`required` or `enabled`) | "Saved. File sharing was restarted if it was on." |
| `web` | `name`, `port`, `https_port`, `home`, `not_found`, `listing`, `log` | "Saved. The web servers read the new settings." |
| `portal` | `http_port`, `https_port`, `redirect`, `timeout`, `attempts`, `pause`, `hosts` | "Saved." (or "... open it there." when the ports changed) |
| `time` | `tz`, `ntp` (1/0), `ntp_server`, `date` (`YYYY-MM-DD HH:MM[:SS]`) | "Saved." |
| `ntpsync` | none | the sync's result |
| `cert` | none | "A new certificate was made. Your browser will warn once more." |
| `volume` | `op` = `create` (`disk`, `name`, `fs`), `eject` (`name`), `mount` (`disk`), `rename` (`name`, `new`), `check` (`name`, `repair`=1), `erase` (`disk`) | what was done |
| `disk` | `op` = `grow`, `cancel` (SmolOS also `convert`, `unconvert`) | what will happen |
| `cache` | `write` = `on` or `off` (SmolOS only) | |
| `cpu`, `desktop` | SmolOS only | |

### File Station

- Left: the top folders of the data root, and "Your folder".
- Toolbar: Up, **Upload**, **Create folder**, **Action ▾**, Refresh, a
  filter box. Breadcrumbs. A table: Name, Size, Type (from the
  extension), Modified. A status line: "N items · X free of Y" (the
  volume the folder is on).
- Click selects, Ctrl-click adds; double-click or Enter opens a folder or
  downloads a file; Delete deletes; right-click shows the Action menu:
  Open, Download, Copy, Cut, Paste (n), Rename, Delete, Create folder,
  Upload. Copy and Cut remember the items; Paste in the target folder.
- Uploads: the Upload button or dropping files on the list; one file at
  a time, each with a progress bar. When the name exists, the server
  answers 409 and the page asks "Replace NAME?"; yes sends it again with
  `overwrite=1`.
- A folder shows at most 5000 entries ("more not shown").
- A move to another volume is a copy, then the original is deleted only
  when all of it arrived (on Linux `rename` answers `EXDEV`).
- **Debian**: every file call runs in the smolos-worker as the signed-in
  user, inside the data root (rule 12). Delete of a folder deletes what
  is in it; a failure in the middle keeps going and reports "N done, M
  failed. NAME: reason".

### Terminal

SmolOS: one command per line through `POST /webapi/shell`, with the
prompt `user@name C:\path>`, history (Up, Down), Ctrl+L to clear.

**Debian: a real terminal.** xterm.js in the page (put it in the
repository and serve it from smolos-web: the CSP allows only this
server's scripts) and a WebSocket to a PTY that runs the user's login
shell as that user, in their home folder. Several Terminal windows may
be open. It works like Cockpit's terminal or ttyd.

### Resource Monitor

- **Performance**: four graphs of the last 10 minutes (a sample every
  2 s, 300 samples, kept by the server so a window opened later still
  shows history): CPU %, memory (used of total), network (received,
  sent), disk (read, written). One more graph per core when there are 2
  or more. The graphs are drawn on a canvas by `drawGraph()`.
- **Cores**, **Processes**, **Connections**: in SmolOS the text of the
  `cpu`, `ps` and `netstat` commands.
- **Debian**: the samples from `/proc/stat` (all and per core),
  `/proc/meminfo` (used = total minus available), `/proc/net/dev` (not
  `lo`), `/proc/diskstats` (whole disks only), and the number of TCP
  connections. Processes and Connections become tables from JSON
  (section 8), with an optional End process button.

### Log Center

- Toolbar: a source list, a search box (after 300 ms of typing), "Follow
  new entries", the entry count, "Download the log file". A table:
  time, source, event. Lines with
  `fail|error|refused|denied|cannot|damaged|WARN|conflict|paused` are
  highlighted. New entries are asked for every 4 s (`since=` the last
  `seq`).
- **Debian**: the worker reads journald (`journalctl -o json`, or
  `sd-journal`; Administrators are in the group `systemd-journal`) into
  a numbered ring of 2000 entries, so the request stays the same.
  smolos-web writes its own lines (the audit log of rule 14) to the
  journal as `smolos-web`. The sources become: web admin
  (`SYSLOG_IDENTIFIER=smolos-web`), kernel, SSH (`ssh.service`), File
  sharing (`smbd.service`), Web (`caddy.service`), Sign-ins (the
  `authpriv` facility), Network (`NetworkManager.service`), mDNS
  (`avahi-daemon.service`), Time (`chrony.service` or
  `systemd-timesyncd.service`), Power (`systemd-logind.service`),
  Services (systemd itself), VMs (`libvirtd.service`), Docker
  (`docker.service`). Download: the journal as text.

### Package Center

- A list of the services with a Run or Stop button and a Settings button
  (it opens the Control Panel page): Web admin (always "Running"),
  Terminal & SSH, File Services (SMB), Web Station, Web Station (HTTPS),
  Time Sync (NTP). Then "Virtualization": VM Station and Container
  Manager, each with Open. "Your own programs" comes later.
- **Debian**: Run and Stop are `systemctl enable --now` and
  `disable --now` of the unit. A package that is not installed shows
  "Not installed" and an **Install** button (helper job `apt`, from a
  fixed list: `openssh-server`, `samba`, `wsdd`, `caddy`, `chrony`,
  `avahi-daemon`, `qemu-guest-agent`, `libvirt-daemon-system`,
  `qemu-system-x86`, `ovmf`, `docker.io`, `exfatprogs`).

### Storage Manager

- **Volume C:** (the system volume): its file system, a used meter,
  capacity, used, free. When the virtual disk was made bigger: "X of the
  disk is not used" with **Expand C:...** (SmolOS does it at the next
  restart). SmolOS also offers Convert C: to exFAT and Check C:.
- **Volumes**: name and path, file system, disk (and "whole disk"),
  size, free; Open (File Station), Eject, Rename, Check (and Repair when
  it found problems).
- **Disks**: name, connection (bus and port), size, model, what it holds
  (the system, a volume, an ejected volume, nothing); Create volume... on
  an empty disk (name, 1 to 11 letters, digits, `-`, `_`; file system;
  "Everything on DISK is erased"), Mount and Erase... on a disk with an
  ejected volume.
- **Memory cache**: the disk cache size and hit rate, and SmolOS's write
  cache switch.
- **Debian**:
  - Disks from `lsblk -J -b -o NAME,SIZE,MODEL,SERIAL,TRAN,TYPE,FSTYPE,LABEL,UUID,MOUNTPOINTS,ROTA`
    (or UDisks2). The system disk is the one that holds `/`.
  - Create volume: GPT (no 2 TiB limit), one partition over the disk,
    **ext4** (recommended on Linux: owners and permissions) or **exFAT**
    ("for a disk you move to other computers"), the label is the name;
    mount at `/srv/smolos/Volumes/<name>` with an `/etc/fstab` line by
    UUID with `nofail`. exFAT has no owners: mount it with
    `uid=0,gid=smolos-admin,umask=002` (everyone reads, Administrators
    write, as in SmolOS).
  - Eject: unmount (it comes back at the next start, as in SmolOS).
    Mount: mount. Rename: `e2label` or `exfatlabel`, then move the mount
    point and the fstab line. Check: unmount, `fsck -n` (Repair: `fsck
    -y`), mount again. Erase: `wipefs -a`.
  - Expand the system volume at once, online: `growpart` and
    `resize2fs` (or `pvresize` and `lvextend -r` with LVM). Only when the
    layout is simple; otherwise say why not.
  - Memory cache: show `Cached`, `Dirty` and `Writeback` from
    `/proc/meminfo`. Linux always has a write cache: drop the switch.
  - Later: SMART health (`smartctl -H -j`).

### VM Station (and VM console)

SmolOS: VMs that boot a 64-bit Linux kernel directly (no BIOS, no
installer CD), each on a core kept free for it, a serial console, up to
three disks, a network card bridged to the server's. A table: name,
state (Running, Starting, Stopped, Making its disk), memory, core,
disks, network (MAC), uptime; Start / Stop, Console, More (Settings,
Disks, Delete). The console window shows what the VM writes on its
serial port and has a line to type into it, and Tab, Ctrl+C, Ctrl+D
buttons.

**Debian: libvirt with QEMU/KVM**, which can do much more:

- The list from libvirt: name, state, memory, virtual CPUs, disks,
  network, address (from the guest agent when there is one), uptime,
  autostart.
- Create: name, memory, virtual CPUs, disk size (qcow2), and how it
  starts: from an ISO (uploaded with File Station), or from a Linux
  kernel, initrd and command line (what SmolOS did); firmware BIOS or
  UEFI (OVMF); network bridged or NAT; start with the server.
- Start, Shut down (ACPI, the clean way), Stop (turned off at once, as
  in SmolOS: "like pulling the plug"), Settings, Disks (add, remove),
  Delete (with its disks, after asking).
- Console: the serial port (a WebSocket to the VM's serial PTY, shown
  with xterm.js) and the screen (noVNC over a WebSocket to the VM's VNC,
  which listens on localhost only).
- Bridged networking needs a Linux bridge (`br0` with the network card
  in it, made with NetworkManager; tell the owner the network drops for a
  moment) or macvtap (no bridge, but the server itself cannot reach the
  VM).
- It needs `/dev/kvm`. In Proxmox that means CPU type `host` and
  nested virtualization on (`docs/VM_STATION.md` says how, for Intel and
  AMD). Without it, say so and why, as SmolOS does.

### Container Manager

SmolOS: Docker inside an Alpine Linux VM, driven by an agent on the VM's
second serial port. Install (memory, data disk), the VM's state and
Docker's version, Start, Console, Refresh, Shut down; tabs Containers
(name, image, state, ports; Start or Stop, Logs, Remove; Run a
container: image, name, port on the VM, port in the container, one
variable) and Images (image, ID, size; Remove; Pull an image).

**Debian: Docker directly**, through the Docker Engine API on
`/var/run/docker.sock` (JSON; no parsing of command output). No VM:

- Install: `apt install docker.io` (helper job `apt`), after asking.
- The same two tabs, plus each container's address.
- Run a container: image (pulled first when it is not here), name,
  ports, variables, and new: folders from the data root mounted into it,
  a restart policy, memory and CPU limits, and **its own address on the
  network** (a Docker `macvlan` network on the server's card or `br0`,
  so ports never collide; the server itself cannot reach macvlan
  containers without a macvlan link of its own).
- Logs (the last 500 lines), Start, Stop, Restart, Remove; Pull, Remove
  image.

### Help

A side list of topics and one page per app (`HELP` in `apps.js`). Rewrite
the texts for Debian (section 9).

## 7. The API the browser code speaks (`/webapi/`)

Keep these requests and answers where the browser code is reused
unchanged, so `app.js` and most of `apps.js` work as they are.

**Conventions**

- Request bodies are `application/x-www-form-urlencoded` (the browser
  code sends `URLSearchParams`); uploads are the raw file
  (`application/octet-stream`).
- Answers are JSON. An error is `{"error": "a sentence for the user"}`
  with a fitting status (400 bad value, 401 not signed in, 403 refused,
  404 not found, 409 conflict, 413 too big, 422 refused content, 429
  paused, 507 no space). The page shows `error` as it is, so write it
  for people.
- A success without data is `{"ok": true}`; settings answer
  `{"ok": true, "message": "..."}`.
- Numbers that come from key=value data (in `net`, `services`, `ssh`,
  `smb`, `web`, `disk`, `cache`, `cpu`, `vol`) are **strings** (`"1"`,
  `"0"`): the page compares `svc.ssh === '1'`. `portal` holds numbers.
- GET needs a session; POST needs a session, the CSRF token and a
  matching Origin (rule 4). `state`, `setup` and `login` need no session.

| Request | Answer |
| --- | --- |
| `GET state` | `{setup, damaged, ramdisk, name, version, secure, http_port, https_port, https_ready, ip}` and, when signed in, `user`, `csrf`, `timeout` (on Debian `damaged` and `ramdisk` are always 0) |
| `POST setup` `name, user, password, confirm, ssh, smb, web, ntp` (1/0); Debian adds `code` (the setup code) and `auto_updates` (1/0) | `{ok, name, https_port}`; 409 when set up already; 403 a wrong setup code |
| `POST login` `user, password` | `{ok, user, csrf, timeout}` and `Set-Cookie`; 401 wrong, 403 not an Administrator, 429 paused |
| `POST logout` | `{ok}` and the cookie cleared |
| `GET info` | see below |
| `GET stats?since=N` | see below |
| `GET log?since=N&src=S&q=TEXT&limit=L` | `{seq, entries: [[seq, "YYYY-MM-DD HH:MM:SS", source, text], ...]}` (oldest first; `limit` 1 to 2000, default 500) |
| `GET settings` | see below |
| `POST settings` `section=...` | section 6 |
| `GET users` | `{users: [{name, uid, admin, password, sharing, me}], www_editors}` (0/1 values) |
| `POST users` `op=add` (`name, password, admin`), `remove` (`name, delete_files`), `type` (`name, admin`), `password` (`name, old, password`), `sharepw` (`name, password`), `www` (`on`) | `{ok}` |
| `GET files?path=/a/b` | `{path, more, free, total, entries: [[name, is_dir, size, mtime], ...]}` (folders first, then by name without case) |
| `POST files` `op=mkdir` (`path, name`), `rename` (`path, name`), `delete` (`paths`), `copy` / `move` (`paths, to, overwrite`); `paths` are separated by `\n` | `{ok}`, or 409 "N done, M failed. NAME: reason" |
| `GET download?path=/a/b.txt` | the file: `Content-Disposition: attachment; filename="..."; filename*=UTF-8''...` |
| `POST upload?dir=/a&name=b.txt&overwrite=0` (raw body) | `{ok, size}`; 409 "A file with that name is already there." (the page looks for "file with that name" to ask about replacing), 507 no space |
| `GET export` | a text file `NAME-settings.txt` (below) |
| `POST import` `data=<the file's text>` | `{ok, applied, skipped}` |
| `POST power` `op=restart` or `shutdown` | `{ok}`; the server acts after the answer went out |
| `POST shell` `line, cwd` | SmolOS only: `{out, cwd}`. **Do not build this on Debian** (section 8) |
| `POST update`, `update/apply`, `update/discard` | SmolOS only (`.sup` files) |

`GET info` (polled every 5 s: keep it cheap):

```json
{"name": "SmolServer", "version": "5.7", "edition": "Server", "cpu": "AMD Ryzen 7 5800X",
 "cores": 4, "time": "2026-09-28 14:03:11", "uptime": 86400, "cpu_use": 3,
 "mem_total": 2147483648, "mem_used": 612368384, "heap_used": 0,
 "mem_cache": 402653184, "mem_programs": 150994944, "mem_free": 1400000000,
 "swap_total": 0, "swap_used": 0, "swap_text": "",
 "vol_total": 34359738368, "vol_free": 30000000000, "ramdisk": 0,
 "procs": 131, "tasks": 0, "tcp_conns": 5, "desktop": 0, "sessions": 1,
 "cert_fp": "AB:CD:...", "https_port": 5001, "http_port": 5000, "accounts": 3,
 "net": {"mode": "dhcp", "ip": "192.168.1.20", "mask": "255.255.255.0", "gateway": "192.168.1.1",
         "dns": "192.168.1.1", "mac": "52:54:00:12:34:56", "source": "dhcp", "status": "online",
         "fallback": "192.168.1.250/24", "mdns": "1", "mdns_name": "smolserver.local"},
 "cores_cfg": {"running": "4", "machine": "4"},
 "services": {"ssh": "1", "ssh_status": "on: port 22", "smb": "0", "smb_status": "off", "...": "..."},
 "volc": {"fs": "ext4", "bus": "SATA"}}
```

`GET stats?since=N`: `{seq, cpu, samples: [[seq, time, cpu %, memory
used, memory total, received B/s, sent B/s, read B/s, written B/s, TCP
connections, [core 0 %, core 1 %, ...]], ...]}`, only the samples after
`since` (at most 300).

`GET settings` (the keys; every value inside `net`, `services`, `disk`,
`vol`, `cache`, `ssh`, `smb` and `web` is a string):

```text
{"name": "...", "time": "YYYY-MM-DD HH:MM:SS",
 "net": {"mode", "cfg_ip", "cfg_mask", "cfg_gateway", "cfg_dns", "fallback", "mdns", "mdns_name",
         "source", "ip", "mask", "gateway", "dns", "mac", "link", "status"},
 "services": {"<name>": "1|0", "<name>_status": "on: ...", "<name>_available": "1|0",
              "ntp_server": "pool.ntp.org", "tz": "<minutes from UTC>", "www_editors": "0|1"},
 "disk": {"fs", "bus", "c_bytes", "grow_possible", "grow_to", "grow_pending", "after_c"},
 "vol": {"volumes": [{"name", "path", "fs", "disk", "part", "total", "free"}],
         "disks": [{"name", "bus", "where", "bytes", "model", "system", "volume", "found"}]},
 "cache": {"on", "bytes", "max_bytes", "hit_percent", "write", "held_bytes"},
 "cpu": {"...": "SmolOS only"},
 "ssh": {"port", "password_login", "max_sessions"},
 "smb": {"share", "read_only", "signing", "max_connections"},
 "web": {"name", "port", "https_port", "home", "not_found", "listing", "log"},
 "portal": {"http_port": 5000, "https_port": 5001, "redirect": 1, "timeout": 15, "attempts": 5, "pause": 5, "hosts": ""},
 "ssh_fingerprint": "SHA256:...", "cert_fingerprint": "AB:CD:...", "cert_auto": 1, "ntp_status": "..."}
```

(`services` names: `ssh`, `smb`, `http`, `https`, `icmp`, `ntp`,
`webadmin`, `serial`, `qga`, `desktop`. In `volumes` and `disks` the
values are strings; `"-"` means none.)

The settings file (Export, Import): `# comment` lines, then `[server]`
(`name`), `[network]` (`mode`, `cfg_ip`, `cfg_mask`, `cfg_gateway`,
`cfg_dns`, `fallback`, `mdns`), `[services]` (each service `=1/0`,
`ntp_server`, `tz`), `[ssh]`, `[smb]`, `[web]`, `[webadmin]` with the
keys above. Accounts and passwords are never in it. Import checks every
line (keys `a-z_`; no quotes or control characters; values in
`[server]`, `[network]` and `[services]` only `A-Za-z0-9.:/-_`), applies
what it can, counts the rest as skipped, and never switches the web
admin off.

## 8. New API for Linux

On Debian, `POST /webapi/shell` must not exist: a web form that runs any
command line is a remote shell without the protection a terminal needs.
Each app gets its own requests instead (all under `/webapi/`, with the
rules of section 4):

| Request | Answer / what it does |
| --- | --- |
| `GET terminal` (WebSocket; the CSRF token as the first message) | A PTY running the user's login shell as that user. Messages: bytes both ways; `{"resize": [cols, rows]}`. Check `Origin` (browsers send the cookie with WebSocket requests from any site) |
| `GET processes` | `{procs: [{pid, user, cpu, mem, rss, started, command}]}` |
| `POST processes` `op=kill, pid, signal` | `{ok}` (helper job `kill`) |
| `GET connections` | `{listening: [{proto, address, port, program}], open: [{proto, local, remote, state, program}]}` |
| `GET updates` | `{os, webadmin, last_check, upgradable: [{name, installed, candidate, security}], auto, reboot_required}` |
| `POST updates` `op=check`, `install`, `auto` (`on`) | `{ok, message}` (install can take minutes: answer at once and report through `GET updates` and the log) |
| `POST packages` `op=install, name` | Installs one package from the fixed list |
| `GET vms` | `{kvm, kvm_text, host_cores, free_mib, vms: [{name, state, mem_mib, vcpus, pinned, disks: [{path, bytes, readonly}], net: {mode, mac, ip}, uptime, autostart, firmware, boot: {iso, kernel, initrd, cmdline}}]}` |
| `POST vms` `op=create`, `set`, `start`, `shutdown`, `stop`, `delete`, `disk-add`, `disk-remove` | `{ok, message}` |
| `GET vms/serial?name=N` (WebSocket) | The VM's serial port |
| `GET vms/screen?name=N` (WebSocket) | The VM's VNC, for noVNC |
| `GET containers` | `{installed, running, version, address, containers: [{id, name, image, state, status, ports, ip}], images: [{name, id, bytes}], networks: [...]}` |
| `POST containers` `op=run`, `start`, `stop`, `restart`, `rm`, `pull`, `rmi`, `install` | `{ok, message}` (a pull reports its progress in the log) |
| `GET containers/logs?name=N&tail=500` | `{text}` |
| `GET log/download?days=7` | The journal as a text file |

The Storage Manager can keep `settings` → `vol` (`volumes`, `disks`)
and add `serial`, `rotational` and `smart` to the disks.

## 9. Changes to the browser code for Linux

1. `fmtDate()` in `app.js` shows seconds since 1970 with the UTC getters,
   because SmolOS's clock is local time. Linux times are real UTC: use
   the local getters (`getFullYear()`, `getHours()`, ...).
2. **Terminal**: replace the one-line console with xterm.js and the
   `terminal` WebSocket.
3. **Resource Monitor**: the Cores, Processes and Connections tabs
   become tables from `processes` and `connections`.
4. **VM Station**, **VM console**, **Container Manager**: rewrite on the
   requests of section 8 and remove `vmsh()`, `vmKV()`, `ctAsk()` and
   the agent code.
5. **Update & Restore**: apt updates instead of the `.sup` upload.
6. **Hardware & Power**: remove Screen and SmolOS's Processor section.
7. **Storage Manager**: remove Convert C: and the write cache switch; add
   the file system choice (ext4 or exFAT); Expand works at once.
8. **Regional Options**: real time zone names.
9. **Paths**: the page calls the data root `C:` and writes paths with
   backslashes (File Station's title, the breadcrumbs, the tree). Show
   the server's name as the root instead (`SmolServer › Users › anna`).
   The requests keep `/Users/anna`.
10. **The wizard**: a field for the setup code (sent as `code`); the
    update choice is real (sent as `auto_updates`); the Packages step
    shows "not installed" and installs what is chosen.
11. **Info Center**: "SmolOS Server X on Debian Y" and the Linux kernel's
    version; remove "Kernel tasks" and "Desktop on the server's screen".
12. **Texts**: search the pages for `C:\system`, `C:\Users`, `SmolOS
    5.5`, `IDE or SATA`, `virtio-net`, `SCSI`, `.sup`, `Proxmox` and
    rewrite what is no longer true. Remove the "No disk found" notice.
13. **Help**: rewrite each topic for Debian.

## 10. Accounts and folders on Debian

**Groups**

| Group | Who | For |
| --- | --- | --- |
| `smolos-users` | every account the web admin manages | Samba (`valid users`), Public, the "may edit the web site" switch |
| `smolos-admin` | Administrators | signing in to the web admin, the polkit rule, the helper's jobs, writing the data root and volumes |
| `sudo`, `systemd-journal`, `libvirt`, `docker` | Administrators (the last two once those packages are installed) | the Terminal's `sudo`, Log Center, VM Station, Container Manager |

The web admin lists and changes **only accounts in `smolos-users`**. It
never shows or touches `root` or system accounts (uid under 1000), so it
cannot lock the owner out.

**Accounts**

- Names: `^[a-z][a-z0-9._-]{0,19}$` (Linux wants lower case; SmolOS
  allowed upper case too). Not `public`, `default`, `system`, `nobody`,
  `root`, `admin`, or a name that exists already.
- Create: `useradd --create-home --home-dir /srv/smolos/Users/<name>
  --shell /bin/bash --groups smolos-users[,smolos-admin,sudo,systemd-journal,libvirt,docker]
  <name>`, then the password with `chpasswd` (on its standard input),
  then the home folder's ACLs.
- Passwords: at least 8 characters. Changing your own password needs the
  current one (checked with PAM).
- Sharing password: separate, set with `smbpasswd -a -s` (empty:
  `smbpasswd -x`). The account password is never stored the way SMB
  needs.
- Type: add or remove `smolos-admin` (and the other Administrator
  groups above). There must always be at least one Administrator.
- Delete: `userdel` (with `-r` when "also delete its folder" is ticked)
  and `smbpasswd -x`. You cannot delete the account you signed in with.
- Sign-in: a PAM service `/etc/pam.d/smolos` (`@include common-auth`,
  `@include common-account`), then the group check.

**Folders** (the rules of `src/kernel/acc.c`, made with owners, groups and
ACLs, so that SSH, SMB and File Station follow the same rules):

| Folder | Everyone | Administrators | How |
| --- | --- | --- | --- |
| `/srv/smolos` | read | write | `root:smolos-admin`, `2775`, default ACL `g:smolos-admin:rwx` |
| `/srv/smolos/Users` | read | read (homes are made by User & Group only) | `root:root`, `0755` |
| `/srv/smolos/Users/<name>` | nothing | read and write | owner `<name>`, `0700`, plus ACL and default ACL `g:smolos-admin:rwx` |
| `/srv/smolos/Users/Public` | read and write | read and write | `root:smolos-users`, `2775`, default ACL `g:smolos-users:rwx` |
| `/srv/smolos/www` | read | write | `root:smolos-admin`, `2775`; "Standard users may edit the web site" adds (or removes) the ACL `g:smolos-users:rwx` and its default |
| `/srv/smolos/Volumes/<name>` | read | write | ext4: `root:smolos-admin`, `2775`, default ACL; exFAT: mount options `uid=0,gid=smolos-admin,umask=002` |
| `/etc/smolos`, `/var/lib/smolos` | nothing | through the web admin only | root or smolos-web, `0700` |

In SmolOS the folders that hold the structure (`Users`, `Public`, `www`,
`Volumes`, each home) cannot be deleted or renamed except by the system:
keep that in File Station (refuse those paths) and make them owned by
root.

## 11. Packaging

One Debian package, `smolos-server`:

- `/usr/lib/smolos/`: `smolos-web`, `smolos-helper`, `smolos-worker`.
- `/usr/share/smolos/ui/`: the page files (and xterm.js, noVNC).
- `/etc/smolos/webadmin.conf`, `/etc/pam.d/smolos`,
  `/etc/polkit-1/rules.d/50-smolos.rules`, `/etc/issue.d/smolos.issue`.
- `smolos-web.service`: `User=smolos-web`, `NoNewPrivileges=yes`,
  `ProtectSystem=strict`, `ProtectHome=yes`, `PrivateTmp=yes`,
  `ReadWritePaths=/var/lib/smolos`, `CapabilityBoundingSet=` (empty:
  ports 5000 and 5001 need no privilege), `RestrictAddressFamilies=AF_UNIX
  AF_INET AF_INET6`, `SystemCallFilter=@system-service`.
- `smolos-helper.service` (root) with its socket
  `/run/smolos/helper.sock`.
- `postinst`: the system user `smolos-web`; the groups; the folders and
  their ACLs (section 10); the setup code (printed on the console and in
  the journal: "SmolOS setup code: 482-915"); enable and start the two
  services. It does not switch any other service on or off.
- `Depends`: `systemd`, `polkitd`, `libpam-runtime`, `acl`, `util-linux`.
  `Recommends`: `openssh-server`, `samba`, `wsdd`, `caddy`, `chrony`,
  `avahi-daemon`, `network-manager`, `parted`, `exfatprogs`,
  `cloud-guest-utils` (`growpart`), `qemu-guest-agent`. `Suggests`:
  `libvirt-daemon-system`, `qemu-system-x86`, `ovmf`, `docker.io`,
  `smartmontools`. Package Center installs what is missing when it is
  needed.
- Test the package on clean Debian 12 and Debian 13 VMs.

## 12. Build order

Each step is done when its tests pass (section 13) in a Debian VM.

1. **smolos-web**: the page files, `GET state`, the certificate, the
   host-name check, the headers, the limits, the HTTP-to-HTTPS rule.
   Done when the wizard's first page loads in Chromium on 5000 and 5001.
2. **Setup and sign-in**: smolos-helper (PAM, the setup job, starting
   workers), smolos-worker, sessions, CSRF, Origin, the pause after
   failed sign-ins, the setup code. Done when the security tests pass,
   a Standard user is refused, and after 5 wrong passwords the next try
   from that address gets 429.
3. **The desktop**: `info` and the widgets, Resource Monitor
   (`stats`, `processes`, `connections`), Log Center (journald), the
   notifications, Restart and Shut down.
4. **Control Panel**: Login Portal, Security, Network, Regional Options,
   Hardware & Power, Terminal & SSH, File Services, Web Station, User &
   Group, Update & Restore (export, import, apt); Package Center.
5. **File Station** (as the user, uploads streamed, copy and move across
   volumes).
6. **Terminal** (xterm.js and the PTY).
7. **Storage Manager** (disks, volumes, ext4 and exFAT, eject, mount,
   check, expand).
8. **Container Manager** on Docker (with an address of its own per
   container).
9. **VM Station** on libvirt (serial console, screen, disks, ISO and
   kernel boot).
10. **The package**, installed on clean Debian 12 and 13 VMs, then every
    test again.

## 13. Tests

**Security and API** (port the checks of `tools/test_webadmin.py` and
`tools/test_webadmin.sh`):

- No cookie: 401. A POST without the CSRF token, or with another site's
  `Origin`: 403. `Host: evil.example`: 421. Setup when set up: 409.
- A Standard user signs in: 403. `attempts` wrong passwords: 429 for
  `pause` minutes, from that address only. The cookie used from another
  address: refused. Idle timeout and the 24-hour limit.
- File Station: `../`, `%2e%2e`, absolute paths, and a symlink in a
  user's home that points to `/etc` are refused or stay inside. Names
  like `a;b`, `$(id)`, `` `id` ``, `a|b` are only names: nothing runs.
- Uploads: a connection cut in the middle leaves no file; an existing
  name gives 409 with "file with that name"; a 1 GB upload keeps
  smolos-web's memory flat; no space gives 507.
- A head over 8 KiB: 431. Two `Content-Length`: 400. A chunked body: 411.
- The answers carry the headers of rule 8.
- Fuzz the form parser, the path checks and every value rule.

**The pages in Chromium** (Playwright; port `tools/server_ui_check.js`,
`tools/storage_ui_check.js`, `tools/vm_ui_check.js`,
`tools/web_pages_check.js`): the wizard, sign-in, every app opens, every
Control Panel page saves, File Station uploads, downloads, renames,
copies, moves and deletes, the Terminal runs `echo hi`, screenshots of
every app.

**The system, in a Debian VM** (QEMU):

- Switching SSH, SMB and Web Station on and off really starts and stops
  them (`ssh`, `smbclient`, `curl`), and a Standard user sees over SMB
  and SSH what the folder rules allow.
- The network: a fixed address and back to DHCP (drive the VM through
  its serial console while the address changes).
- A second virtual disk: create a volume (ext4 and exFAT), copy files,
  eject, mount, restart, check.
- Containers: run `nginx:alpine` with its own address and `curl` it.
- VMs (with nested KVM): create one from an ISO and one from a kernel,
  start, the serial console answers, shut down, delete.
- Updates: an upgradable package is shown and installed.

## 14. Later (what the owner asked for next)

- An app store for Container Manager: ready-made apps as Compose files
  (for example Jellyfin, Home Assistant, Nextcloud, and Frigate for
  camera recording), each with its own address.
- A core planner for VM Station: keep cores for VMs (systemd
  `AllowedCPUs=` for the server's own slices), pin each VM's virtual CPUs
  to its own cores (libvirt `vcpupin`), and show which core does what.
- VM Station: snapshots, Windows guests (UEFI, TPM, VirtIO drivers), USB
  devices, more CPUs per VM.
- Security: Let's Encrypt certificates (Caddy), two-step sign-in
  (TOTP), a firewall page (nftables) that blocks an address after
  failed sign-ins everywhere (SSH, SMB, the web admin).
- Disks: SMART health and warnings, scheduled checks.
- Backups of folders and settings to a volume or elsewhere (restic or
  borg).
- SMB 3 encryption and a Time Machine share; IPv6.

## 15. Where things are in this repository

| Path | What |
| --- | --- |
| `user/daemons/webadmind/ui/` | The browser code (section 2) |
| `user/daemons/webadmind/webadmind.c` | HTTP: listeners, parsing, limits, headers, host names, the page files, HTTP to HTTPS |
| `user/daemons/webadmind/api.c` | Sessions, setup, sign-in, pauses, `state`, `info`, `stats`, `log`, `shell`, `power`, the routes |
| `user/daemons/webadmind/settings.c` | `settings` (GET and every POST section), `users`, `export`, `import` |
| `user/daemons/webadmind/files.c` | `files`, `download`, `upload` |
| `user/daemons/webadmind/update.c` | `.sup` updates (SmolOS only) |
| `user/daemons/webadmind/cert.c` | The certificate and TLS |
| `user/daemons/webadmind/util.c` | Form parsing and JSON helpers |
| `user/daemons/common/plat.h`, `tools/daemon_host.c` | What the C servers ask of the system, and a Linux version of it for tests only (made-up numbers, passwords in plain text: never for real use) |
| `src/kernel/acc.c` | The folder rules |
| `tools/test_webadmin.py`, `tools/test_webadmin.sh` | The web admin's API and security tests |
| `tools/server_ui_check.js`, `storage_ui_check.js`, `vm_ui_check.js`, `web_pages_check.js` | The page checks in Chromium |
| `docs/STORAGE.md`, `docs/VM_STATION.md` | How Storage Manager, VM Station and Container Manager behave in SmolOS |
| `versions/server-v5.7/screenshots/` | How it looks |
