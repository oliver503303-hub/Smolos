# SmolOS v5.3 — changes

File transfer over SSH (item 3 of the v5.2 list). Compared with v5.2.

## SFTP (`user/daemons/sshd/sftp.c`)

- The `sftp` subsystem, protocol version 3 (what OpenSSH's `sftp` and,
  since OpenSSH 9.0, `scp` speak). Reading and writing files at any
  offset, append, create, truncate, exclusive create; folder listings
  (`ls -l` style long names), stat, mkdir, rmdir, remove, rename;
  `setstat` of the size (so `reput` / `reget` resume works).
  Permissions and times are accepted and ignored (FAT has neither Unix
  modes nor settable times here); there are no symbolic links.
- OpenSSH extensions: `posix-rename` (replaces the target),
  `statvfs` (`df`), `limits` (tells the client the 32 KiB read/write
  size), `expand-path` (`~` is `C:\`).
- Up to 32 open files / folders per session.

## Classic scp (`user/daemons/sshd/scp.c`)

- `scp -t` (receive) and `scp -f` (send), with `-r` (folders), `-p`
  (times are sent, received ones ignored), `-d`. This is what `scp -O`
  and scp clients older than OpenSSH 9.0 use.
- A `*` or `?` in the last part of a path to send matches names in its
  folder (the job a Unix shell does for scp).
- Names sent by the client cannot contain folders or `..`; a failure on
  one file is reported and the transfer goes on, as scp expects.

## Both

- Same login as the remote shell (account password or a key in
  `C:\system\ssh\authorized_keys`), one session per connection.
- Paths: `/` is `C:\`; `\` and `/` both separate; `.` and `..` are
  resolved by name and never go above `C:\`; `C:` in front is accepted.
  **`C:\system` is never listed and cannot be read, written, renamed
  into or out of** (as with file sharing). Names FAT cannot hold
  (`"*?<>|:`, control characters, trailing dot or space) are refused.
- Flow control: the subsystem gets a 128 KiB window that reopens only
  as requests are used, and replies wait while the channel or network
  buffers are full.
- Transfers are logged in `C:\system\ssh\sshd.log` (what was written,
  read, made, removed, renamed; scp totals).
- Control Panel > Remote Shell says "Shell and file copies (sftp, scp)
  from another computer."; sshd reports its version from
  `include/smolos/version.h` (it said 5.1 before).

## Fixes

- **A download could end the connection.** OpenSSH gives a 2 MiB window;
  over QEMU's slower user network the encrypted output grew past sshd's
  1 MiB limit and the client was dropped for "not reading". File
  transfer now also waits while more than 256 KiB is queued for the
  network. Found by the QEMU test; `tools/daemon_host.c` gained
  `SMOL_SLOW_SEND` so the host tests reproduce a slow network.
- **A folder made at start-up could vanish** (kernel, `vfs.c`). About
  one boot in twenty under load, switching SSH on ended with "cannot
  save the host key": `C:\system\ssh` had been made and then lost, with
  its clusters unallocated. `vfs_free_bytes()` / `vfs_total_bytes()`
  used the FAT32 driver without the VFS lock; the first free-space
  query after boot reads the whole FAT through the sector cache and
  could swap out a sector another task was changing, which then wrote
  the wrong data back. Every new program asks for the disk size
  (libsmol's `fs_uses_disk()`), so a service starting while the
  Terminal saved `services.cfg` could hit it. Both now take the lock.
  FAT32 also logs when a create fails for lack of a free cluster or
  directory slot, and sshd logs when it cannot make `C:\system\ssh`.

## Tooling

- `tools/test_sftp.sh`: builds the host sshd with ASan/UBSan and runs
  OpenSSH's sftp, scp and scp -O against it (key and password logins,
  a slow-network pass): 64 checks.
- `tools/fuzz_xfer.c`: in-process fuzzer for sftp.c and scp.c
  (dictionary of path tricks, handles from earlier replies, mutations,
  random output room; checks reply framing and that
  `C:\system\canary.txt` is never read, listed or changed).
- `tools/qemu_sftp.txt` + suite `sftp` in `tools/run_regression.sh`:
  sftp / scp / scp -O against SmolOS in QEMU, refusals for `C:\system`,
  and the copied files checked on the disk image afterwards.
- `HANDOFF.md` (repository root): what is left (items 4 and 5) and how
  to continue.

## Verified for this release

| Test                                   | Result |
| -------------------------------------- | ------ |
| `tools/test_sftp.sh`: OpenSSH 9.6 sftp / scp / scp -O against the host sshd (ASan/UBSan): 5 MB transfers by SHA-256, empty and 1-byte files, names with spaces, resume (reput/reget), recursive copies, wildcards, 15 refusals for `C:\system` and paths that climb out, slow-network pass | 64 checks, 0 failed, 0 sanitizer reports |
| `tools/fuzz_xfer.c` (ASan/UBSan), 4 seeds | 2 000 000 iterations, 0 reports, `C:\system` untouched; 99 % line coverage of sftp.c, 96 % of scp.c |
| `tools/fuzz_sshd.py` against the new sshd (ASan) | 3 000 connections, 0 reports |
| The slow-network check without the fix | fails (4 checks), as it should; passes with it |
| QEMU sftp: sftp batch (put/get/-r/rename/df), scp and scp -O both ways, 6 refusals, files compared on the disk image | pass |
| QEMU: the vanishing-folder race, 6 VMs at a time | reproduced 1 in 18 and 1 in 30 before the fix; 42 of 42 boots clean after |
| All 16 suites of `tools/run_regression.sh` (smoke, libc 827 checks, proc, fs, kill, mem8g, install, net, web, https, ssh, sftp, share, account, browser, browser2) | 16 PASS, 0 FAIL |
| Release image rebuilt with the final changelog text: smoke, install, ssh, sftp again | pass |
| `tools/test_browser.sh` (browser code unchanged since v5.2) | 83 checks, 0 failed (v5.2 run) |
| Pi-hole flavour builds, fits the 574 KiB CD window | 572 009 bytes |
