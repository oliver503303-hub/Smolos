# SmolOS Pi-hole Edition v1.2

Third release on the **`pihole-vMAJOR.MINOR`** line. v1.2 is a
**kernel stability rollup** — same DNS sinkhole, same 30 000-entry
StevenBlack-derived blocklist, same status panel, same headless
boot path as pihole-v1.1. The change set is entirely under the
hood, focused on the failure modes a long-running unattended
sinkhole actually hits: stuck disks, wandering kernel tasks,
fragmented heap pressure from DHCP renewals, NIC carrier
transitions.

## Headline numbers

| Metric                 | pihole-v1.1   | pihole-v1.2          |
| ---------------------- | ------------- | -------------------- |
| Blocklist entries      | 30 007        | 30 007 (same source) |
| Disk image             | 16 MiB        | 16 MiB               |
| MBR partition table    | type 0xDA     | type 0xDA (unchanged)|
| Kernel watchdog        | `piwd` only   | `kwd` (kernel) + `piwd` (pihole) |
| Page-fault recovery    | panic-on-kernel-fault | triage + kill non-critical task |
| ATA stuck-disk timeout | spin-bounded  | wall-clock 5 s + abort |
| DHCP lease renewal     | none (one-shot bind) | RFC 2131 T1 (50% mark) |
| SmolFS dirty flag      | none          | superblock + fsck-on-mount |
| CPU memory protections | none          | WP / NXE / SMEP enabled at boot |

## What's new vs pihole-v1.1

All of the [Ubuntu v1.2 hardening](../v1.2/changes.md) ships in this
release too — same kernel tree, just with `PIHOLE=1` set so the
desktop stays out of the binary. The items that materially change
the Pi-hole experience:

1. **Two-tier watchdog.** `piwd` (already in v1.0) watches the DNS
   responder; the new `kwd` (added in v1.2) watches the kernel
   itself. If the scheduler stops advancing for 20 s, `kwd` reboots
   the box without depending on `piwd`. So if the failure mode is
   "the pihole task is fine but the kernel jammed", `kwd` catches
   it where `piwd` couldn't.

2. **Disk timeouts.** A flaky IDE disk used to be able to wedge the
   `pihole` task indefinitely if `[smolfs] WARN: inode unreadable`
   ever escalated to a controller-level hang. v1.2 caps every ATA
   poll at 5 s wall-clock and pulses SRST on timeout, so a bad
   sector takes the FS read path down for one query, not forever.

3. **DHCP renewal.** v1.1 bound exactly once at boot. On a
   long-uptime sinkhole, the upstream DHCP server eventually
   recycled the lease and the box silently fell off the network.
   v1.2 re-issues `DHCPREQUEST` at 50% of lease and drops the
   bound state on link-down, so a brief NIC reset → carrier
   recovery cycle doesn't leave it stranded.

4. **SmolFS dirty flag.** The Pi-hole edition writes very little to
   disk (mostly nothing — log goes to serial), but it does mount
   the FS at boot. v1.2's mount-time fsck means a hard reboot from
   `kwd` no longer corrupts the inode table on the next mount.

5. **Direct-serial panic.** Headless ops scenario: framebuffer is
   wedged or VGA console isn't attached, only COM1 is reachable.
   v1.2 emits `*** KERNEL PANIC: <msg> ***` to COM1 byte-by-byte
   via raw `outb` *before* touching the printf path, so the
   operator gets the message even if the panic was caused by the
   printf path itself.

6. **Kernel page-fault recovery.** A buggy kernel task (think:
   future virtio-blk driver, future DoT forwarder) that hits a
   page fault no longer panics the whole box; v1.2 kills just
   that task and keeps the DNS path serving. Critical-task faults
   (`pihole`, `piwd`, `idle`) still panic — the system can't make
   progress without them, so failing loudly is still right.

## What's unchanged

- DNS responder code (`pihole.c`) — same blocklist match, same
  forwarder, same NXDOMAIN-on-timeout, same 32-slot forward table.
- 30 007-entry blocklist (StevenBlack/hosts derived).
- Status panel layout, serial heartbeat format, `[pihole] status=`
  log line.
- Disk layout, partition entry, image size.
- `make pihole` / `make PIHOLE=1` invocation, output filenames.

## Reliability features (recap from prior releases)

- 32-slot fixed forward table; saturation drops with a counter bump
  rather than queueing unboundedly.
- Bounded DNS parser; pointers in the question section refused.
- `piwd` heartbeat-stall reboot after 30 s.
- **NEW** `kwd` PIT-IRQ-stall reboot after 20 s.
- Passive ARP learning so first-reply latency is one packet, not
  two.
- Mandatory NIC bring-up; boot panics if no `virtio-net-pci` is
  attached.
- Zero allocator on the hot path.

## Files in this folder

- `README.md`   — this file.
- `BUILD.md`    — toolchain install + `make pihole` build steps.
- `proxmox.md`  — full Proxmox VM spec.
- `specs.md`    — minimum + recommended VM specs.
- `changes.md`  — itemised differences vs pihole-v1.1.
- `Makefile`    — frozen build pipeline copy.
- `scripts/`    — frozen helper scripts (MBR partition stamp,
                  blocklist generator).
- `src/`        — full kernel + boot source snapshot at this release.
- `smolos-pihole-v1.2.iso`  — BIOS-bootable El-Torito ISO.
- `smolos-pihole-v1.2.img`  — raw bootable disk image (16 MiB,
                  partitioned).

## Quick start (Proxmox)

1. Upload `smolos-pihole-v1.2.iso` to your Proxmox node's
   `local:iso/` storage.
2. Create a VM matching `proxmox.md` (SeaBIOS, 1 GiB RAM, 1 vCPU,
   virtio-net-pci, IDE CD = `local:iso/smolos-pihole-v1.2.iso`,
   IDE disk = 16 MiB).
3. **Boot it.** The Proxmox noVNC console will show the status
   panel within a couple of seconds. Header reads
   `Blocklist: 30007 entries`.
4. Watch serial for the new v1.2 boot lines:
   `[cpu] prot: WP=on NXE=on SMEP=on …`,
   `[smolfs] mounted, … (clean|was dirty)`,
   `[kwd] kernel alive: uptime=Ns …`.
5. Point a downstream client's DNS at the panel's IP and watch
   "Recent queries" fill in.

## Quick start (QEMU)

```bash
make pihole
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-pihole.img,if=ide \
    -m 1024 -serial stdio \
    -nic user,model=virtio-net-pci,hostfwd=udp::5353-:53
# in another terminal:
dig @127.0.0.1 -p 5353 ads.googlesyndication.com   # 0.0.0.0
dig @127.0.0.1 -p 5353 doubleclick.net              # 0.0.0.0
dig @127.0.0.1 -p 5353 example.com                  # forwarded
```

`make run-pihole` wraps the same QEMU invocation.

## What does NOT yet work

- **No web UI.** Same as prior releases; SmolOS has no HTTP server.
- **No persistent runtime override.** The blocklist is still
  compiled-in.
- **No DHCP server.** SmolOS only has a DHCP client.
- **No regex / wildcard rules.** Suffix match only.
- **Stats reset on reboot.** No persistence.
- **TCP DNS, DoH, DoT.** UDP/53 only.
- **Real hardware.** Proxmox/QEMU only — the kernel is pinned to
  `virtio-net-pci`.
- **SMP.** Single CPU only; v1.2 still uses 8259 PIC + PIT, not
  LAPIC/IOAPIC. Adding LAPIC/IOAPIC is a deliberate non-goal — the
  hardening focus was on single-core failure modes.
