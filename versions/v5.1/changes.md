# SmolOS v5.1 — changes

Three network services, each OFF until it is switched on, and the
kernel work they needed. Compared with v5.0.

## Web hosting (Control Panel > Web Hosting)

- `C:\www` is created with `README.txt` (what a site needs: an
  `index.html`, optional `404.html`, pictures and pages in sub-folders),
  `site.cfg`, a starter `index.html` and `404.html`.
- `site.cfg` holds the site name, port, home page, not-found page,
  folder listings on/off and the request log on/off; the web server
  reads it at every start. `site.cfg` itself is never served.
- The Web Hosting page switches the server on and off, edits the
  settings (Apply saves and restarts), opens `C:\www` in Explorer or
  `site.cfg` in Notepad and shows the request log
  (`C:\system\web.log`, rotated at 256 KiB). Terminal: `web`,
  `web restart`.
- Folders redirect to the slash form, show their home page or a
  listing; missing files get your `404.html` with status 404. Only GET
  and HEAD.
- Fixed: every restart of the web server leaked a task still blocked
  in `accept()` on the old listener. Listener ids now carry a
  generation (`tcp.c`), so a closed id stays dead.

## File sharing (Control Panel > File Sharing, `user/daemons/smbd`)

- SMB 2.0.2 and 2.1 on TCP port 445: negotiate (also the SMB1
  "please speak SMB2" negotiate), session setup, tree connect, create,
  close, read, write, flush, lock, query/set info, query directory,
  ioctl (pipe transceive, DFS referral refusal), echo, logoff,
  compound requests. The share list (`smbclient -L`, Windows Explorer)
  comes from a small srvsvc DCE/RPC service on IPC$ (NetrShareEnum,
  NetrShareGetInfo, NetrServerGetInfo).
- Logon: SPNEGO with NTLMSSP, NTLMv2 only. The NTLM MIC and the SPNEGO
  mechListMIC are verified (and answered). No guest, no anonymous, no
  LM or NTLMv1.
- A separate **sharing password** (8+ characters), set on the page; only
  its NT hash is stored, in `C:\system\smb\smb.cfg`. User name, share
  name, read-only and "require signed messages" (default on) are on
  the page too.
- Every message is signed with HMAC-SHA256; unsigned or badly signed
  requests are refused.
- `C:\system` is never visible or reachable (any letter case, any path
  form); `..`, streams (`:`) and wildcards in paths are refused.
- 3 failed logons end a connection, each failure is answered after
  2 s, and an address with 6 failures in 10 minutes is refused for 10
  minutes. Log: `C:\system\smb\smbd.log`.
- Tested with smbclient 4.19 (SMB2_02, SMB2_10, SMB3 max protocol; get,
  put of 1 MB files, mkdir, rename, delete, rmdir, allinfo, read-only
  mode) and with `tools/fuzz_smbd.py` (security checks plus ~3000
  random signed requests and 300 bad logons, under ASan/UBSan on the
  host and against SmolOS in QEMU).

## Remote shell (Control Panel > Remote Shell, `user/daemons/sshd`)

- SSH-2 on TCP port 22: curve25519-sha256 key exchange, ssh-ed25519
  host key, chacha20-poly1305@openssh.com, OpenSSH's strict KEX
  (Terrapin), re-keying on request. The cryptography is OpenSSH's own
  code, copied unchanged from the signed openssh-9.9p2 release into
  `lib/crypto/openssh` (list and checksums in `lib/crypto/README.txt`).
- Logins with the account password or an ed25519 key listed in
  `C:\system\ssh\authorized_keys`. An account without a password cannot
  log in over the network.
- A session gets the Terminal's commands (help, dir, cd, cat, cp,
  services, web, ps, kill, ...) with line editing, or runs one command
  (`ssh pc dir`). Programs that open desktop windows (`run`, `open`)
  are refused. No port forwarding, agent, X11 or SFTP.
