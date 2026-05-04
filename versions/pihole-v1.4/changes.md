# SmolOS Pi-hole Edition v1.4 — changes vs pihole-v1.3

A small, focused release. One behavioural fix: the Pi-hole edition
no longer panics at boot if there's no virtio-net device attached.
Plus the version-macro propagation cleanup that v1.3 left half-
finished.

On-disk SmolFS layout, blocklist, partition table, and image size
are unchanged. v1.3 disks mount in v1.4 and vice versa.

## 1. No-NIC boot is no longer fatal  (`src/kernel/kernel.c`)

The Pi-hole boot path used to refuse to come up when `net_present()`
was false:

```c
// pihole-v1.3
if (!net_present())
    panic("pihole: no NIC detected — install virtio-net-pci");
if (!task_spawn_kernel("net", net_task, 0))
    panic("pihole: cannot spawn net task");
if (!task_spawn_kernel("pihole", pihole_main_task, 0))
    panic("pihole: cannot spawn main task");
if (!task_spawn_kernel("piwd", pihole_watchdog_task, 0))
    kprintf("[boot] warning: pihole watchdog spawn failed\n");
```

A common operator slip — forgetting `-nic user,model=virtio-net-pci`
on QEMU, attaching a non-virtio NIC, or booting a Proxmox VM whose
NIC was removed — produced a full-screen panic dump that looked
like a kernel bug.

v1.4 logs a warning and continues:

```c
// pihole-v1.4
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

The watchdog `piwd` is unchanged — it only watches the `g_heartbeat`
counter, not the network. The `kwd` kernel watchdog (which watches
the PIT IRQ stream) is also unchanged.

The Pi-hole code path tolerates a no-NIC state at runtime because:

- `net_status_str()` returns `"no NIC"` when `net_present()` is
  false (`net_proto.c:691`). The status panel header already shows
  this string.
- `net_proto_tick()` early-returns without a NIC (`net_proto.c:762`).
- `net_poll()` is a no-op without a NIC.
- `net_local_ip()` / `net_gateway_ip()` / `net_dns_ip()` all return
  zero when offline; `draw_panel()` prints `IP: 0.0.0.0`.
- `g_q_total` / `g_q_blocked` / `g_q_forwarded` / `g_q_failed` start
  at zero and stay there.
- `pihole_init()` just installs a UDP/53 hook; with no NIC nothing
  ever triggers it.

The Pi-hole watchdog (`piwd`) still calls `power_reboot()` (not
`panic()`) if the heartbeat stalls, so a wedged offline pihole
still self-recovers.

## 2. Last hardcoded version literals removed  (`src/kernel/tshell.c`, `iso_root/BOOT.TXT`)

`include/smolos/version.h` is the single source of truth, but v1.3
shipped two strings that hadn't been migrated to the macros:

- `tshell.c:122` — text-mode recovery shell printed
  `"This is the v1.3 text-mode fallback."`. Now uses
  `SMOLOS_VERSION_TAG`.
- `iso_root/BOOT.TXT:54` — recovery doc said
  `"SmolOS v1.3 falls back to VGA text mode 0x03 …"`. Bumped to
  `v1.4`.

Historical version mentions in `stage2.asm` boot comments and in
`CHANGELOG.TXT` are left as-is — those document which release
introduced which feature.

## What does NOT change

- DNS responder (`pihole.c`). Same matcher, same forwarder, same
  NXDOMAIN-on-timeout logic, same 32-slot forward table.
- 30 007-entry blocklist (StevenBlack/hosts derived).
- Status panel layout, colour palette, header, query log.
- `src/boot/boot.asm` (stage1) and `src/boot/stage2.asm` —
  byte-for-byte identical to pihole-v1.3.
- Disk image size (16 MiB), MBR partition table (type 0xDA),
  SmolFS layout.
- Build toolchain (host gcc + nasm + xorriso + python3).
- All v1.3 hardening: BIOS E820, VESA → text fallback, panic
  register dump, Ctrl+Alt+Del reboot, structured stage2 disk diag,
  `mkfs.smolfs` host pre-format.

## Known issues remaining

Same set as pihole-v1.3:

- BIOS-only.
- Single CPU.
- ATA PIO still synchronous (v1.2's wall-clock timeout still
  applies).
- No TCP / DoH / DoT — UDP/53 only.
- Requires `virtio-net-pci` to actually serve DNS. (v1.4 only makes
  the absence diagnosable; the DNS service itself still needs a
  virtio NIC.)
- SMAP detected but not enforced.
- No web UI, no persistent override of the compiled-in blocklist.
