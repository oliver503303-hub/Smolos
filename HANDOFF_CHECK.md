# Check everything: handoff from the server-v5.7 session

This file is for the next AI session. The owner will say something like
"read HANDOFF_CHECK.md and check everything". Do that: go through
section 4 in order, run what it says, compare with what it expects, and
report plainly what passed, what failed and what you could not run.
Fix only what is broken, and keep to the owner's rules (section 1).

Read also: `HANDOFF.md` (what is left to do), `NOTES_FROM_LAST_AI.md`
(how the code is organised, one addendum per release; "server-v5.7
addendum"), `STABILITY.md` (the rules the kernel follows; "v5.7 — disks,
exFAT, the write cache and Intel VT-x"), `docs/STORAGE.md` (disks,
volumes, the cache) and `docs/VM_STATION.md` (VM Station and Container
Manager, Intel and AMD).

## 1. The owner's rules (do not break them)

- Work only on the **Server Edition** (the DSM-style one, built with
  `make BUILD=build-server SERVER=1`). The Desktop Edition is frozen at
  v5.5 and Pi-hole at pihole-v2.0: don't test, fix or change them.
  Shared files carry Server-only code under `#ifdef SERVER_BUILD` (or it
  is harmless with one core). They must still build (check it).
- Never work on the Pi-hole edition or bring it up.
- Network services are OFF by default; the ICMP ping answer stays on.
- Crypto only from proven sources; never edit `lib/crypto/openssh`,
  `lib/bearssl` or `lib/stb`.
- `/etc/ssl/certs` and `/usr/local/share/ca-certificates` in the sandbox
  hold TLS-intercepting proxy CAs. The only CA list is
  `lib/certs/cacert.pem`. `/root/.ccr/ca-bundle.crt` may be used by
  host-side test tools only, never copied into the repo or an image.
- Don't add Start-menu rows.
- File system: nothing outside `vfs.c` calls `fat_*` or `exfat_*`
  (`srv_vol.c`, the volume layer, is called by `vfs.c` under `vlock()`
  and calls them there).
