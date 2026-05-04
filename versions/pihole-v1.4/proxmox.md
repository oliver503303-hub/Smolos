# SmolOS Pi-hole Edition v1.4 — Proxmox VM spec

**This image targets Proxmox (and plain QEMU/KVM) only.** v1.4 does
not boot on real hardware: the bootloader assumes 512-byte IDE
sectors and the network stack is wired to the QEMU `virtio-net-pci`
device.

The disk image is 16 MiB and carries a real DOS partition table —
the SmolFS region appears as partition 1 (`type=0xDA`) starting at
sector 2048, covering 30 720 sectors. Image shape is identical to
pihole-v1.3.

## Full VM spec (copy-paste)

| Field          | Value                                                   |
| -------------- | ------------------------------------------------------- |
| BIOS           | SeaBIOS (NOT OVMF / UEFI — SmolOS will not boot)        |
| Machine        | `pc` (i440fx). `q35` works too.                         |
| CPU            | 1 socket × 1 core, type `kvm64` (or `host` if KVM)      |
| RAM            | 1024 MiB minimum.                                       |
| Boot order     | CD-ROM first, then IDE disk                             |
| CD-ROM (ide2)  | `local:iso/smolos-pihole-v1.4.iso`                      |
| Hard disk      | IDE bus, ide0 — at least **16 MiB**.                    |
| Network device | **virtio-net-pci**, **bridged (vmbr0)**. *Recommended* — but as of v1.4 the box also boots without it (offline mode, no DNS service). The Pi-hole edition no longer refuses to boot when no NIC is present; it warns on serial and renders `Status: no NIC` on the status panel. |
| Display        | std (default). The framebuffer status panel renders here; Proxmox's noVNC viewer is the operator UI. v1.3's VESA→text fallback applies. |
| Serial port 0  | **Strongly recommended.** Heartbeats and the v1.4 offline-mode warning both go to COM1 byte-by-byte; on a panic the v1.3 register dump goes here too. |
| Keyboard       | en-us (PS/2 emulated) — used only during shutdown / panic-reboot. |
| Mouse          | PS/2 (unused, but the kernel still initialises it).    |

## v1.4-specific notes

- **No-NIC boot is no longer fatal.** A VM started without a NIC,
  or with a non-virtio NIC, no longer panics with
  `pihole: no NIC detected — install virtio-net-pci`. Instead it
  logs:
  ```
  [boot] warning: no NIC detected — pihole running offline (install virtio-net-pci for DNS service)
  ```
  on serial and the screen, then continues into `pihole_main_task`.
  The status panel renders with `Status: no NIC` and the watchdogs
  heartbeat normally. Attaching `virtio-net-pci` and rebooting the
  VM brings DNS service up cleanly — no rebuild, no reinstall.
- **Boot banner.** `=== SmolOS Pi-hole Edition v1.4 booting (build
  <date>) ===` from the version macros.
- **Status panel header.** `SmolOS Pi-hole Edition v1.4` from the
  same macros.
- **Everything else from pihole-v1.3 carries over:** BIOS E820
  honored, VESA→text fallback (DNS still serves without a
  framebuffer when a NIC IS present), panic dump with full register
  state, structured stage2 disk diag, host-pre-formatted SmolFS,
  30 007-entry blocklist.

## Networking

The Pi-hole edition's **job** still requires DHCP-bridged virtio-net.
What changed in v1.4 is that the absence of one is no longer a
boot-time crash — it's a "this box can't do anything until you
attach a NIC, and here's a clear log line saying so."

The default Proxmox `vmbr0` bridge with DHCP available remains the
recommended config. Static-IP configuration is not supported.

## Importing the raw image

```
qm importdisk <vmid> smolos-pihole-v1.4.img <storage-pool>
qm set <vmid> --ide0 <storage-pool>:vm-<vmid>-disk-0
qm set <vmid> --boot order=ide0
```

## Known to work

- Proxmox VE 8.x with SeaBIOS, kvm64 CPU, virtio-net, IDE disk.
- QEMU 7.x and 8.x with the equivalent CLI:
  ```
  qemu-system-x86_64 \
      -drive format=raw,file=smolos-pihole-v1.4.img,if=ide \
      -m 1024 \
      -nic user,model=virtio-net-pci,hostfwd=udp::5353-:53 \
      -serial stdio \
      -boot order=c
  ```
- QEMU with **no** `-nic` line at all, to verify offline mode:
  ```
  qemu-system-x86_64 \
      -drive format=raw,file=smolos-pihole-v1.4.img,if=ide \
      -m 1024 -serial stdio
  ```
  Expect the offline-mode warning on serial; box does NOT panic.

## Known to NOT work

- **Real hardware.** Not a supported target.
- OVMF / UEFI — the bootloader is BIOS-only.
- USB-only network adapters — the driver is virtio-net-pci
  specifically.
- Less than 1 GiB RAM.
- TCP-only resolvers (port 53/tcp) — UDP-only stack.
- DNS-over-HTTPS / DNS-over-TLS clients pointed at the VM.

## Verifying it works

After the VM boots and the panel shows `Status: online`:

1. From any host on the same LAN as the VM:
   ```
   dig @<vm-ip> ads.googlesyndication.com
   ```
   Expected `;; ANSWER SECTION: ads.googlesyndication.com. 60 IN A 0.0.0.0`.
2. The status panel header reads `SmolOS Pi-hole Edition v1.4` and
   `Blocklist: 30007 entries`.
3. Watch the status panel — `Queries`, `Blocked`, `Recent queries`
   should all increment as clients send queries.
4. Check the serial log:
   ```
   qm terminal <vmid>
   ```
   You'll see, in addition to the `[pihole] status=…` line every 5
   seconds, the v1.2/v1.3 heartbeat lines:
   ```
   [pmm] e820[k] ... type=N (...)                        (boot only)
   [pmm] e820 freed N frames (...)                       (boot only)
   [cpu] prot: WP=on NXE=on SMEP=on SMAP=detected,off
   [smolfs] mounted, magic ok, ...
   [kwd] kernel alive: uptime=Ns heap=AK/BK              (every 30 s)
   [piwd] pihole alive: queries=N blocked=N upstream=N   (every 30 s)
   ```

## Verifying offline mode

Boot the same `.img` with no NIC attached. On serial expect:

```
=== SmolOS Pi-hole Edition v1.4 booting (build <date>) ===
...
[boot] warning: no NIC detected — pihole running offline (install virtio-net-pci for DNS service)
[pihole] init: blocklist=30007 entries, forward slots=32
...
[kwd] kernel alive: uptime=30s heap=...
[piwd] pihole alive: queries=0 blocked=0 upstream=0
```

The status panel says `Status: no NIC`. `dig` from a downstream
client times out (there's no NIC for the response to traverse).
Stop the VM, attach `virtio-net-pci`, start it back up — DNS works.
