# SmolOS v1.4 — changes vs v1.3

A small, focused release. One behavioural fix in the shared kernel
tree (Pi-hole no longer panics on a missing NIC) plus the version-
macro propagation for the two strings v1.3 missed. Desktop edition
runtime behaviour is unchanged.

On-disk SmolFS layout is unchanged — v1.3 disks mount in v1.4 and
vice versa. All changes are kernel-only.

## 1. No-NIC boot is no longer fatal  (`src/kernel/kernel.c`)

The Pi-hole edition's boot path used to refuse to come up when
`net_present()` was false:

```c
// v1.3
if (!net_present())
    panic("pihole: no NIC detected — install virtio-net-pci");
if (!task_spawn_kernel("net", net_task, 0))
    panic("pihole: cannot spawn net task");
```

A common operator mistake — forgetting `-nic user,model=virtio-net-pci`
or attaching a non-virtio NIC — produced a full-screen panic dump.
That made misconfiguration look like a kernel bug.

v1.4 replaces the panic with a graceful warning + degraded boot:

```c
// v1.4
if (!net_present()) {
    kprintf("[boot] warning: no NIC detected — pihole running offline "
            "(install virtio-net-pci for DNS service)\n");
} else if (!task_spawn_kernel("net", net_task, 0)) {
    kprintf("[boot] warning: net task spawn failed, continuing offline\n");
}
if (!task_spawn_kernel("pihole", pihole_main_task, 0))
    panic("pihole: cannot spawn main task");
if (!task_spawn_kernel("piwd", pihole_watchdog_task, 0))
    kprintf("[boot] warning: pihole watchdog spawn failed\n");
```

This is safe at runtime because the rest of the Pi-hole code path
already handles a no-NIC state cleanly:

- `net_status_str()` returns `"no NIC"` when `net_present()` is
  false (`net_proto.c:691`).
- `net_proto_tick()` early-returns without a NIC (`net_proto.c:762`).
- `net_poll()` is a no-op without a NIC.
- `draw_panel()` reads `net_local_ip()` / `net_gateway_ip()` /
  `net_dns_ip()`, all of which return zeroed values when offline.
  The status panel renders `Status: no NIC`, `IP: 0.0.0.0` and zero
  query stats.
- `pihole_watchdog_task` (`piwd`) only watches the `g_heartbeat`
  counter — it doesn't depend on the network.

The Desktop edition was already graceful (`if (net_present() &&
!task_spawn_kernel("net", net_task, 0)) …`); its boot path is
unchanged.

## 2. Version macro propagation  (`src/kernel/tshell.c`, `iso_root/BOOT.TXT`)

`include/smolos/version.h` is the single source of truth, but v1.3
left two user-visible strings hardcoded:

- `tshell.c:122` — text-mode recovery shell printed `"This is the
  v1.3 text-mode fallback."`. Now uses `SMOLOS_VERSION_TAG`.
- `iso_root/BOOT.TXT:54` — recovery doc said `"SmolOS v1.3 falls
  back to VGA text mode 0x03 …"`. Bumped to `v1.4`.

Historical version comments in `stage2.asm` and `CHANGELOG.TXT` are
left as-is — those document which release introduced a feature and
should not drift.

## What does NOT change

- `src/boot/boot.asm` (stage1) and `src/boot/stage2.asm` are
  byte-for-byte identical to v1.3.
- App set, chrome, palette, syscall numbers.
- Disk image size (16 MiB), MBR partition table, SmolFS layout,
  block / inode geometry.
- Build toolchain (host gcc + nasm + xorriso + python3) and all
  Makefile targets.
- Default username `ubuntu` for the GUI login. Text-mode auto-login
  uses `user`.

## Known issues remaining

Same set as v1.3:

- BIOS-only.
- Single CPU.
- ATA PIO still synchronous (v1.2's wall-clock timeout still
  applies).
- No TCP.
- Requires `virtio-net-pci` for the Network app and the Pi-hole DNS
  service. The new behaviour in v1.4 just means absence is
  diagnosable instead of fatal — actually serving DNS still requires
  a virtio NIC.
- SMAP detected but not enforced.
- VBE 1.x BIOSes drop into the text-mode fallback (no GUI). This is
  the intended design.
