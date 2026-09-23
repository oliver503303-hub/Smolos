# SmolOS v5.3 — Desktop Edition (classic-XP-style)

**Copy files over SSH.** With Remote Shell switched on (Control Panel >
Remote Shell), other computers can copy files to and from SmolOS with
the ordinary OpenSSH tools: `sftp` (browse, put, get, rename, delete,
resume), `scp` (also `scp -r` for folders) and the classic `scp -O` for
old clients. It uses the same login as the remote shell (the account
password or a key in `C:\system\ssh\authorized_keys`) and, like file
sharing, never reaches `C:\system`. As before, every server is OFF
until you switch it on.

Also fixed (full list in `changes.md`): fast downloads over a slow
network no longer end the connection, and a rare start-up race that
could lose a folder a service had just created.

## Files in this folder

| File                    | What                                                   |
| ----------------------- | ------------------------------------------------------ |
| `smolos-xp-v5.3.iso`    | Installer CD (El Torito, ~2.5 MiB): boot with an empty IDE disk attached |
| `smolos-xp-v5.3.img`    | 16 MiB raw disk image with SmolOS pre-installed (FAT32 C: with the starter folders, no account yet) |
| `src/`, `user/`, `lib/`, `include/`, `scripts/`, `tools/`, `iso_root/`, `assets/`, `Makefile` | frozen source snapshot |
| `BUILD.md`              | how to rebuild exactly these binaries                  |
| `proxmox.md`            | full VM spec + QEMU command lines                      |
| `specs.md`              | minimum / recommended VM specs                         |
| `changes.md`            | everything that changed vs v5.2, and what was tested   |
| `screenshots/`          | QEMU captures of SFTP / scp against SmolOS             |

## Try it

Boot `smolos-xp-v5.3.img` (or install from the ISO), set an account
password in Control Panel > Remote Shell and tick "Allow remote
logins". Then from another computer:

```
sftp you@<SmolOS address>          # ls, cd, put, get, mkdir, rename, rm, reput, reget, df
scp photo.jpg you@<SmolOS address>:/Documents/
scp -r you@<SmolOS address>:/www ./site-backup
scp -O file.txt you@<SmolOS address>:/     # the classic protocol
```

Under QEMU user networking, forward port 22 (`hostfwd=tcp:127.0.0.1:10022-:22`)
and use `sftp -P 10022` / `scp -P 10022` against `127.0.0.1`.
