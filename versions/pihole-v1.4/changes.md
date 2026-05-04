# SmolOS Pi-hole Edition v1.4 — changes vs pihole-v1.3

A **single-priority release** focused on one specific Proxmox-side
misconfiguration that used to look like a kernel bug. Same source
tree as Desktop v1.4; built with `PIHOLE=1`.

The DNS responder (`pihole.c`), the 30 007-entry blocklist, the
32-slot forward table, the watchdogs (`piwd` + `kwd`), and the
status panel layout are all unchanged.

## P1. Pi-hole boots offline when no NIC is present  (`src/kernel/kernel.c`)

### Before (pihole-v1.3 and earlier)

`kmain` panicked at boot if the NIC probe came back empty:

```c
if (!net_present())
    panic("pihole: no NIC detected — install virtio-net-pci");
if (!task_spawn_kernel("net", net_task, 0))
    panic("pihole: cannot spawn net task");
```

This was deliberate in v1.0 — a DNS server with no NIC has nothing to
do, so refusing to boot was the loud, obvious behaviour. In practice
it backfired: a Proxmox operator who forgot to attach `virtio-net-pci`,
or who attached an `e1000`/`rtl8139` instead, saw a kernel-style panic
on the noVNC console and reasonably assumed pihole itself was broken.
Triage went to the wrong place.

### After (pihole-v1.4)

A missing NIC is now a warning, not a panic:

```c
if (!net_present()) {
    kprintf("[boot] warning: no NIC detected — pihole running offline "
            "(install virtio-net-pci for DNS service)\n");
} else if (!task_spawn_kernel("net", net_task, 0)) {
    kprintf("[boot] warning: net task spawn failed, continuing offline\n");
}
if (!task_spawn_kernel("pihole", pihole_main_task, 0))
    panic("pihole: cannot spawn main task");
if (!task_spawn_kernel("piwd", pihole_watchdog_task, 0))
    panic("pihole: cannot spawn pihole watchdog");
```

The pihole task, the pihole watchdog (`piwd`), the kernel watchdog
(`kwd`), and the framebuffer status panel all start normally. The
status panel shows `Status: no NIC` (the existing `net_status_str()`
already returned that string when `net_present()` was false; the v1.3
boot path just never let the box reach it).

The DNS responder calls into `net_proto_tick` / `net_poll`, both of
which already early-return when `net_present()` is false — verified
by reading `src/kernel/net.c` at this snapshot. So the responder
loop runs but never receives or sends a packet. Queries don't get
answered (there's no NIC), but the kernel doesn't panic and the box
doesn't reboot.

If the operator then attaches a NIC and reboots the VM — without
touching the disk or the ISO — DNS service comes up cleanly. No
re-install, no rebuild, no log-grovelling for a "kernel bug" that
wasn't.

### What this looks like

On the noVNC console, the framebuffer status panel renders with:

```
SmolOS Pi-hole Edition v1.4
Status: no NIC
Blocklist: 30007 entries
Queries: 0  Blocked: 0  Upstream: 0
```

On serial:

```
=== SmolOS Pi-hole Edition v1.4 booting (build <date>) ===
[boot] fb=<addr> WxH bpp=N flags=0xN
...
[boot] warning: no NIC detected — pihole running offline (install virtio-net-pci for DNS service)
[pihole] init: blocklist=30007 entries, forward slots=32
[smolfs] mounted, ...
[kwd] kernel alive: uptime=30s heap=...
[piwd] pihole alive: queries=0 blocked=0 upstream=0
[piwd] pihole alive: queries=0 blocked=0 upstream=0
...
```

`piwd` keeps heart-beating; `kwd` keeps heart-beating. Ctrl+Alt+Del
still reboots cleanly thanks to v1.3's panic-reboot infrastructure
(though v1.4 doesn't actually reach a panic in the no-NIC case).

## P2. Version bump to 1.4  (`include/smolos/version.h`, `iso_root/BOOT.TXT`)

`SMOLOS_VERSION_MINOR` / `SMOLOS_VERSION_STR` go from `3` / `"1.3"`
to `4` / `"1.4"`. The status panel header, the serial boot banner,
the seed-file content, the generated `VERSION.TXT`, and the `.iso` /
`.img` filenames all pick that up automatically. `iso_root/BOOT.TXT`'s
recovery section now references v1.4 instead of v1.3.

## What does NOT change vs pihole-v1.3

- DNS responder code (`pihole.c`).
- 30 007-entry blocklist (StevenBlack/hosts derived, baked at build
  time).
- Forward table (32 slots), suffix-match logic, NXDOMAIN-on-timeout
  behaviour.
- Status panel layout (only the Status line text changes when no NIC
  is present, which was already supported).
- `piwd` 30 s heartbeat-stall reboot, `kwd` 20 s PIT-IRQ-stall reboot.
- DHCP renewal at the 50 % lease mark — when a NIC IS present.
- Disk image size (16 MiB), partition table (`type=0xDA` at sector
  2048 covering 30 720 sectors), SmolFS layout.
- `make pihole` / `make PIHOLE=1` invocation.
- Stage2 disk diag, panic register dump, BIOS E820 honoring, VESA→
  text fallback — all v1.3 hardening intact.

## Behaviour matrix

| Scenario                                    | pihole-v1.3 | pihole-v1.4                                |
| ------------------------------------------- | ----------- | ------------------------------------------ |
| `virtio-net-pci` attached, link up          | Boots, serves DNS | Boots, serves DNS (unchanged)        |
| `virtio-net-pci` attached, link down        | Boots, serves nothing, DHCP retries | Boots, serves nothing, DHCP retries (unchanged) |
| No NIC attached at all                      | **Panic at boot** | Boots offline, status panel shows `no NIC`, queries unanswered |
| Wrong NIC model (e1000, rtl8139)            | **Panic at boot** | Boots offline (driver only knows virtio-net-pci) |
| `net_task` spawn fails (resource exhaustion)| **Panic at boot** | Warning on serial, pihole task still spawns |

The only "boot failure" scenarios left in pihole-v1.4 are:
spawning the pihole main task itself fails, or spawning `piwd` fails —
both indicate a broken kernel build, not a misconfigured VM, so a
panic is still the right behaviour there.

## Known issues remaining

- BIOS-only.
- Single CPU.
- ATA PIO is still synchronous.
- No TCP / DoH / DoT.
- Networking, when present, still requires `virtio-net-pci`.
- SMAP detected but not enforced.
- VBE 1.x BIOSes drop into the text-mode fallback (no status panel
  but the responder still runs — just with no NIC, since this is
  the offline mode, the responder runs but answers nothing).
- No web UI.
- No persistent runtime override.
- Stats reset on reboot.
