# SmolOS Pi-hole Edition v1.3

Fourth release on the **`pihole-vMAJOR.MINOR`** line. v1.3 is a
**kernel-only correctness + observability rollup**. Same DNS sinkhole,
same 30 007-entry StevenBlack-derived blocklist, same status panel,
same headless boot path as pihole-v1.2 — but the kernel underneath
honours the BIOS memory map, survives VESA failure, and panics with
a full register dump that an operator can actually use.

## Headline numbers

| Metric                 | pihole-v1.2          | pihole-v1.3                |
| ---------------------- | -------------------- | -------------------------- |
| Blocklist entries      | 30 007 (same source) | 30 007 (same source)       |
| Disk image             | 16 MiB               | 16 MiB                     |
| MBR partition table    | type 0xDA            | type 0xDA (unchanged)      |
| BIOS memory map        | ignored (flat 1 GiB) | INT 15h E820 honored       |
| VESA failure path      | hang                 | drop to VGA text 0x03      |
| Panic dump             | message + serial     | full GP + CRn + RIP+16 + RBP backtrace + CtrlAltDel reboot |
| Disk image SmolFS area | format-on-first-boot | host-pre-formatted via mkfs.smolfs |
| Version source         | scattered string literals | single header (`include/smolos/version.h`) |
| Stage2 disk diag       | `AH=NN`              | `drive / lba / count / ah / retry`   |
| Branding               | "Pi-hole Edition v1.0" hardcoded | version-macro driven, neutral |

## What's new vs pihole-v1.2

The same v1.3 hardening that ships in the [Desktop Edition](../v1.3/changes.md)
ships in this release too — same kernel tree, just with `PIHOLE=1`
set so the desktop / WM / shell stay out of the binary. The items
that materially change the Pi-hole experience:

1. **Honest memory accounting.** v1.2 told the PMM "the entire
   `[4 MiB..1 GiB)` window is RAM." On a Proxmox box where the BIOS
   carves out a PCI MMIO hole in that range, v1.2 would happily
   hand those frames out as kernel memory and corrupt MMIO writes
   later. v1.3 walks INT 15h E820 in stage2 and only frees frames
   the BIOS actually marks usable.

2. **No more boot hang on a quirky display.** A pihole box is often
   headless — the framebuffer is for the Proxmox noVNC console.
   On hypervisors that don't expose a usable VBE LFB mode, v1.2
   hung at "VESA mode set failed!". v1.3 drops to VGA text mode
   0x03 and continues — `pihole_init`, the DNS responder, and the
   serial heartbeat all work. The status panel doesn't render
   (there's no framebuffer), but the sinkhole's actual job is
   unaffected.

3. **Operator-grade panic dump.** When the pihole task or the
   network stack hits an unrecoverable fault, v1.3 prints RAX..R15,
   CR0/CR2/CR3/CR4, CS/SS, RIP + 16 bytes of code, and an RBP
   backtrace to BOTH serial AND the screen (or text mode if VBE
   failed). For a long-uptime headless sinkhole, the serial dump
   is what an operator actually sees — and it now has enough info
   to land in a bug report.

4. **Stage2 disk-failure diagnostic.** A flaky CD-from-Proxmox-ISO
   used to fail with `stage2 disk err AH=20`. v1.3 prints the
   drive, LBA, sector count, error byte, and which retry (1/3, 2/3,
   3/3) was the last to fail.

5. **Version macros instead of literals.** `pihole.c`'s status
   panel header now reads `SmolOS Pi-hole Edition v1.3` from
   `include/smolos/version.h`, not a hardcoded string. Bumping the
   version on the next release is a one-line change.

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

## Reliability features (recap from prior releases)

- 32-slot fixed forward table; saturation drops with a counter bump
  rather than queueing unboundedly.
- Bounded DNS parser; pointers in the question section refused.
- `piwd` heartbeat-stall reboot after 30 s.
- `kwd` PIT-IRQ-stall reboot after 20 s.
- Passive ARP learning so first-reply latency is one packet, not two.
- Mandatory NIC bring-up; boot panics if no `virtio-net-pci` is
  attached.
- Zero allocator on the hot path.
- ATA timeout-with-abort (5 s wall-clock).
- DHCP renewal at the 50 % lease mark.
- SmolFS dirty flag + fsck-on-mount.
- Direct-serial panic before kprintf — and now ALSO the full
  register dump with Ctrl+Alt+Del recovery.

## Files in this folder

- `README.md`   — this file.
- `BUILD.md`    — toolchain install + `make pihole` build steps.
- `proxmox.md`  — full Proxmox VM spec.
- `specs.md`    — minimum + recommended VM specs.
- `changes.md`  — itemised differences vs pihole-v1.2.
- `Makefile`    — frozen build pipeline copy.
- `include/`    — `smolos/version.h` (new in v1.3).
- `iso_root/`   — README/BOOT/LICENSE/CHANGELOG that go into the ISO root.
- `scripts/`    — frozen helper scripts (MBR partition stamp,
                  blocklist generator).
- `src/`        — full kernel + boot source snapshot at this release.
- `tools/`      — `mkfs.smolfs`, `fsck.smolfs` (new in v1.3).
- `smolos-pihole-v1.3.iso`  — BIOS-bootable El-Torito ISO.
- `smolos-pihole-v1.3.img`  — raw bootable disk image (16 MiB,
                  partitioned).

## Quick start (Proxmox)

1. Upload `smolos-pihole-v1.3.iso` to your Proxmox node's
   `local:iso/` storage.
2. Create a VM matching `proxmox.md` (SeaBIOS, 1 GiB RAM, 1 vCPU,
   virtio-net-pci, IDE CD = `local:iso/smolos-pihole-v1.3.iso`,
   IDE disk = 16 MiB).
3. **Boot it.** The Proxmox noVNC console will show the status
   panel within a couple of seconds. Header reads
   `SmolOS Pi-hole Edition v1.3` and `Blocklist: 30007 entries`.
4. Watch serial for the new v1.3 boot lines:
   - `=== SmolOS Pi-hole Edition v1.3 booting (build <date>) ===`
   - `[boot] fb=<addr> WxH bpp=N flags=0xN` (note new `flags`).
   - `[pmm] e820[k] <range> type=N (usable|reserved|...)` (one per region).
   - `[pmm] e820 freed N frames (M MiB usable...)`.
   - `[cpu] prot: WP=on NXE=on SMEP=on …`,
   - `[smolfs] mounted, … (clean|was dirty)`,
   - `[kwd] kernel alive: uptime=Ns …`.
5. Point a downstream client's DNS at the panel's IP and watch
   "Recent queries" fill in.

## Quick start (QEMU)

```bash
make pihole
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-1.3-pihole.img,if=ide \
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
- **SMP.** Single CPU only; v1.3 still uses 8259 PIC + PIT, not
  LAPIC/IOAPIC. Hardening is targeted at single-core failure modes.
