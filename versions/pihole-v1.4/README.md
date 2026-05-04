# SmolOS Pi-hole Edition v1.4

Fifth release on the **`pihole-vMAJOR.MINOR`** line. v1.4 fixes one
specific failure mode: a Proxmox VM started without `virtio-net-pci`
attached used to panic at boot with `pihole: no NIC detected — install
virtio-net-pci`, which made a common misconfiguration look like a
kernel bug. As of v1.4, a missing NIC logs a warning and pihole boots
into a degraded **offline mode**: the status panel renders, the
watchdogs run, and the operator can attach a NIC and reboot to bring
DNS service up — without rebuilding or reinstalling.

Same source tree as Desktop v1.4; built with `PIHOLE=1`.

## Headline numbers

| Metric                            | pihole-v1.3                         | pihole-v1.4                         |
| --------------------------------- | ----------------------------------- | ----------------------------------- |
| Blocklist entries                 | 30 007 (StevenBlack-derived)        | 30 007 (StevenBlack-derived)        |
| Disk image                        | 16 MiB                              | 16 MiB                              |
| MBR partition table               | type 0xDA at sector 2048            | type 0xDA at sector 2048 (unchanged)|
| Boot without NIC                  | **panic**                           | warning + offline mode              |
| Boot with non-virtio NIC          | **panic** (driver only knows virtio)| warning + offline mode              |
| `net_task` spawn failure          | **panic**                           | warning + pihole task still spawns  |
| Status panel header               | `SmolOS Pi-hole Edition v1.3`       | `SmolOS Pi-hole Edition v1.4`       |
| `Status:` line when no NIC        | (never reached — panic)             | `no NIC`                            |
| `piwd` heartbeat                  | every 30 s                          | every 30 s (unchanged)              |
| `kwd` heartbeat                   | every 30 s                          | every 30 s (unchanged)              |
| BIOS E820 honored                 | yes (v1.3)                          | yes (unchanged)                     |
| VESA→text fallback                | yes (v1.3)                          | yes (unchanged)                     |
| Panic with full register dump     | yes (v1.3)                          | yes (unchanged)                     |

## What's new vs pihole-v1.3

1. **No-NIC boot is no longer fatal.** The hot path that turned a
   missing virtio-net into a kernel panic now logs a warning on
   serial + screen and lets pihole come up in an offline degraded
   mode. The framebuffer status panel renders, says
   `Status: no NIC`, and the watchdogs run normally. Attaching a
   NIC and rebooting brings DNS service up cleanly. The boot path
   that triggers the offline mode covers three scenarios that v1.3
   all turned into panics: no NIC at all, a non-virtio NIC, and a
   resource-exhaustion failure inside `task_spawn_kernel("net", …)`.

2. **Version bump to 1.4.** `SMOLOS_VERSION_MAJOR/MINOR/STR` flow
   through to the status panel header, the serial boot banner, the
   seed-file content, and the `.iso` / `.img` filenames. The
   `iso_root/BOOT.TXT` recovery doc references v1.4.

For the full per-priority detail see this folder's
[`changes.md`](changes.md). The Desktop edition's
[`changes.md`](../v1.4/changes.md) covers the (smaller) parallel
release on the Ubuntu line.

## What's unchanged

- DNS responder code (`pihole.c`) — same blocklist match, same
  forwarder, same NXDOMAIN-on-timeout, same 32-slot forward table.
- 30 007-entry blocklist.
- Status panel layout, serial heartbeat format, `[pihole] status=`
  log line.
- Disk layout, partition entry, image size, SmolFS geometry.
- `make pihole` / `make PIHOLE=1` invocation.
- Two-tier watchdog (`piwd` + `kwd`).
- DHCP renewal at the 50 % lease mark (when a NIC is present).
- All v1.3 hardening: BIOS E820 honoring, VESA→text fallback,
  panic register dump, stage2 disk diag, kernel watchdog, ATA
  timeout-with-abort, SmolFS dirty flag + fsck.

## What's still load-bearing

The "boot failure" scenarios pihole-v1.4 still turns into panics:

- Spawning the pihole main task itself fails (`task_spawn_kernel`
  for `pihole_main_task` returns null).
- Spawning `piwd` fails.

These indicate a broken kernel build (missing scheduler, missing
allocator) rather than a misconfigured VM, so a panic with the v1.3
register dump is still the right behaviour. An operator who hits one
of these has a real bug to file.

## Reliability features (recap from prior releases)

- 32-slot fixed forward table; saturation drops with a counter bump
  rather than queueing unboundedly.
