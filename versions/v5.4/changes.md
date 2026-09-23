# SmolOS v5.4 — changes

User accounts and permissions (item 4 of the owner's list), then a
security check of the whole system and hosted web pages that work in
real browsers. Compared with v5.3.

## Accounts

- **Several accounts** in `C:\system\users.cfg` (`src/kernel/users.c`,
  `users_db.c`): each an Administrator or a Standard user, a
  PBKDF2-SHA256 password record (50 000 rounds; accounts may have no
  password for the desktop, but network logins need one), an NT hash for
  file sharing ("sharing password", separate from the account
  password). The file ends with a CRC-32 line and is written as
  `users.new`, renamed into place, with the previous copy kept as
  `users.bak`: a file cut short by a crash is refused and the next copy
  used. Up to 16 accounts; user ids are never reused.
- **Upgrade**: the one account of v5.1–v5.3 (`setup.cfg`) becomes the
  first Administrator (a name v5.3 accepted but v5.4 does not is made
  valid and the change logged); its `C:\Documents` and `C:\Downloads`
  move into `C:\Users\<name>`, `C:\system\ssh\authorized_keys` into
  `C:\Users\<name>\.ssh`, and the old file-sharing password becomes its
  sharing password. Pre-v5.1 FNV password records are read and upgraded
  at the next logon.
- **No accounts yet** (the pre-installed image): one Administrator
  called `user` without a password, as before.
- **Homes**: `C:\Users\<name>` with Documents, Desktop and Downloads,
  made at the first logon; `C:\Users\Public` for everyone.
- **Welcome screen** (`logon.c`, now drawn by the window manager): one
  tile per account, Up/Down or a click picks one, a wrong password
  waits a second. **Log Off** (Start menu) ends the user's programs,
  closes every window and shows the Welcome screen again (`session.c`).
- **Control Panel > User Accounts** (`app_users.c`): add, remove (keep or
  delete the folder), change type, set password (your own needs the old
  one), sharing password; never the last Administrator or yourself.
- **Terminal**: starts in your folder; `whoami`, `users`; `ps` shows the
  owner of each process; `kill` only your own processes unless you are
  an Administrator; `write` says why it failed.

## Permissions (checked by the kernel)

- Every task has a user id (0 SYSTEM, 1 nobody, 1000+ accounts); a
  program runs as the user who started it, in their folder. `vfs.c`
  checks every open, stat, readdir, mkdir, unlink, rmdir and rename
  against `acc.c`'s rules, inside the VFS lock, so nothing goes around
  it.
- **Standard user**: reads everything outside other people's folders
  and `C:\system`; changes only their own folder and `C:\Users\Public`
  (and `C:\www` when Web Hosting allows "Standard users may edit the
  web site").
- **Administrator**: everything, except reading the account list,
  `setup.cfg`, the SMB password file and the private keys, and removing
  a home folder by hand (User Accounts does that). Readable by all:
  `C:\system\certs`.
- **Administrator-only actions**: switching network services, web
  hosting, file sharing and the remote shell, changing accounts, ports
  below 1024, turning the computer off or restarting it from a
  program, killing other users' processes.
- **Syscalls** (`include/smolos/abi.h`): `SYS_SETUSER` (65, SYSTEM
  only: the network services act as the logged-on account),
  `SYS_USERINFO` (66), `SYS_SHAREHASH` (67, SYSTEM only), `SYS_ACCESS`
  (68); `SYS_AUTH` is SYSTEM only (programs cannot guess passwords at
  PBKDF2 speed) and returns the account's id.

## Network services per account

- **SSH / sftp / scp** (`sshd`): each connection acts as its account;
  sftp and relative scp paths start in `C:\Users\<name>`; keys are read
  from that folder's `.ssh\authorized_keys`.
- **File sharing** (`smbd`): each account logs on with its own sharing
  password; every request runs as that account, including the delete
  that happens when a file is closed (checked up front now).
- **Browser**: downloads go to your own Downloads folder.

## Web hosting (both servers)

- **Content types from one table** (`include/smolos/mime.h`) shared by
  the kernel web server and `httpsd`. `.mjs` was sent as
  `application/octet-stream`, so browsers refused module scripts; fonts
  (`.woff`, `.woff2`, `.ttf`, `.otf`), `.map`, `.webmanifest`, `.avif`,
  video and audio types were missing. Text types say `charset=utf-8`.
- **The kernel web server** served one connection at a time, so a
  visitor who connected and sent nothing stalled everyone else for 5
  seconds per connection. It now serves up to 16 connections at once
  from one task without waiting on any of them, with HTTP/1.1
  keep-alive (up to 100 requests per connection); when all slots are
  busy and someone new is waiting, the connection that has waited
  longest for a request is closed. `+` in a path is no longer turned
  into a space (`c++.html` gave 404); `%00` in a path is refused; every
  response has `X-Content-Type-Options: nosniff` and
  `Cache-Control: no-cache`.
- **httpsd** allowed 6 connections per computer and dropped the 7th
  (a second browser on the same computer); now 12 per computer and 16
  in all, idle kept-alive connections make room, and when full new
  visitors wait in the listen queue instead of being dropped.
- The starter `index.html` / `404.html` and the built-in pages have a
  language and a viewport.

## Security check of the whole system

Found and fixed (each has a test that fails without the fix):

- **Ports below 1024 for anyone**: `SYS_BIND` checked the number before
  cutting it to 16 bits (port 65616 became 80).
- **Any program could stop the computer** on the RAM disk (CD boot):
  seek far into a file and write; the buffer doubling wrapped to 0 and
  looped forever holding the file-system lock. Seeks and truncates now
  end at 4 GiB - 1.
- **Old memory in new windows**: the part of a window's last memory page
  past its pixels was not cleared (up to 4 KiB of whatever was there).
- **Exponential wildcard matching** froze the SSH server (scp) or the
  file-sharing server (search patterns) on names like `*a*a*a*a*b`
  against a long file name: both linear now.
- **Handles**: per process 32 → 128, open files 64 → 256, sockets
  32 → 64, TCP connections 32 → 64. sftp allows 12 open files per
  connection (was 32), smbd 16 per connection and 48 in all; one user
  could take every handle of the server before.
- **Login slots**: sshd and smbd keep at most 3 connections per address
  that have not logged in yet (a newer one replaces its oldest).
- **SYN floods** could fill the TCP table with half-open connections:
  now 16 per listener and 32 in all; one older than a second makes room.
  **Blind resets**: only a reset at exactly the next expected sequence
  number ends a connection (RFC 5961); others draw a challenge ACK.
- **Browser "Always trust"** made the server's certificate a trust
  anchor for every site and every user (a self-signed certificate that
  says it is a CA could then vouch for any site). It is now a pin of
  that one certificate for that one host name, per user
  (`C:\Users\<name>\.browser\<host>.pin`; `about:certificates` lists
  them). Certificates that v5.2 / v5.3 saved into `C:\system\certs`
  remain authorities until deleted.
- **Damaged disks**: a folder whose cluster chain loops back without an
  end marker hung every scan of it. Folders stop at 65 536 entries (the
  FAT limit), and listing a folder now continues from the previous
  entry instead of rescanning (listings were quadratic).
- **Kernel stack**: path normalisation used 16 KiB of the 32 KiB stack;
  now about 0.5 KiB.
- Kernel tasks get their user id before they can run.

Checked and found sound: pointer and length checks of every syscall,
the ELF loader, the random number generator, the network parsers
(still fuzzed), the FAT32 driver's cluster range checks, the account
rules against alternate spellings (case, 8.3 names, dots, spaces).

## Pi-hole edition

Not part of this release folder, built from the same tree:

- Its admin page (port 80) was never delivered: its TCP refused every
  full-size segment, so any reply over 1380 bytes went out as headers
  only. Fixed.
- No fixed default password any more (`pihole` let every device on the
  LAN change the settings, DHCP server included): the first start makes
  a random password and shows it on the console. Forms posted from other
  sites (Origin / Referer) and foreign host names (DNS rebinding) are
  refused. The page fits a phone.
- Kernel 572 713 bytes (limit 587 776).

## Verified for this release

| Test | Result |
| ---- | ------ |
| `tools/run_regression.sh` — 19 QEMU suites (smoke libc proc fs kill mem8g install users net web https webpages pihole ssh sftp share account browser browser2) | 19 / 19 PASS |
| QEMU `users` (new): two accounts, Standard-user refusals, Log Off, wrong password, Administrator, User Accounts | PASS |
| QEMU `webpages` (new): headless Chromium against both web servers | 84 / 84 checks |
| QEMU `pihole` (new): the Pi-hole admin page with curl and Chromium | 11 / 11 checks |
| `tools/test_access.c` — the permission rules, 931 fixed + 4 000 000 random checks vs a reference | 0 failed |
| `tools/test_users.c` — users.cfg parser, 959 table checks, 3 000 000 mutated files vs a reference parser, 4 planted bugs caught | 0 failed |
| `tools/test_sftp.sh` — real OpenSSH sftp / scp / scp -O, two accounts (ASan/UBSan) | 107 / 107 |
| `tools/test_smb.sh` (new) — real smbclient, three accounts, `fuzz_smbd.py` as a Standard user, 2000 rounds (ASan/UBSan) | 50 / 50 |
| `tools/fuzz_xfer.c` — sftp / scp, 2 000 000 iterations, half as a Standard user | no crash, no other user's file touched |
| `tools/fuzz_fat32.c` (new) — damaged FAT32 volumes | 20 000 rounds, 0 hangs |
| `tools/fuzz_netproto.c` — 2 000 000 frames + SYN flood / reset checks | 0 crashes |
| `tools/test_browser.sh` — browser code, incl. pins (ASan/UBSan) | 88 / 88 |
| Pi-hole build size | 572 713 ≤ 587 776 bytes |

Kernel 485 KiB, ISO 2.5 MiB, disk image 16 MiB.