- Plain, simple English in docs and in the web admin.
- With one core (`cpu set cores=1`) the server must behave as v5.5.
- Test properly and say plainly what was tested and what does not work.
- Every kernel must stay at most 587 776 bytes as stored (`kernel.bin`,
  LZ4-compressed; stage2's window); `apps.pak` at most 2 097 152 bytes.
- Never change the folders in `versions/` except by adding a new one.

## 2. What the last session did

On branch `claude/server-edition-review-1thnl2` (pull request
oliver503303-hub/Smolos#58), the owner's request: "make it bootable with
sata, and be able to add different drives, also make ram cache and make
it exfat, make room for new features ... make it able to run intel pls,
Also fix the bugs". Released as `versions/server-v5.7`
(`versions/server-v5.7/changes.md` lists it all with the test results):

1. **SATA** (`srv_ahci.c`) and a block layer (`srv_bdev.c`): the server
   starts from and installs to IDE or SATA disks (pc and q35 machines);
   48-bit addresses (disks up to 2 TiB).
2. **More disks as volumes** (`srv_vol.c`) at `C:\Volumes\<name>`,
   Storage Manager's Volumes and Disks, `volume`, `df`, `SYS_VOL_SPACE`.
3. **exFAT** (`srv_exfat.c`): added disks, C: on new servers, Convert C:
   to exFAT (`vfs_grow.c`) for servers already set up.
4. **The write cache** (`srv_bcache.c` write-back for exFAT volumes) with
   ordered flushes and a check at the next start after a power cut.
5. **Room**: the app pack LZ4-compressed (866 KiB of its region free).
6. **Intel VT-x** for VM Station (`srv_vmx.c`), tested under Bochs
   (`tools/bochs_drive.py`, `tools/bochs_vmtiny.txt`,
   `tools/bochs_alpine.py`).
7. **Bugs**: the code review's fixes to VM Station, Container Manager, the
   web admin and `fetch`; a VM's big disk deleted without freezing the
   server; the shell dropping words past the 11th; a disk forgetting SET
   MULTIPLE after the CD probe; the TCP receive window (uploads over 4
   times faster at one core).

What the last session measured (QEMU 8.2 without KVM on a 4-core host):
see the "Verified for this release" table in
`versions/server-v5.7/changes.md`.

## 3. How to build and test

```sh
# the Server Edition (host gcc is fine; no cross compiler)
make BUILD=build-server SERVER=1 CC=gcc LD=ld OBJCOPY=objcopy NM=nm -j4
# for a release always from clean: rm -rf build-server first

SMP=4 bash tools/run_regression.sh OUT            # every Server suite, each VM with 4 cores (about 25 min)
SMP=1 bash tools/run_regression.sh OUT            # the same with one core (v5.5 behaviour)
bash tools/run_regression.sh OUT vmstation containers   # VM Station, Container Manager (about 40 min)
bash tools/test_exfat.sh OUT                      # the exFAT driver on the host (about 10 min)
python3 tools/bochs_drive.py build-server/smolos-5.7-server.img OUT --script tools/bochs_vmtiny.txt   # Intel VT-x
python3 tools/bochs_drive.py build-server/smolos-5.7-server.img OUT --cpu ryzen --script tools/bochs_vmtiny_amd.txt   # Bochs's AMD-V
python3 tools/bochs_alpine.py build-server/smolos-5.7-server.img OUT                                  # Alpine on VT-x
```

Run the timing-sensitive suites (`srvsmp`, `srvnet`) on a quiet host:
the last session saw both fail while Bochs and sanitizer builds ran next
to them (18 000 core-to-core moves took 12.5 s instead of 3.6 s) and
pass again on their own.

Needs: `qemu-system-x86_64`, Python 3 with Pillow, `curl`, `openssl`,
`smbclient`, `ssh` + `sshpass`, Node with Playwright (Chromium),
`exfatprogs` (`mkfs.exfat`, `fsck.exfat`), Bochs 2.7 (`bochs`,
`bochsbios`, `vgabios`) for the Intel tests. The VM tests use QEMU's
`-cpu EPYC` (AMD SVM with nested paging, emulated by TCG); they download
Alpine Linux 3.24.2's netboot files once into `tools/.cache/alpine`
(pinned SHA-256, never committed).

## 4. What to check, in this order

1. **The build.** From clean. Expect no warnings except one `RWX LOAD
   segment` from `ld`; `kernel.bin` at most 587 776 bytes (the last
   session's: 545 915); `apps.pak` at most 2 097 152 bytes (1 210 224).
   The Desktop (`make`) and Pi-hole (`make PIHOLE=1`) builds, each in a
   folder of its own, must still build (two old unused-variable warnings
   in `proc.c` and `task.c` are theirs).
2. **Nothing but the Server Edition changed.** Diff against the pull
   request's base and read every change to a shared file (`src/kernel/*.c`
   without the `srv_` prefix, `user/`, `lib/`): it must be under `#ifdef
   SERVER_BUILD` or be harmless with one core. The Desktop and Pi-hole
   release folders in `versions/` must not change at all.
3. **The full runs.** `SMP=4` and `SMP=1` `tools/run_regression.sh`:
   every suite PASS (16 of them, with `sata`, `volumes` and `wcache`).
   Look at `OUT/server/ui-31-storage-manager.png` and the other
   screenshots.
4. **Storage by hand.** A server with more disks (SATA and IDE), a volume
   made in Storage Manager, files copied between C: and it, an eject, a
   restart; `volume check`; a power cut (QEMU killed) while writing, then
   the next start's check. The disks read on the host with `fsck.exfat`.
5. **VM Station on Intel.** No real Intel processor has run `srv_vmx.c`.
   If the sandbox has KVM on an Intel host, try it (`-cpu host`,
   `kvm_intel nested=1`); otherwise the Bochs runs above. See section 5
   for what Bochs cannot test.
6. **Security review of the new code.** Disks and volumes are untrusted
   input: `srv_exfat.c` (every length, cluster number and name read from
   a volume), `srv_vol.c` (partition tables, labels), `srv_ahci.c` (what
   the adapter reports). `tools/test_exfat.c`'s fuzz mode damages
   volumes; read the checks it relies on. `srv_vmx.c`: every exit
   reason a guest can cause, the MSR bitmap and areas, the CR0/CR4
   shadows, the I/O path, and that the host's state (GDT, IDT, CR4, the
   feature-control MSR) is right after each exit.
7. **The docs.** Plain English, and true: `versions/server-v5.7/*.md`,
   `docs/STORAGE.md`, `docs/VM_STATION.md`, the web admin's Help and
   Storage Manager's texts.

## 5. Known limits and open items

- VM Station on Intel: tested under Bochs 2.7 only. Bochs never ends a
  guest that spins with interrupts off (on AMD-V or VT-x: it keeps the
  host's interrupt mask at a VM entry that leaves IF clear), so that test
  guest runs under QEMU (AMD) only; its AMD-V also mishandles the CR0 and
  triple-fault guests (`tools/bochs_vmtiny_amd.txt` says how).
- Disks: SCSI and VirtIO Block are not driven (Proxmox gives new disks
  SCSI unless told otherwise); MBR only (2 TiB); 512-byte sectors only;
  no hot-plug (eject first, or shut down).
- The write cache can lose the last few seconds of writes at a power cut
  (never a volume: the next start checks and repairs it).
- Convert C: to exFAT copies C: through the end of the disk: C: may hold
  at most 256 MiB of files, and 64 MiB must be free after it.
- A program's page faults are dealt with on core 0 (as in v5.6).
- VM Station: 64-bit Linux started directly (no BIOS, UEFI, ISO or
  Windows); one CPU per VM; serial console only; no snapshots.
- Container Manager: one port and one variable per container; no
  volumes, networks, compose files, registry passwords or limits.
- Not tested on a real Proxmox host or with KVM.

## 6. Where things are

| What | Where |
| --- | --- |
| disks, SATA | `src/kernel/srv_bdev.c`, `srv_bdev.h`, `srv_ahci.c`, `ata.c` (48-bit), `kernel.h` (`sysdisk_*`) |
| volumes, `C:\Volumes` | `src/kernel/srv_vol.c`, `srv_vol.h`, `vfs.c`, `acc.c` |
| exFAT | `src/kernel/srv_exfat.c`, `exfat.h`; `tools/test_exfat.c`, `tools/test_exfat.sh`, `tools/exfat.py` |
| the write cache | `src/kernel/srv_bcache.c`, `srv_mem.c` (`cache`, `memory.cfg`) |
| C: grow and convert | `src/kernel/vfs_grow.c`, `setup.c` |
| cores, memory (v5.6) | `srv_smp.c`, `task.c`, `srv_cpu.c`, `srv_mm.c`, `srv_swap.c`, `pak.c` |
| VM Station, Container Manager | `srv_vm.c`, `srv_vmx.c` (Intel), `srv_vm_dev.c`, `srv_vm_tiny.h`, `srv_ct_ovl.h`, `srv_sha256.c` |
| the web admin | `user/daemons/webadmind/` (`ui/apps.js`: Storage Manager, VM Station, Container Manager; `settings.c`: the disk, volume and cache sections) |
| tests | `tools/run_regression.sh`, `tools/test_srv.py`, `tools/test_sata.py`, `tools/test_volumes.py`, `tools/test_wcache.py`, `tools/test_grow.py`, `tools/test_vm.py`, `tools/test_vmstation.py`, `tools/test_containers.py`, `tools/bochs_drive.py`, `tools/bochs_alpine.py` |
| the release | `versions/server-v5.7/` |