- Bounded DNS parser; pointers in the question section refused.
- `piwd` heartbeat-stall reboot after 30 s.
- `kwd` PIT-IRQ-stall reboot after 20 s.
- Passive ARP learning so first-reply latency is one packet, not two.
- Zero allocator on the hot path.
- ATA timeout-with-abort (5 s wall-clock).
- DHCP renewal at the 50 % lease mark.
- SmolFS dirty flag + fsck-on-mount.
- Direct-serial panic with the full register dump and Ctrl+Alt+Del
  recovery.

## Files in this folder

- `README.md`   — this file.
- `BUILD.md`    — toolchain install + `make pihole` build steps.
- `proxmox.md`  — full Proxmox VM spec.
- `specs.md`    — minimum + recommended VM specs (NIC now optional).
- `changes.md`  — itemised differences vs pihole-v1.3.
- `Makefile`    — frozen build pipeline copy (identical to v1.3).
- `include/`    — `smolos/version.h` (now stamps 1.4).
- `iso_root/`   — README/BOOT/LICENSE/CHANGELOG (BOOT.TXT bumped).
- `scripts/`    — frozen helper scripts (MBR partition stamp,
                  blocklist generator).
- `src/`        — full kernel + boot source snapshot at the v1.4
                  commit. The pihole offline-mode change is the
                  `#ifdef PIHOLE_BUILD` block in
                  `src/kernel/kernel.c::kmain`.
- `tools/`      — `mkfs.smolfs`, `fsck.smolfs`.
- `smolos-pihole-v1.4.iso`  — BIOS-bootable El-Torito ISO.
- `smolos-pihole-v1.4.img`  — raw bootable disk image (16 MiB,
                              MBR-partitioned, SmolFS pre-seeded).

The shipped `.iso` / `.img` were produced from this snapshot by the
exact `make PIHOLE=1` invocation in `BUILD.md`.

## Quick start (Proxmox)

1. Build `smolos-pihole-v1.4.iso` from `BUILD.md`.
2. Upload it to your Proxmox node's `local:iso/` storage.
3. Create a VM matching `proxmox.md` (SeaBIOS, 1 GiB RAM, 1 vCPU,
   IDE CD pointing at the ISO, IDE disk = 16 MiB, **virtio-net-pci
   bridged to vmbr0** if you want DNS service).
4. **Boot it.**
   - With virtio-net attached: status panel shows
     `Status: online`, header reads `SmolOS Pi-hole Edition v1.4`,
     blocklist `30007 entries`. Point a downstream client's DNS
     at the panel's IP.
   - Without virtio-net (or with a non-virtio NIC): status panel
     shows `Status: no NIC`. Serial logs the warning. Attach a
     virtio-net NIC and reboot the VM — DNS comes up.
5. Watch serial for the boot lines:
   - `=== SmolOS Pi-hole Edition v1.4 booting (build <date>) ===`
   - `[boot] fb=<addr> WxH bpp=N flags=0xN`
   - `[pmm] e820[k] <range> type=N (...)` / `[pmm] e820 freed N frames (...)`
   - either `[net] virtio-net-pci ready, mac=...` (NIC present) or
     `[boot] warning: no NIC detected — pihole running offline ...`
   - `[pihole] init: blocklist=30007 entries, forward slots=32`
   - `[smolfs] mounted, ... (clean|was dirty)`
   - `[kwd] kernel alive: uptime=Ns ...`
   - `[piwd] pihole alive: queries=N blocked=N upstream=N` (every 30 s).

## Quick start (QEMU)

```bash
# Normal: with virtio-net, hostfwd UDP/53 → host UDP/5353
make pihole
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-1.4-pihole.img,if=ide \
    -m 1024 -serial stdio \
    -nic user,model=virtio-net-pci,hostfwd=udp::5353-:53

# Verify offline mode: drop the -nic line entirely
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-1.4-pihole.img,if=ide \
    -m 1024 -serial stdio
# expect: status panel shows "Status: no NIC"; serial shows the
#         offline-mode warning. Box does NOT panic.
```

`make run-pihole` wraps the normal QEMU invocation.

## What does NOT yet work

- **No web UI.** Same as prior releases.
- **No persistent runtime override.** The blocklist is still
  compiled-in.
- **No DHCP server.** SmolOS only has a DHCP client.
- **No regex / wildcard rules.** Suffix match only.
- **Stats reset on reboot.** No persistence.
- **TCP DNS, DoH, DoT.** UDP/53 only.
- **Real hardware.** Proxmox/QEMU only — the kernel is pinned to
  `virtio-net-pci`.
- **SMP.** Single CPU only.
