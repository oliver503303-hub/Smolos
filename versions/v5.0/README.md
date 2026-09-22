# SmolOS v5.0 — Desktop Edition (classic-XP-style)

Roadmap items 4 and 5 together: **a real file system** and **a real
network**. SmolOS now keeps its files on a FAT32 volume any other
system can read, and speaks TCP: programs open sockets, a web server
serves the disk, an NTP client sets the clock. Every network service is
off until it is switched on in Control Panel.

Headlines (full list in `changes.md`):

- **FAT32 on the disk** (`src/kernel/fat32.c`): folders, long names,
  files of any size, timestamps; the volume is partition 1 (type 0x0C)
  from 3 MiB to the end of the disk, so a bigger disk means a bigger
  C:. `tools/fat32.py` is an independent host implementation used to
  seed the shipped image and to verify what the kernel wrote.
- **A VFS** (`vfs.c`): `C:\folder\file`, `\folder\file`, `/folder/file`
  and relative paths with `..`; open handles, per-process working
  directory, 14 file syscalls; a RAM disk (`ramfs.c`) when no disk is
  attached.
- **Programs get real files**: `fopen/fread/fwrite/fseek` on descriptors
  with 4 KiB buffering, `opendir/readdir`, `stat`, `mkdir`, `rename`,
  `chdir/getcwd`. The libc self-test grew to 827 checks, including a
  1 MiB file written in odd chunks and read back.
- **Explorer browses folders** (Up, New Folder, Rename, Delete, Views);
  the Terminal has `cd pwd ls mkdir rmdir mv cp rm df`; Setup
  partitions and formats FAT32 and seeds `Documents`, `Docs`, `www`,
  `system`.
- **TCP** (`tcp.c`): full state machine, active and passive opens, 8 KiB
  buffers, retransmission with back-off, RST on closed ports, TIME_WAIT.
  Fuzzed under ASan/UBSan with 100 000 TCP segments aimed at live
  connections: 0 crashes.
- **Sockets** (`socket.c` + 11 syscalls + `<sys/socket.h>`,
  `<netinet/in.h>`, `<arpa/inet.h>`, `<netdb.h>`): stream and datagram,
  blocking accept/connect/send/recv, `gethostbyname` through the
  kernel's DNS client. `run tcpget host port /path`, `run fetch
  http://host/file C:\Documents\file` (a 2 MiB download checked by MD5).
- **Web server** (`httpd.c`): GET/HEAD, `C:\www`, content types,
  index.html, 404; tested from the host with curl through QEMU's port
  forward.
- **NTP client** (`ntp.c`): sets the CMOS clock from the configured
  server, hourly, or on "Sync now".
- **Network Services** (Control Panel > Services, `services.c`): switches
  for ping reply (on), web server (off), time sync (off), file sharing
  and remote shell (listed, not yet included); saved in
  `C:\system\services.cfg`. `services`, `netstat`, `ntp sync` in the
  Terminal.
- v4.2 (any amount of memory) is included; see `versions/v4.2/`.

## Files in this folder

| File                    | What                                                   |
| ----------------------- | ------------------------------------------------------ |
| `smolos-xp-v5.0.iso`    | Installer CD (El Torito, ~1.6 MiB): boot with an empty IDE disk attached |
| `smolos-xp-v5.0.img`    | 16 MiB raw disk image with SmolOS pre-installed (FAT32 C: with the starter folders) |
| `src/`, `user/`, `include/`, `scripts/`, `tools/`, `iso_root/`, `assets/`, `Makefile` | frozen source snapshot |
| `BUILD.md`              | how to rebuild exactly these binaries                  |
| `proxmox.md`            | full VM spec + QEMU command lines                      |
| `specs.md`              | minimum / recommended VM specs                         |
| `changes.md`            | everything that changed vs v4.2                        |
| `screenshots/`          | QEMU captures, serial logs and the host-side curl transcript |

## Try it

Boot `smolos-xp-v5.0.img`, log in, open **Terminal**:

```
ls                                  mkdir Projects
cd Projects                         write hello.txt Hello there
run libctest                        run cat -n \Docs\VERSION.TXT
services                            services http on
netstat                             run tcpget 10.0.2.2 8000 /
services ntpserver 10.0.2.2:1123    services ntp on
```

From the host, with `-nic user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:18080-:80`:
`curl http://127.0.0.1:18080/` returns `C:\www\index.html` once the web
server is on. Reading the disk image on Linux: `mount -o loop,offset=$((6144*512)) smolos-xp-v5.0.img /mnt`.
