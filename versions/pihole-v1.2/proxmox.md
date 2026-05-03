# SmolOS Pi-hole Edition v1.2 — Proxmox VM spec

**This image targets Proxmox (and plain QEMU/KVM) only.** v1.2 does
not boot on real hardware: the bootloader assumes 512-byte IDE
sectors and the network stack is wired to the QEMU `virtio-net-pci`
device. There is no real-hardware build path.

The disk image is 16 MiB and carries a real DOS partition table —
the SmolFS region appears as partition 1 (`type=0xDA`) starting at
sector 2048, covering 30 720 sectors. Image shape is identical to
pihole-v1.1: bootloader at sector 0–1, stage2 at 1–64, kernel at
65–1088 (slightly larger than pihole-v1.1 due to the v1.2
hardening + `kwd` task), SmolFS at 2048–18560.

## Full VM spec (copy-paste)

| Field          | Value                                                   |
| -------------- | ------------------------------------------------------- |
| BIOS           | SeaBIOS (NOT OVMF / UEFI — SmolOS will not boot)        |
| Machine        | `pc` (i440fx). `q35` works too.                         |
| CPU            | 1 socket × 1 core, type `kvm64` (or `host` if KVM). SMEP-capable hosts get the new memory protections enabled at boot; SMEP-less hosts boot fine without them. |
| RAM            | 1024 MiB minimum. Less and the kheap may not be able to grow under DHCP-renewal pressure. |
| Boot order     | CD-ROM first, then IDE disk                             |
| CD-ROM (ide2)  | `local:iso/smolos-pihole-v1.2.iso`                      |
| Hard disk      | IDE bus, ide0 — at least **16 MiB**. The shipped `.img` is exactly that size. v1.2 runs an automatic fsck if the previous mount was unclean. |
| Network device | **virtio-net-pci**, **bridged (vmbr0)**. Required: the Pi-hole edition refuses to boot without a NIC. v1.2 will detect link-up/down transitions and re-DHCP cleanly. |
| Display        | std (default). The framebuffer status panel renders here; Proxmox's noVNC viewer is the operator UI. |
| Serial port 0  | **Strongly recommended.** v1.2 emits panic messages directly to COM1 byte-by-byte before any printf/gfx, so even a panic caused by a corrupted printf or a wedged framebuffer mapping still tells the operator what happened over serial. The new `kwd` task also writes a heartbeat (`[kwd] kernel alive: …`) every 30 s. |
| Keyboard       | en-us (PS/2 emulated) — only used during shutdown.      |
| Mouse          | PS/2 (unused, but the kernel still initialises it).    |

## Networking

The Pi-hole edition needs **DHCP-bridged networking** so:

1. It gets a real LAN IP address that downstream clients can configure.
2. It learns an upstream DNS server from DHCP option 6.

The default Proxmox `vmbr0` bridge does both as long as your upstream
LAN runs DHCP. Static-IP configuration is not supported.

**v1.2 specific:** the box renews its lease at the 50% mark
(default 30 minutes for a 1-hour lease) and drops the bound state on
link-down, so a brief carrier loss followed by recovery
re-acquires cleanly. Long-uptime sinkholes no longer fall off the
network when the upstream DHCP server cycles them.

## Importing the raw image

```
qm importdisk <vmid> smolos-pihole-v1.2.img <storage-pool>
qm set <vmid> --ide0 <storage-pool>:vm-<vmid>-disk-0
qm set <vmid> --boot order=ide0
```

Proxmox's `importdisk` may resize the volume to a storage-pool
default, but only sectors 2048..18560 of it ever get written by the
running OS. The MBR partition entry covers up to sector 32767 of
the imported file — anything past that is unused.

## Known to work

- Proxmox VE 8.x with SeaBIOS, kvm64 CPU, virtio-net, IDE disk.
- QEMU 7.x and 8.x with the equivalent CLI:
  ```
  qemu-system-x86_64 \
      -drive format=raw,file=smolos-pihole-v1.2.img,if=ide \
      -m 1024 \
      -nic user,model=virtio-net-pci,hostfwd=udp::5353-:53 \
      -serial stdio \
      -boot order=c
  ```
  In QEMU's slirp default the VM gets `10.0.2.15` and the upstream
  DNS is `10.0.2.3`. Test from the host:
  ```
  dig @127.0.0.1 -p 5353 ads.googlesyndication.com   # 0.0.0.0
  dig @127.0.0.1 -p 5353 doubleclick.net              # 0.0.0.0
  dig @127.0.0.1 -p 5353 telemetry.microsoft.com      # 0.0.0.0
  dig @127.0.0.1 -p 5353 example.com                  # forwarded
  ```

## Known to NOT work

- **Real hardware.** Not a supported target.
- OVMF / UEFI — the bootloader is BIOS-only.
- USB-only network adapters — the driver is virtio-net-pci specifically.
- Less than 1 GiB RAM — kheap may not be able to grow under sustained
  DHCP / DNS load.
- TCP-only resolvers (port 53/tcp) — UDP-only stack.
- Pointing a DNS-over-HTTPS / DNS-over-TLS client at the VM — same
  reason; only port 53 plain UDP is implemented.

## Verifying it works

After the VM boots and the panel shows `Status: online`:

1. From any host on the same LAN as the VM:
   ```
   dig @<vm-ip> ads.googlesyndication.com
   ```
   Expected `;; ANSWER SECTION: ads.googlesyndication.com. 60 IN A 0.0.0.0`.
2. The status panel shows `Blocklist: 30007 entries`.
3. Watch the status panel — `Queries`, `Blocked`, `Recent queries`
   should all increment as clients send queries.
4. Check the serial log:
   ```
   qm terminal <vmid>
   ```
   You'll see, in addition to the `[pihole] status=…` line every 5
   seconds, the new v1.2 lines:
   ```
   [cpu] prot: WP=on NXE=on SMEP=on SMAP=detected,off
   [smolfs] mounted, magic ok, … (clean|was dirty)
   [kwd] kernel alive: uptime=Ns heap=AK/BK              (every 30 s)
   ```
