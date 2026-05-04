# SmolOS Pi-hole Edition v1.4

Fifth release on the **`pihole-vMAJOR.MINOR`** line. v1.4 lands one
focused boot-robustness change: **a missing virtio-net device is no
longer fatal.** Same DNS sinkhole, same 30 007-entry StevenBlack-
derived blocklist, same status panel, same headless boot path as
pihole-v1.3 — the kernel underneath just degrades to an offline
status panel instead of panicking when there's no NIC to drive.

## Headline numbers

| Metric                     | pihole-v1.3                                                  | pihole-v1.4                                          |
| -------------------------- | ------------------------------------------------------------ | ---------------------------------------------------- |
| Blocklist entries          | 30 007 (same source)                                         | 30 007 (same source, unchanged)                      |
| Disk image                 | 16 MiB                                                       | 16 MiB (unchanged)                                   |
| MBR partition table        | type 0xDA                                                    | type 0xDA (unchanged)                                |
| Boot with no virtio-net    | **panic at `pihole: no NIC detected`**                       | **boots in degraded offline mode** (panel: `Status: no NIC`) |
| Boot with virtio-net       | identical to pihole-v1.3                                     | identical to pihole-v1.3                             |
| Hardcoded version literals | `tshell.c` and `BOOT.TXT` still said "v1.3"                  | both read from `SMOLOS_VERSION_TAG`                  |

## What's new vs pihole-v1.3

1. **No-NIC boot is no longer fatal** (`src/kernel/kernel.c`). v1.3
   refused to come up if `net_present()` was false:

   ```c
   // pihole-v1.3
   if (!net_present())
       panic("pihole: no NIC detected — install virtio-net-pci");
   if (!task_spawn_kernel("net", net_task, 0))
       panic("pihole: cannot spawn net task");
   ```

   That made a common operator slip (e.g. forgetting
   `-nic user,model=virtio-net-pci` on QEMU, or attaching a
   non-virtio NIC) look like a kernel bug. v1.4 logs a warning and
   boots into a degraded offline state:

   ```c
   // pihole-v1.4
   if (!net_present()) {
       kprintf("[boot] warning: no NIC detected — pihole running offline "
               "(install virtio-net-pci for DNS service)\n");
   } else if (!task_spawn_kernel("net", net_task, 0)) {
       kprintf("[boot] warning: net task spawn failed, continuing offline\n");
   }
   ```

   The status panel renders `Status: no NIC` and zero query stats;
   the kernel watchdog (`kwd`) and the Pi-hole watchdog (`piwd`)
   both run normally. Attach a virtio-net device and reboot to
   restore DNS service.

   This is safe at runtime because `net_status_str()`,
   `net_proto_tick()`, `net_poll()`, and the panel's `net_*_ip()`
   getters all already handled the offline case — only the boot-time
   panic was holding it back.

2. **Last hardcoded version literals removed** (`src/kernel/tshell.c`,
   `iso_root/BOOT.TXT`). v1.3 introduced `include/smolos/version.h`
   as a single source of truth but left two strings hardcoded — the
   text-mode recovery shell banner and the BOOT.TXT recovery doc.
   v1.4 fixes both. Bumping the version is now a true one-line
   change in `version.h`.

## What's unchanged

- DNS responder code (`pihole.c`) — same blocklist match, same
  forwarder, same NXDOMAIN-on-timeout, same 32-slot forward table.
- 30 007-entry blocklist (StevenBlack/hosts derived, baked at build
  time).
- Status panel layout, serial heartbeat format, `[pihole] status=`
  log line.
- Disk layout, partition entry, image size.
- `make pihole` / `make PIHOLE=1` invocation.
- Two-tier watchdog (`piwd` + `kwd`) inherited from v1.2.
- All v1.3 hardening: BIOS E820, VESA → text fallback, panic with
  full register dump + Ctrl+Alt+Del, structured stage2 disk diag,
  host-pre-formatted SmolFS via `mkfs.smolfs`.

## Reliability features (recap)

- 32-slot fixed forward table; saturation drops with a counter bump
  rather than queueing unboundedly.
