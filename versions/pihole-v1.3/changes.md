# SmolOS Pi-hole Edition v1.3 — changes vs pihole-v1.2

A focused **9-priority kernel rollup**. The DNS responder
(`pihole.c`), the 30 007-entry blocklist, the 32-slot forward table,
the watchdogs, and the status panel layout are all unchanged. Every
delta is in the shared kernel tree and ships in the desktop edition
too — `pihole-v1.3` is the same source built with `PIHOLE=1`.

For the full per-priority detail see the desktop release's
[`changes.md`](../v1.3/changes.md). Items grouped by how they affect
the headless DNS sinkhole specifically:

## P1. BIOS E820 memory map  (`src/boot/stage2.asm`, `src/kernel/mem.c`, `src/kernel/kernel.h`)

stage2 walks INT 15h E820 and passes the BIOS map to the kernel.
PMM only frees frames the BIOS marked usable.

**Pi-hole impact:** on a Proxmox VM the BIOS typically reserves
3–5 frames in the `[4 MiB..1 GiB)` window for ACPI tables / NVS /
PCI MMIO. v1.2 happily handed those out as kernel memory and let
silent corruption happen if anyone wrote there. v1.3 leaves them
alone. The pihole task allocates almost nothing on the hot path
anyway, so the immediate behaviour change is small — but the long-
uptime "why does this box die after a week?" failure mode is gone.

## P2. Single source of truth for version  (`include/smolos/version.h`)

`pihole.c`'s status panel header now reads `SmolOS Pi-hole Edition v1.3`
from the shared header rather than a hardcoded string. The serial
boot banner (`=== SmolOS Pi-hole Edition v1.3 booting (build <date>)
===`) is generated from the same macros.

## P3. Persistence story  (`Makefile`, `tools/mkfs.smolfs`, `tools/fsck.smolfs`)

The pihole `.img` is now host-pre-formatted with the v1.3 doc set
(README.TXT, VERSION.TXT, BOOT.TXT, LICENSE.TXT, CHANGELOG.TXT,
welcome.txt, motd). The pihole edition writes very little to disk
itself — no log persistence, no override blocklist — but the
SmolFS state survives across reboots if you ever extend it.

## P4. SmolFS shell + GUI commands

**Not user-facing in pihole.** The desktop apps that consume the
new commands (`Terminal`, `Explorer`, `HexView`) are excluded from
the pihole link by `DESKTOP_C` in the Makefile. The pihole binary
doesn't link `tshell.c` either. `strings build/smolos-1.3-pihole.iso
| grep -iE 'notepad|hexview|hexdump'` is empty as required.

## P5. Stage2 disk-failure diagnostic  (`src/boot/stage2.asm`)

A flaky CD or `qm importdisk` corruption now produces:

```
stage2: disk read failed
  drive  = 0xNN
  lba    = NNNNNNNN
  count  = NN
  ah     = 0xNN
  retry  = N/3
```

instead of `AH=20`. Useful when triaging a Proxmox-side ISO
corruption against an actual Pi-hole bug.

## P6. Text-mode VGA fallback  (`src/boot/stage2.asm`, `src/kernel/tcon.c`, `src/kernel/gfx.c`, `src/kernel/kernel.c`)

If the BIOS rejects every VBE LFB mode, v1.3 drops to VGA text 0x03
and continues. **For pihole specifically:**

- The framebuffer status panel doesn't render (no FB).
- `pihole_init`, the DNS responder, the network stack, both
  watchdogs (`piwd`, `kwd`), and the serial heartbeat all work
  normally.
- `gfx_w()` / `gfx_h()` return 0 in text mode, so `pihole.c`'s
  `draw_panel` becomes a safe no-op.
- The pihole task's `text_shell_run` branch in `kernel.c` is inside
  `#ifndef PIHOLE_BUILD`, so the pihole text-mode fallback path
  goes straight into `pihole_main_task` instead of a recovery shell.

Net: a Proxmox box where the BIOS doesn't expose VBE used to fail
to boot pihole; now it boots and serves DNS, just without the
graphical status panel.

## P7. Kernel panic with full register dump  (`src/kernel/panic.c`, `src/kernel/isr.c`)

A panic now prints RAX..R15, RBP, RSP, RIP, RFLAGS, CR0/CR2/CR3/CR4,
CS/SS, exception vector + error code, an RBP-walk backtrace, and 16
bytes at RIP — to BOTH serial (the operator's actual signal for a
headless box) AND the screen. Then waits for Ctrl+Alt+Del and
reboots.

For a long-uptime sinkhole that blows up at 3 AM, the serial dump
is the entire bug report. Previously the operator got the panic
message string and had to guess.

## P8. Drop misleading branding

- Status panel header now reads `SmolOS Pi-hole Edition v1.3`
  (from the version macros), not the hardcoded v1.0 from prior
  releases.
- The pihole binary doesn't link `app_dosprompt.c`, `app_tour.c`,
  `app_dialogs.c`, etc., so the desktop branding fixes don't
  directly affect what's in the pihole strings table — but the
  parts that ARE shared (`fs.c` seed banners, version macros) are
  consistent now.

## P9. Docs in the ISO root

The pihole ISO root now also carries `README.TXT`, `VERSION.TXT`,
`BOOT.TXT`, `LICENSE.TXT`, `CHANGELOG.TXT`. They're documentation
about SmolOS in general — Pi-hole edition users typically interact
via the noVNC console + serial + downstream `dig` queries, so the
in-ISO docs are mostly there for completeness.

## What does NOT change vs pihole-v1.2

- DNS responder code (`pihole.c`).
- 30 007-entry blocklist.
- Status panel layout, serial heartbeat format.
- Disk image size (16 MiB), partition table, SmolFS layout.
- `make pihole` / `make PIHOLE=1` invocation.
- Two-tier watchdog (`piwd` + `kwd`).
- DHCP renewal, ATA timeout, SmolFS dirty flag, CPU memory
  protections — all v1.2 hardening intact.

## Known issues remaining

- BIOS-only.
- Single CPU.
- ATA PIO is still synchronous.
- No TCP / DoH / DoT.
- Requires `virtio-net-pci`.
- SMAP detected but not enforced.
- VBE 1.x BIOSes drop into the text-mode fallback (no status panel
  but DNS still works).
- No web UI.
- No persistent runtime override.
- Stats reset on reboot.
