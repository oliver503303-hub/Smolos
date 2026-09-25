# SmolOS Server v5.6

The second release on the **`server-vX.Y`** line. server-v5.5 ran on one
core and gave every program all the memory it might use at its start.
server-v5.6 runs on **up to 8 cores** and **manages memory** the way a
server should. Everything else works as in server-v5.5: set it up and
run it from a web browser (the DSM-like web admin), network services off
until an Administrator switches them on, the ACPI power button, the
QEMU guest agent, the serial console, update files.

What is new (details in `changes.md`):

- **Several cores.** Core 0 runs the kernel (disk, files, processes, the
  screen), core 1 the network (with 2 or more cores), and the programs
  and services get homes on the other cores by role. An idle core helps a
  busy one. Control Panel > Hardware & Power > Processor (or `cpu` in the
  Terminal) shows and sets it all: fewer cores, cores kept free for
  virtual machines, a program pinned to a core. With `cores=1` it behaves
  as v5.5.
- **Memory.** A disk cache in memory nobody uses (programs get it back
  the moment they need it); programs share their code and get memory
  when they touch it (the four network services start in 0.8 MiB instead
  of 3 MiB); `free()` gives memory back; asking for too much fails at
  once instead of later; and an **encrypted swap file** on a disk with
  room (each page sealed with ChaCha20-Poly1305 under a key made at every
  start, so backups carry nothing readable). Info Center > Memory.
- **Faster disk I/O**: 16 sectors a request and 4-byte transfers.

Tested on the released build: every Server suite at 1 and 4 cores and
the core suites at 2 and 8 (all pass), the scheduler suite at 1, 2, 4, 8
and 12 cores, two 30-minute soaks at 8 cores and 128 MiB under load (the second through the encrypted swap file: 347 384 pages out and 334 851 back in, none damaged), and the numbers in `changes.md`: with 2 or
more cores downloads run 8 to 40 times faster than in v5.5 and several
programs run side by side. Uploads are slower than in v5.5 because every
write is now really flushed (see `changes.md`).

## Files in this folder

| File                        | What                                                   |
| --------------------------- | ------------------------------------------------------ |
| `smolos-server-v5.6.img`    | 16 MiB raw disk, pre-installed, not set up yet (import it, make the disk bigger, start) |
| `smolos-server-v5.6.iso`    | installer CD (Setup)                                   |
| `smolos-server-v5.6.sup`    | update file for Control Panel > Update & Restore (a server-v5.5 updates to this) |
| `src/`, `user/`, `lib/`, `include/`, `scripts/`, `tools/`, `iso_root/`, `assets/`, `docs/`, `Makefile`, `STABILITY.md` | frozen source snapshot |
| `BUILD.md`                  | how to rebuild exactly these binaries                  |
| `proxmox.md`                | the VM in Proxmox (cores, memory, the swap file), QEMU command lines |
| `specs.md`                  | minimum / recommended VM specs                         |
| `changes.md`                | what changed, what was tested and measured, what does not work yet |
| `screenshots/`              | from the release test run: the web admin in Chromium (`ui-..`): Control Panel > Hardware & Power > Processor, Info Center (General, Memory), Resource Monitor with a graph per core, and every other page |

## Try it

```
qemu-system-x86_64 -drive format=raw,file=smolos-server-v5.6.img,if=ide -m 1024 -smp 4 \
    -nic user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:5000-:5000,hostfwd=tcp:127.0.0.1:5001-:5001
```

then open `http://127.0.0.1:5000` in a browser. On Proxmox: see
`proxmox.md` (import the image as an IDE disk, VirtIO network card, up to
8 cores).
