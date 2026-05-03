# Running SmolOS v0.4 in Proxmox

Setup is identical to v0.3 — see `versions/v0.3/proxmox.md` for the
full walkthrough. The short version:

1. Upload `versions/v0.4/smolos.iso` to a Proxmox ISO storage.
2. **Create VM**:
   - BIOS: **SeaBIOS** (not OVMF).
   - Machine: **i440fx** (default).
   - Disk: optionally attach the `smolos.img` (imported via
     `qm importdisk`) as IDE 0 for SmolFS persistence. Otherwise
     remove the default SCSI disk.
   - CPU: 1 core, `kvm64`.
   - Memory: 256 MiB.
   - Network: Bridge (e.g. `vmbr0`) with model **VirtIO**.
3. Boot the VM. Login user is `user`, press Enter.
4. Open the **Network** app to verify DHCP brought the link up.

## What changed at boot

- A failure to spawn the idle, WM, or net task at boot now fires a
  visible `KERNEL PANIC` instead of silently continuing into a wedged
  state. If you see `boot: cannot spawn idle task` you've hit a real
  resource issue (TASK_MAX or stack pool exhausted) — file a bug.
- `pit_init(hz)` now sanitises the requested rate. We still ask for
  100 Hz, but a corrupted arg won't divide-by-zero.

There are no new boot-time considerations otherwise.

## If something breaks

Boot v0.3 from `versions/v0.3/smolos.iso` and confirm whether the
issue is also present there. If v0.3 is fine and v0.4 is broken,
that's a regression — open an issue with the serial-console output
attached.
