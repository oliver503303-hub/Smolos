# SmolOS Pi-hole Edition v1.4 — Proxmox VM spec

**This image targets Proxmox (and plain QEMU/KVM) only.** v1.4 does
not boot on real hardware: the bootloader assumes 512-byte IDE
sectors and the network stack is wired to the QEMU `virtio-net-pci`
device. There is no real-hardware build path.

The disk image is 16 MiB and carries a real DOS partition table —
the SmolFS region appears as partition 1 (`type=0xDA`) starting at
sector 2048, covering 30 720 sectors. Image shape is identical to
pihole-v1.2 (bootloader at sector 0, stage2 at 1–64, kernel at
65–1088, SmolFS at 2048–18560), but the SmolFS region is now
**pre-formatted on the host** by `tools/mkfs.smolfs` and seeded
with the v1.4 doc set.

## Full VM spec (copy-paste)

| Field          | Value                                                   |
| -------------- | ------------------------------------------------------- |
| BIOS           | SeaBIOS (NOT OVMF / UEFI — SmolOS will not boot)        |
| Machine        | `pc` (i440fx). `q35` works too.                         |
| CPU            | 1 socket × 1 core, type `kvm64` (or `host` if KVM). SMEP-capable hosts get the v1.2 memory protections enabled at boot; SMEP-less hosts boot fine without them. |
| RAM            | 1024 MiB minimum. Less and the kheap may not be able to grow under DHCP-renewal pressure. **v1.4 honours the BIOS E820 map**, so the visible PMM size on Proxmox will reflect the BIOS's view (typically slightly less than 1 GiB after carve-outs). |
| Boot order     | CD-ROM first, then IDE disk                             |
| CD-ROM (ide2)  | `local:iso/smolos-pihole-v1.4.iso`                      |
| Hard disk      | IDE bus, ide0 — at least **16 MiB**. The shipped `.img` is exactly that size. SmolFS is pre-seeded; v1.2's mount-time fsck still applies if the previous mount was unclean. |
| Network device | **virtio-net-pci**, **bridged (vmbr0)**. Required: the Pi-hole edition refuses to boot without a NIC. v1.2's link-up/down DHCP renew still applies. |
| Display        | std (default). The framebuffer status panel renders here; Proxmox's noVNC viewer is the operator UI. **If the host's BIOS rejects every VBE LFB mode, v1.4 falls back to VGA text mode 0x03 — DNS still works, the status panel just doesn't render.** |
| Serial port 0  | **Strongly recommended.** v1.4 emits the usual heartbeat (`[kwd] kernel alive: …`, `[piwd] pihole alive: …`) every 30 s, and on a panic now writes a full register dump (RAX..R15, CRn, RIP+16, RBP backtrace) to COM1 followed by `system halted - press Ctrl+Alt+Del to reboot`. The Ctrl+Alt+Del actually reboots even from inside a panic state (direct PS/2 polling, no IRQ infrastructure required). |
| Keyboard       | en-us (PS/2 emulated) — used only during shutdown / panic-reboot. |
| Mouse          | PS/2 (unused, but the kernel still initialises it).    |

## v1.4-specific notes

- **No-NIC boot is no longer fatal.** The headline change for v1.4.
  pihole-v1.3 panicked with `pihole: no NIC detected — install
  virtio-net-pci` if `net_present()` returned false. v1.4 logs
  `[boot] warning: no NIC detected — pihole running offline …`
  and boots; the framebuffer status panel renders with
  `Status: no NIC` and zero stats. Useful when you want to confirm
  a Proxmox VM template comes up correctly before wiring up the NIC,
  or when a virtio-net device fails enumeration mid-deploy.

## Inherited from v1.3

- **BIOS memory map honored.** v1.4 reads INT 15h E820 in stage2 and
  passes the BIOS map to the kernel. PMM only frees frames the BIOS
  marked usable, so PCI MMIO holes / ACPI reclaim regions stay
  reserved instead of being handed to apps. Expect serial lines:
  ```
  [pmm] e820[0] 0x0..0x9f000 len=636 KiB type=1 (usable)
  [pmm] e820[1] 0x9f000..0xa0000 len=4 KiB type=2 (reserved)
  ...
  [pmm] e820 freed N frames (M MiB usable in [0x400000..0x40000000))
  ```
  Slightly less RAM than v1.2 reported, but it's the honest number.
- **VESA-fail recovery.** If your Proxmox display config doesn't
  expose a usable VBE LFB mode, v1.4 boots into VGA text 0x03 and
  the DNS responder still serves queries normally. The Proxmox
  noVNC console will show a text-mode screen instead of the
  graphical status panel. Check serial for `[boot] fb=0xb8000
  80x25 0bpp flags=0x1`.
- **Operator-grade panic.** A panic now prints the full register
  set + RIP code + backtrace to BOTH serial and the screen. For a
  headless sinkhole, the serial dump is the actionable artifact.
- **Stage2 disk diag.** A flaky CD-from-Proxmox-ISO no longer fails
  with bare `AH=20`; v1.4 prints drive / lba / count / ah / retry
  on a 5-line block.

## Networking

The Pi-hole edition needs **DHCP-bridged networking** so:

1. It gets a real LAN IP address that downstream clients can configure.
2. It learns an upstream DNS server from DHCP option 6.

The default Proxmox `vmbr0` bridge does both as long as your upstream
LAN runs DHCP. Static-IP configuration is not supported.

DHCP renewal at the 50 % lease mark (RFC 2131 T1) and link-down
recovery are inherited from v1.2 and unchanged.

## Importing the raw image

```
qm importdisk <vmid> smolos-pihole-v1.4.img <storage-pool>
qm set <vmid> --ide0 <storage-pool>:vm-<vmid>-disk-0
qm set <vmid> --boot order=ide0
```

Proxmox's `importdisk` may resize the volume to a storage-pool
default, but only sectors 2048..18560 of it ever get written by the
running OS.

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
   seconds, the v1.2/v1.4 lines:
   ```
   [pmm] e820[k] ... type=N (usable|reserved|...)        (boot only)
   [pmm] e820 freed N frames (M MiB usable...)           (boot only)
   [cpu] prot: WP=on NXE=on SMEP=on SMAP=detected,off
   [smolfs] mounted, magic ok, … (clean|was dirty)
   [kwd] kernel alive: uptime=Ns heap=AK/BK              (every 30 s)
   [piwd] pihole alive: queries=N blocked=N upstream=N   (every 30 s)
   ```
