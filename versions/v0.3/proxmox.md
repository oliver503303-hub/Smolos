# Running SmolOS v0.3 in Proxmox

Setup is identical to v0.2 — see `versions/v0.2/proxmox.md` for the
full walkthrough. The short version:

1. Upload `versions/v0.3/smolos-win98-v0.3.iso` to a Proxmox ISO storage.
2. **Create VM**:
   - BIOS: **SeaBIOS** (not OVMF).
   - Machine: **i440fx** (default).
   - Disk: optionally attach the `smolos-win98-v0.3.img` (imported via
     `qm importdisk`) as IDE 0 for SmolFS persistence. Otherwise
     remove the default SCSI disk.
   - CPU: 1 core, `kvm64`.
   - Memory: 256 MiB.
   - Network: Bridge (e.g. `vmbr0`) with model **VirtIO**.
3. Boot the VM. Login user is `user`, press Enter.
4. Open the **Network** app to verify DHCP brought the link up.

There are no new boot-time considerations in v0.3.

## What changed at boot

- The pre-scheduler `task_sleep_ms` fallback now has a guard so it
  cannot deadlock if it's invoked before PIT IRQs are unmasked. In
  practice no early-boot code calls it, but the guard is there.
- BSS is zeroed in `_start` (since v0.2). No behavioural difference
  on QEMU/Proxmox — they zero RAM anyway — but it makes the OS
  trustworthy on real hardware too.

## If something breaks

Boot v0.2 from `versions/v0.2/smolos-win98-v0.3.iso` and confirm whether the
issue is also present there. If v0.2 is fine and v0.3 is broken,
that's a regression — open an issue with the serial-console output
attached.
