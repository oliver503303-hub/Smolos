# SmolOS v5.4 — Desktop Edition (classic-XP-style)

**User accounts.** Several accounts, each an Administrator or a
Standard user with its own folder `C:\Users\<name>` (Documents, Desktop,
Downloads); `C:\Users\Public` is shared. The Welcome screen lists the
accounts, Start > Log Off switches user, Control Panel > User Accounts
adds, removes and changes them. The kernel checks every file access
against the account's rights, for the desktop, the Terminal, programs,
SSH / sftp / scp and file sharing alike: a Standard user changes only
their own folder and never sees other people's folders or `C:\system`.
A computer set up with an older SmolOS keeps its account, which becomes
the first Administrator.

**A security check of the whole system** found and fixed a port-number
bypass, a way for any program to stop the computer, a small memory leak
into new windows, patterns that froze the SSH and file-sharing servers,
a damaged-disk hang, handle exhaustion, SYN floods and blind resets
(details in `changes.md`).

**Hosted web pages work in today's browsers**: module scripts, fonts and
more get the right content type, file names with `+` work, and the web
server answers many visitors at once. Checked with headless Chromium.

As before, every network server is OFF until you switch it on.

## Files in this folder

| File                    | What                                                   |
| ----------------------- | ------------------------------------------------------ |
| `smolos-xp-v5.4.iso`    | Installer CD (El Torito, ~2.5 MiB): boot with an empty IDE disk attached |
| `smolos-xp-v5.4.img`    | 16 MiB raw disk image with SmolOS pre-installed (FAT32 C:, no account yet) |
| `src/`, `user/`, `lib/`, `include/`, `scripts/`, `tools/`, `iso_root/`, `assets/`, `Makefile` | frozen source snapshot |
| `BUILD.md`              | how to rebuild exactly these binaries                  |
| `proxmox.md`            | full VM spec + QEMU command lines                      |
| `specs.md`              | minimum / recommended VM specs                         |
| `changes.md`            | everything that changed vs v5.3, and what was tested   |
| `screenshots/`          | QEMU captures: two accounts, a Standard user refused, User Accounts, web pages in Chromium |

## Try it

Boot `smolos-xp-v5.4.img` (or install from the ISO) and press Enter on
the Welcome screen. Control Panel > User Accounts: Add user (make one
Standard), Set password. Start > Log Off, then log on as the new
account: its Terminal starts in `C:\Users\<name>`, and
`type \system\users.cfg` or `dir \Users\<someone else>` say "access is
denied".
