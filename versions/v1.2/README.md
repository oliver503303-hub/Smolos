# SmolOS v1.2 — Ubuntu Edition

v1.2 is a **kernel stability hardening release** on the Ubuntu line.
Same Ubuntu chrome, same ~30 apps, same disk layout as v1.1 — but the
kernel underneath is materially harder to wedge under long uptime,
flaky disks, NIC carrier transitions, and wayward kernel tasks.

## Headline changes

1. **Page-fault recovery for kernel-mode faults.** A kernel-mode fault
   used to unconditionally panic. v1.2 triages: a stack-overflow
   signature kills the offending kernel task and keeps the rest of
   the system alive; a generic kernel fault inside any non-critical
   kernel task (i.e. anything that isn't `idle` / `wm` / `pihole` /
   `piwd`) likewise terminates just that task. Kernel-mode NMI / `#DF`
   / `#MC` still panic — those genuinely aren't recoverable.

2. **Stack canaries.** Each kernel task's stack carries a 16-byte
   canary at its lowest address; the scheduler validates the canary
   on every context switch. A previously-silent kernel stack
   overflow now logs `[sched] STACK OVERFLOW in task '...'` and
   panics with a directed message, instead of corrupting whatever
   slot in `g_stack_pool` happened to live next to the offender.

3. **Growable kheap.** v1.1's bump heap was a fixed 8 MiB; running
   it dry was a `panic("kmalloc: heap exhausted")`. v1.2 makes the
   heap a chain of segments — when the primary fills, kmalloc
   requests another contiguous chunk from PMM (up to 1 MiB at a
   time) and keeps going. It only returns NULL when PMM is *itself*
   empty. App-launch leaks now degrade gracefully.

4. **Resilient kheap_init.** v1.1's `kheap_init` panicked if the PMM
   couldn't return 8 MiB of contiguous frames at boot. v1.2 takes
   whatever maximum-contiguous run it can get (down to a 1 MiB floor)
   and grows on demand later. Booting on a fragmented PMM bitmap
   (framebuffer in the middle, etc.) no longer kills the box.

5. **Kernel watchdog.** A new `kwd` kernel task samples the PIT IRQ
   counter every second. If IRQs stop arriving for 20 s the box
   reboots itself rather than waiting on an operator. Otherwise it
   logs `[kwd] kernel alive: uptime=…` every 30 s — useful when the
   framebuffer is wedged or the VM is headless and serial is the
   only signal you have.

6. **CPU memory protections enabled.** `cpu_init` now sets `CR0.WP`,
   `EFER.NXE`, and `CR4.SMEP` when CPUID advertises support, and
   reports SMAP availability. Kernel typos that touch read-only
   pages, jumps into userspace pages, and (eventually) data-page
   instruction fetches all become clean faults instead of silent
   corruption. SMAP is detected but deliberately not enforced —
   the syscall path reads user buffers directly and would need
   STAC/CLAC wrappers; that's a follow-up release.

7. **ATA timeout-with-abort.** Disk polling loops now have a
   wall-clock 5 s budget (2 s for IDENTIFY) wired off `pit_ticks()`.
   On timeout the driver issues a software reset on the controller
   so a stuck BSY bit doesn't poison the next caller. A genuinely
   hung disk no longer freezes whatever task touched the FS.

8. **virtio-net: link-state tracking + DHCP renewal.** v1.1 bound
   exactly once at boot and never noticed link transitions. v1.2
   tracks the link bit, drops the lease on link-down, restarts DHCP
   on link-up, and re-requests at the 50 %-of-lease mark (RFC 2131
   T1) so the box doesn't fall off the network on a long uptime.

9. **SmolFS dirty flag + fsck.** Superblock gains a `dirty` field set
   on mount and cleared by `sfs_sync_clean()` (called from
   `power_off` / `power_reboot`). On mount, if the dirty bit is
   still set we run a small fsck: validate every inode's
   `block_count`, `size`, name terminator, and block pointers, and
   clear any inode that fails. A bad shutdown can no longer brick
   the file table.

10. **Direct-serial panic.** `panic()` now writes its message to
    COM1 byte-by-byte via `outb` *before* touching kprintf or gfx,
    so even a panic caused by a corrupted printf path or a wedged
    framebuffer mapping still tells the operator what happened over
    serial. The framebuffer "purple screen of death" still renders
    when the gfx state is intact.

## What did NOT change vs v1.1

- Disk layout — superblock at LBA 2048, partition entry at MBR
  bytes 446..461, 16 MiB image. **v1.1 disks mount in v1.2 and
  vice versa.** The new SmolFS dirty/fsck_repairs fields land in
  superblock bytes that v1.1 left as `pad[]`, so a v1.1 binary on a
  v1.2 disk simply ignores them.
- Default username (`ubuntu`), Ubuntu chrome, app set, syscall
  surface.
- Build entry points — `make`, `make run`, `make run-img`,
  `make run-disk`, `make pihole` all behave the same way.
- Single-CPU 8259-PIC scheduler — v1.2 deliberately does NOT add
  LAPIC/IOAPIC. The hardening is targeted at the failure modes a
  Pi-hole-class single-core box actually hits, not at SMP.

## On-disk compat

Strict superset:

- A v1.1 image mounts under v1.2 cleanly (the new dirty/fsck_repairs
  superblock fields are zero, fsck does nothing).
- A v1.2 image mounts under v1.1 — v1.1 reads the old
  `mounted_count` field at the same offset and ignores everything
  after it, including the new fields.

## What does NOT yet work

- BIOS-only (no UEFI / OVMF).
- Single CPU core. v1.2 still uses the 8259 PIC and PIT only.
- Requires `virtio-net-pci` for networking — Proxmox/QEMU only path.
- ATA PIO still synchronous. v1.2 bounds the *time* the FS can stall
  any caller, but disk reads still happen on the calling task's
  thread. Moving to a worker task (or virtio-blk) is a follow-up.
- No TCP — ICMP and UDP only.
- SMAP detected but not enforced.

## Files in this folder

- `README.md`   — this file.
- `BUILD.md`    — build instructions, toolchain install, exact `make`
                  invocation. Self-contained.
- `proxmox.md`  — full Proxmox VM spec.
- `specs.md`    — minimum + recommended VM specs.
- `changes.md`  — itemised change list vs v1.1.
- `Makefile`    — frozen build pipeline copy.
- `src/`        — full kernel + boot source snapshot.
- `scripts/`    — frozen helper scripts (MBR partition stamp).
- `smolos-ubuntu-v1.2.iso`  — BIOS-bootable El-Torito ISO.
- `smolos-ubuntu-v1.2.img`  — raw bootable disk image (16 MiB, MBR-partitioned).
