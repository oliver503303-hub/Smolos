# SmolOS v5.1 — Desktop Edition (classic-XP-style)

Three network services: **host a web site**, **share your files** with
Windows, macOS and Linux (SMB), and **log in remotely** (SSH). Each one
is OFF until you switch it on in Control Panel, asks for a password
before it lets anyone in, and slows down anyone who guesses. The SSH
cryptography is OpenSSH's own code, copied unchanged from the signed
9.9p2 release.

Headlines (full list in `changes.md`):

- **Web Hosting** (Control Panel): put pages in `C:\www`; its
  `README.txt` says what a site needs. Port, home page, not-found page,
  folder lists and a request log are set on the page or in
  `C:\www\site.cfg`.
- **File Sharing** (Control Panel): `\\SMOLOS-PC\C` over SMB 2.1 with
  NTLMv2 logons and every message signed; a separate sharing password;
  read-only if you like. `C:\system` (passwords, keys, settings) is
  never shared.
- **Remote Shell** (Control Panel): `ssh you@<address>` gives the
  Terminal's commands (curve25519, ed25519 host key, chacha20-poly1305,
  strict KEX). Account password or an ed25519 key in
  `C:\system\ssh\authorized_keys`. No forwarding of any kind.
- **Under the hood**: both servers are user programs
  (`user/daemons/`), so a bug in one ends that program, not SmolOS. The
  kernel has a ChaCha20 CSPRNG (was predictable without RDRAND),
  PBKDF2-SHA256 account passwords (was a fast hash; upgraded at the
  next logon), and process kills that wait for the file system instead
  of leaving it locked. The Terminal gained `ps` and `kill`.

## Files in this folder

| File                    | What                                                   |
| ----------------------- | ------------------------------------------------------ |
| `smolos-xp-v5.1.iso`    | Installer CD (El Torito, ~1.9 MiB): boot with an empty IDE disk attached |
| `smolos-xp-v5.1.img`    | 16 MiB raw disk image with SmolOS pre-installed (FAT32 C: with the starter folders, no account yet) |
| `src/`, `user/`, `lib/`, `include/`, `scripts/`, `tools/`, `iso_root/`, `assets/`, `Makefile` | frozen source snapshot |
| `BUILD.md`              | how to rebuild exactly these binaries                  |
| `proxmox.md`            | full VM spec + QEMU command lines                      |
| `specs.md`              | minimum / recommended VM specs                         |
| `changes.md`            | everything that changed vs v5.0, and what was tested   |
| `screenshots/`          | QEMU captures, host-side ssh/smbclient/curl transcripts, serial log excerpts |

## Try it

Boot `smolos-xp-v5.1.iso` with an empty disk to install (the first
start asks for your name and a password), or boot
`smolos-xp-v5.1.img` directly. Then open Control Panel.

**Web site**: Web Hosting > tick "Host this web site"; from another
computer open `http://<SmolOS address>/`. Edit `C:\www\index.html` in
Notepad; add pictures and pages next to it.

**Files**: File Sharing > "Set sharing password..." > tick "Share
drive C:". On Windows open `\\SMOLOS-PC\C` (or `\\<address>\C`) and log
on as your SmolOS user name with the sharing password; on Linux
`smbclient //<address>/C -U <user>`; on macOS Finder > Go > Connect to
Server > `smb://<address>/C`.

**Shell**: Remote Shell > (set the account password if the page says
it is not set) > tick "Allow remote logins". Then
`ssh <user>@<address>`; compare the fingerprint ssh shows with the one
on the page.

Under QEMU user networking, forward the ports to try it from the host:

```
-nic user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:18080-:80,hostfwd=tcp:127.0.0.1:10445-:445,hostfwd=tcp:127.0.0.1:10022-:22
curl http://127.0.0.1:18080/
smbclient //127.0.0.1/C -p 10445 -U <user>
ssh -p 10022 <user>@127.0.0.1
```

On a LAN (Proxmox bridge), the services answer on their normal ports
80, 445 and 22. Only switch on what you use.
