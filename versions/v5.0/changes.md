# SmolOS v5.0 — changes vs v4.2

Roadmap items 4 (file system) and 5 (TCP, sockets, HTTP server, NTP,
service switches), shipped together.

## Disk layout (v5.0)

| LBA | What |
| --- | --- |
| 0 | MBR: stage1, app pack location at 438/442, partition table |
| 4..67 | stage2 |
| 68.. | kernel (up to 574 KiB) |
| 2048..6143 | app pack (`apps.pak`, up to 2 MiB) |
| 6144..end | partition 1, type 0x0C, **FAT32** (32 reserved sectors, 2 FATs, root at cluster 2; 512 B clusters up to 64 MiB, 1 KiB to 256 MiB, 4 KiB above) |

The pack moved from behind SmolFS to LBA 2048 so the file system can
take the rest of the disk. `scripts/write_mbr_part.py` takes the type;
`tools/mkfs_fat32.py` formats and seeds the shipped image;
`tools/fatls.py` lists, extracts and checks a volume from the host.

## Kernel

- **`fat32.c`** (new, ~900 lines): mount, `fat_lookup/readdir/create/
  unlink/rename/read/write/truncate`, `fat_mkfs`. Long names (VFAT
  entries with checksum, `~N` aliases, lowercase flags), case-insensitive
  lookup, directory growth, `.`/`..`, timestamps from the RTC, a
  512-byte-aligned direct-mapped sector cache (write-through) for
  metadata, whole-sector runs straight to ATA for file data, a cluster
  cursor per open file so sequential I/O does not rewalk the chain.
- **`vfs.c`** (new): path normalisation (drive letter, both slashes,
  `.`/`..`, trailing spaces), a global table of 64 open handles with
  size propagation between handles on the same file, path operations,
  whole-file helpers, error codes matching the libc `errno`; one task
  lock around every operation. **`ramfs.c`** (new): the same API in
  memory, capped at 16 MiB, used when no disk is present.
- **`fs.c`** is now a thin facade over the VFS for the legacy `fs_*`
  callers (shell, kernel apps, ported user apps): names may be paths,
  `fs_list` lists the root with folders, `fs_find` serves the first
  4 KiB. `smolfs.c` and `tools/mkfs.smolfs`/`fsck.smolfs` are gone.
- **Processes** own a 32-entry fd table (files and sockets) and a
  working directory, inherited by children, closed at exit.
- **14 file syscalls** (`SYS_OPEN2 CLOSE PREAD PWRITE LSEEK STAT FSTAT
  MKDIR RMDIR UNLINK RENAME READDIR CHDIR GETCWD FTRUNCATE`).
- **Setup** writes partition type 0x0C, formats FAT32 with the kernel
  driver, seeds `VERSION.TXT welcome.txt motd.txt`, `Docs\*.TXT`,
  `Documents\notes.txt`, `www\index.html`, `system\setup.cfg`.
  The account settings moved to `C:\system\setup.cfg`.
- **Explorer** rewritten for folders; **Terminal** gained `cd pwd
  mkdir rmdir mv df`, streaming `cp`, quoted arguments, `netstat`,
  `services`, `ntp`, `ntpserver`; `run <prog>` and `open` take paths.
- **`tcp.c`** (new, ~600 lines): see README. `socket.c` (new): stream
  sockets over TCP connections/listeners, datagram sockets with a UDP
  port registry shared with kernel listeners (NTP), 11 syscalls
  (`SYS_SOCKET BIND LISTEN ACCEPT CONNECT SEND RECV SENDTO RECVFROM
  RESOLVE NETINFO`); `read`/`write` work on socket fds too.
- **`net_proto.c`**: hands TCP to `tcp_rx`, UDP to `udp_deliver`, and
  honours the ICMP echo switch (weak symbols, so the Pi-hole kernel with
  its own TCP still links).
- **`httpd.c`**, **`ntp.c`** (with `rtc_set_unix`), **`services.c`**,
  **`app_services.c`** (Control Panel applet): see README.
- Pi-hole flavour: built with `-Os` so it stays inside stage2's 574 KiB
  load window with the new file system; the network additions are
  desktop-only files.

## User space

- `user/libc/stdio.c`: `FILE` is a descriptor with a 4 KiB buffer
  (big reads/writes bypass it), `fseek/ftell/rewind` real, `fdopen`,
  `fileno`, `rename`, `remove` (files and empty folders).
- `user/libc/files.c` (new): `open/close/read/write/lseek/ftruncate/
  unlink/rmdir/chdir/getcwd/mkdir/stat/fstat/opendir/readdir/closedir`.
- `user/libc/net.c` (new): BSD sockets, `inet_aton/ntoa/addr`,
  `gethostbyname`, `smol_netinfo/smol_resolve`.
- New headers: `dirent.h fcntl.h sys/stat.h sys/socket.h netinet/in.h
  arpa/inet.h netdb.h`; `unistd.h`, `errno.h`, `smolos.h` extended.
- Programs: `tcpget`, `fetch`; `libctest` +380 checks (folders, 1 MiB
  file, seek/overwrite, dirent, cwd, long names).

## Tests

- `tools/qemu_fs.txt`: Terminal folders, `libctest` (827 checks), cat
  from a folder, Explorer navigation, Notepad from Explorer; the image
  is then checked from the host with `fatls.py --check` and the files
  the guest wrote are read back.
- `tools/qemu_net.txt` with `--nic "...hostfwd=tcp:127.0.0.1:18080-:80"`:
  closed port (curl rc 56), `services http on`, curl 200 / 404 / HEAD,
  `tcpget` from a host python server, `fetch` of a 2 MiB file (MD5
  checked from the host image), NTP against a host SNTP server
  (`[ntp] clock set ...`), the Services applet.
- Installer + first boot + login on a blank 32 MiB disk (28 MiB C:).
- Crash tests, desktop smoke and the 8 GiB libc run unchanged.
- `tools/fuzz_netproto.c` now includes `tcp.c`: 2 × 300 000 frames
  (100 000 TCP segments, half aimed at live connections), 0 crashes.

## Sizes

| | v4.2 | v5.0 |
| --- | --- | --- |
| desktop kernel | 322 KiB | 378 KiB |
| Pi-hole kernel | 558 KiB | 549 KiB (`-Os`) |
| app pack | 724 KiB (28) | 767 KiB (30 programs) |
| installer ISO | 1.42 MiB | 1.54 MiB |