- The page shows the host key fingerprint (the same value `ssh` shows
  the first time), the port, whether password logins are allowed, and
  sets or changes the account password (also the logon screen's).
- Same failure delays and address penalties as file sharing; logins
  time out after 60 s. Log: `C:\system\ssh\sshd.log`.
- Tested with OpenSSH 9.6: password and key logins, shell with a pty,
  exec, 20 KB of output, 31 client-initiated re-keys in one session,
  4 connections at once (the 5th and 6th refused), port forwarding and
  SFTP refused, host key fingerprint matching `ssh-keygen -l`; fuzzed
  before logon (400 connections, ASan/UBSan).

## Kernel

- **CSPRNG** (`rand.c`): OpenBSD's arc4random construction — ChaCha20
  with fast key erasure over a SHA-512 entropy pool (TSC jitter at
  boot, every interrupt's timing, RDRAND/RDSEED when present); re-stirred
  every ~1 MiB or 10 s. `SYS_GETRANDOM` for programs; the libc's
  `arc4random_buf`.
- **Passwords**: the account password record is PBKDF2-SHA256 with a
  random 16-byte salt and 50000 rounds (was FNV-1a 64); older records
  are upgraded at the next logon. `setup_set_password` creates the
  account on disks that never ran first-boot Setup.
- **Safe kills**: a process killed while its system call holds the
  file-system or window-manager lock is ended when the call returns
  (before, the lock stayed taken and the file system hung). Calls that
  hold no lock while waiting stay interruptible.
- **Daemons**: Network Services starts and stops `sshd`/`smbd`
  (`services_restart` after a settings change); `SYS_SVC_STATUS` gives
  each a status line. New system calls: `SYS_GETRANDOM`, `SYS_POLL`,
  `SYS_AUTH`, `SYS_SHELL`, `SYS_IDENTITY`, `SYS_SVC_STATUS` (65 in
  total). libc daemon mode (`smol_daemon`: output to the serial log).
- **Command shell** moved from the Terminal into `cmdshell.c`, shared
  by the Terminal and SSH sessions. New commands: `ps` (programs with
  pid, memory, uptime), `kill <pid>`, `whoami`, `hostname`, `web`.
- `ksnprintf` gained `-` (left-justify), string widths and `z`.
- Masked password prompts (`wm_prompt_password`), word-wrapped message
  boxes that size themselves.

## Fixes

- The Terminal was beige with black text bands (the sunken frame was
  painted over the black background); its lines ran past the right
  edge of the 600 px window. It is now 96 columns wide and clips when
  made smaller; CR LF text no longer shows "?".
- Control Panel: the 11th applet fell off the window; names that do not
  fit now wrap onto two lines.
- The web log formatter printed `%-15s` literally and shifted every
  later field.

## Tooling

- `tools/daemon_host.c`: the daemons' platform layer on POSIX, so
  sshd/smbd run on Linux under ASan against the real clients.
- `tools/fuzz_sshd.py`, `tools/fuzz_smbd.py`, `tools/test_crypto.c`
  (24 vector checks), `tools/fatput.py` (add files or an account to an
  image), `tools/ntpserver.py`, `user/progs/diskstress.c`.
- QEMU scripts: `qemu_web.txt`, `qemu_ssh.txt`, `qemu_share.txt`,
  `qemu_account.txt`, `qemu_kill.txt`. The driver retries its QMP
  connection so several VMs can run at once.
- Makefile: `USER_DAEMONS`, user-space crypto objects, kernel crypto
  objects; `version.h` is now a dependency of user programs (the DOS
  prompt kept printing the old version after a bump).

## Verified for this release

| Test                                   | Result |
| -------------------------------------- | ------ |
| `tools/test_crypto.c`                  | 24 checks, 0 failed |
| `tools/fuzz_netproto.c` (ASan/UBSan)   | 2 000 000 frames, 0 crashes |
| `tools/test_kheap.c` (ASan)            | OK |
| host sshd + OpenSSH 9.6, ASan          | all cases above, 0 sanitizer reports |
| host smbd + smbclient 4.19, ASan       | all cases above, 0 sanitizer reports |
| QEMU: smoke, libc (827 checks), proc, fs, net, web | pass |
| QEMU: installer CD + first boot (PBKDF2 record checked with Python's hashlib) | pass |
| QEMU: 8 GiB RAM libc run               | pass |
| QEMU: ssh, share (+ fuzz_smbd), account, kill (5 deferred kills) | pass |
| Pi-hole flavour builds, fits the 574 KiB CD window | 571 593 bytes |