- Bounded DNS parser; pointers in the question section refused.
- `piwd` heartbeat-stall reboot after 30 s.
- `kwd` PIT-IRQ-stall reboot after 20 s.
- Passive ARP learning so first-reply latency is one packet, not two.
- **Boot is robust to a missing NIC** (new in v1.4 — was previously
  a panic).
- Zero allocator on the hot path.
- ATA timeout-with-abort (5 s wall-clock).
- DHCP renewal at the 50 % lease mark.
- SmolFS dirty flag + fsck-on-mount.
- Direct-serial panic before kprintf, full register dump with
  Ctrl+Alt+Del recovery.

## Files in this folder

- `README.md`   — this file.
- `BUILD.md`    — toolchain install + `make pihole` build steps.
- `proxmox.md`  — full Proxmox VM spec.
- `specs.md`    — minimum + recommended VM specs.
- `changes.md`  — itemised differences vs pihole-v1.3.
- `Makefile`    — frozen build pipeline copy.
- `include/`    — `smolos/version.h` (now reads `1.4`).
- `iso_root/`   — README/BOOT/LICENSE/CHANGELOG that go into the ISO root.
- `scripts/`    — frozen helper scripts (MBR partition stamp,
                  blocklist generator).
- `src/`        — full kernel + boot source snapshot at this release.
- `tools/`      — `mkfs.smolfs`, `fsck.smolfs`.
- `smolos-pihole-v1.4.iso`  — BIOS-bootable El-Torito ISO.
- `smolos-pihole-v1.4.img`  — raw bootable disk image (16 MiB,
                  partitioned).

## Quick start (Proxmox)

1. Upload `smolos-pihole-v1.4.iso` to your Proxmox node's
   `local:iso/` storage.
2. Create a VM matching `proxmox.md` (SeaBIOS, 1 GiB RAM, 1 vCPU,
   virtio-net-pci, IDE CD = `local:iso/smolos-pihole-v1.4.iso`,
   IDE disk = 16 MiB).
3. **Boot it.** The Proxmox noVNC console will show the status
   panel within a couple of seconds. Header reads
   `SmolOS Pi-hole Edition v1.4` and `Blocklist: 30007 entries`.
4. Watch serial for the boot lines:
   - `=== SmolOS Pi-hole Edition v1.4 booting (build <date>) ===`
   - `[boot] fb=<addr> WxH bpp=N flags=0xN`.
   - `[pmm] e820[k] <range> type=N (usable|reserved|...)` (one per region).
   - `[pmm] e820 freed N frames (M MiB usable...)`.
   - `[cpu] prot: WP=on NXE=on SMEP=on …`.
   - `[smolfs] mounted, … (clean|was dirty)`.
   - If you forgot the NIC: `[boot] warning: no NIC detected — pihole
     running offline (install virtio-net-pci for DNS service)`.
   - `[kwd] kernel alive: uptime=Ns …`.
5. Point a downstream client's DNS at the panel's IP and watch
   "Recent queries" fill in.

## Quick start (QEMU)

```bash
make pihole
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-1.4-pihole.img,if=ide \
    -m 1024 -serial stdio \
    -nic user,model=virtio-net-pci,hostfwd=udp::5353-:53
# in another terminal:
dig @127.0.0.1 -p 5353 ads.googlesyndication.com   # 0.0.0.0
dig @127.0.0.1 -p 5353 doubleclick.net              # 0.0.0.0
dig @127.0.0.1 -p 5353 example.com                  # forwarded
```

`make run-pihole` wraps the same QEMU invocation.

To exercise the new no-NIC path:

```bash
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-1.4-pihole.img,if=ide \
    -m 1024 -serial stdio
    # no -nic flag at all
```

You should see the offline warning on serial and the panel render
with `Status: no NIC` instead of a panic dump.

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
- **SMP.** Single CPU only; v1.4 still uses 8259 PIC + PIT, not
  LAPIC/IOAPIC. Hardening is targeted at single-core failure modes.
- **Actually serving DNS without a NIC.** v1.4 just makes the
  absence diagnosable instead of fatal — DNS service still requires
  a virtio-net device.
