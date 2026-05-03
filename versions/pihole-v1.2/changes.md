# SmolOS Pi-hole Edition v1.2 — changes vs pihole-v1.1

A kernel-stability rollup. **No DNS responder, no blocklist, no
on-disk layout changes.** v1.2 is the same Pi-hole sinkhole as
pihole-v1.1, with the kernel hardening from
[Ubuntu v1.2](../v1.2/changes.md) baked in (same source tree, just
built with `PIHOLE=1`).

## Files that changed (vs pihole-v1.1)

The deltas live entirely in the shared kernel sources. None of the
Pi-hole-specific files (`pihole.c`, `pihole.h`,
`pihole_blocklist.h`, `scripts/gen_blocklist.py`) are touched.

| File                          | Change                                                |
| ----------------------------- | ----------------------------------------------------- |
| `src/kernel/cpu.c`            | Enable CR0.WP / EFER.NXE / CR4.SMEP, detect SMAP      |
| `src/kernel/isr.c`            | Page-fault triage; non-critical kernel-task kill path |
| `src/kernel/task.c`           | Stack canaries; `task_kill_current`; `task_addr_is_stack_overflow` |
| `src/kernel/mem.c`            | Multi-segment growable kheap; resilient `kheap_init`  |
| `src/kernel/kwatchdog.c`      | NEW — kernel-level watchdog task (`kwd`)              |
| `src/kernel/kernel.c`         | Spawn `kwd` after `idle`                              |
| `src/kernel/pit.c`            | Expose `pit_irq_count()`                              |
| `src/kernel/ata.c`            | Wall-clock 5 s ATA poll bound + SRST abort            |
| `src/kernel/net_proto.c`      | Link-state tracking; DHCP RFC 2131 T1 renew           |
| `src/kernel/smolfs.c`         | Dirty flag in superblock + fsck-on-mount              |
| `src/kernel/power.c`          | Call `sfs_sync_clean` before reset/shutdown           |
| `src/kernel/panic.c`          | Direct-serial panic mirror (raw `outb` before kprintf) |
| `src/kernel/kernel.h`         | Prototypes for the new symbols                        |

`src/boot/*.asm` is byte-for-byte identical to pihole-v1.1.

## What this means for the running sinkhole

### The `pihole` task survives more failures

A page fault inside the `pihole` task itself still panics — that
task is in the critical-task list (it's the only thing answering
DNS), so killing it would be worse than rebooting. But every
other kernel task (`net`, `idle`, future helpers) can now take
a page fault without taking the whole box down with them.

### Two-tier watchdog

| Stuck thing                         | v1.1 result            | v1.2 result                  |
| ----------------------------------- | ---------------------- | ---------------------------- |
| `pihole_main_task` heartbeat stops  | `piwd` reboots after 30 s | `piwd` reboots after 30 s |
| Scheduler advances but pihole's main loop wedges | `piwd` reboots | `piwd` reboots (same) |
| Scheduler itself jams (cli loop, etc.) | nothing happens     | `kwd` reboots after 20 s     |
| Kernel panic                        | hang (or QEMU resets) | direct-serial trace then hang |

### DHCP renewal

v1.1 issued one `DHCPDISCOVER` at boot and never renewed. On a
long-running box behind a DHCP server with a lease shorter than
"forever" (i.e. anything except QEMU user-mode), the lease
eventually expired and the upstream server stopped routing for the
sinkhole. v1.2 re-issues `DHCPREQUEST` at the 50% mark of the
configured lease (`g_dhcp_lease_secs`, defaulting to 3600 s
because we don't parse option 51 yet). On link-down it drops the
bound state so a brief carrier loss followed by recovery
re-acquires cleanly.

### Disk timeouts

The pihole edition mounts SmolFS at boot but barely writes to it.
The vulnerability that v1.2 closes is "mount itself stalls because
ATA controller is wedged" — under v1.1 that hung the boot
indefinitely; under v1.2 IDENTIFY has a 2 s wall-clock budget,
sector reads/writes have a 5 s budget, and on timeout the driver
issues SRST so the controller comes back to a known state.

### Page protections

`[cpu] prot: WP=on NXE=on SMEP=on SMAP=detected,off` lands during
boot. SMEP catches the (unlikely but possible) case of the
forwarder accidentally jumping into a userspace mapping. WP makes
typo bugs that target read-only pages immediate faults rather
than silent corruption. NXE unlocks marking pages NX in a future
release. SMAP is detected and reported but not enforced — the
syscall path still does direct user-buffer access on the desktop
flavour, and the Pi-hole edition keeps the kernel build
configuration consistent with the desktop.

### Direct-serial panic

The Pi-hole edition is exactly the headless scenario this matters
for: `proxmox.md` recommends adding a serial console specifically
because the framebuffer panel is decorative, not interactive. v1.2
guarantees that if anything panics, COM1 sees the message even if
the panic itself was triggered inside the printf path.

## Boot-time log delta vs pihole-v1.1

You'll see these new lines on serial during boot:

```
[cpu] prot: WP=on NXE=on SMEP=on SMAP=detected,off
[kheap] %p .. %p (8 MiB)                          # or smaller, then "grew" lines later
[smolfs] mounted, magic ok, … (clean|was dirty)   # was dirty triggers fsck
[sched] spawn 'kwd' id=…
```

And periodically (every 30 s):

```
[kwd] kernel alive: uptime=Ns heap=AK/BK
```

## What does NOT change

- Pi-hole DNS behaviour: same blocklist, same forwarder, same
  forward-timeout, same NXDOMAIN fallback, same status panel.
- Headless boot path: still no login, no WM, no apps.
- `make pihole` / `make PIHOLE=1` invocation.
- Output filename layout: `smolos-pihole-vX.Y.{iso,img}`.
- 16 MiB image, MBR partition table type 0xDA, SmolFS at LBA 2048.

## Known issues remaining

- BIOS-only.
- Single CPU. v1.2 deliberately keeps the 8259-PIC / PIT model;
  LAPIC + IOAPIC remains a non-goal for the sinkhole flavour.
- ATA still PIO. v1.2 caps the time a stuck disk can wedge a
  caller; moving to a worker task or virtio-blk is a follow-up.
- No TCP, no DoH, no DoT. UDP/53 only.
- DHCP renew uses a default 3600 s lease (RFC option 51 is not
  parsed yet); if your upstream server hands out very short
  leases the renew may not be aggressive enough. Most home
  routers issue 1+ hour leases so this is rarely a problem.
