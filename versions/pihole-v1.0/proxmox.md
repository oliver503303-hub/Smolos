# SmolOS Pi-hole Edition v1.0 — Proxmox VM spec

The shipped `smolos-pihole-v1.0.iso` is the same shape as the desktop v1.0 ISO
(BIOS, no UEFI, El-Torito CD), so the VM spec is essentially identical
— only the *boot behaviour* changes. No login, no desktop; the VM
boots in a few seconds straight into the DNS sinkhole status panel.

## Full VM spec (copy-paste)

| Field          | Value                                                   |
| -------------- | ------------------------------------------------------- |
| BIOS           | SeaBIOS (NOT OVMF / UEFI — SmolOS will not boot)        |
| Machine        | `pc` (i440fx). `q35` works too.                         |
| CPU            | 1 socket × 1 core, type `kvm64` (or `host` if KVM)      |
| RAM            | 1024 MiB (v1.0 PMM cap; less and `kheap_init` panics)   |
| Boot order     | CD-ROM first, then IDE disk                             |
| CD-ROM (ide2)  | `local:iso/smolos-pihole-v1.0.iso` (the v1.0 image from this folder)|
| Hard disk      | IDE bus, ide0 — 32 GiB. Unformatted is fine; SmolFS auto-formats on first mount, but the Pi-hole edition doesn't *need* it (no persistent state in v1.0). The disk is reserved for future blocklist persistence. |
| Network device | **virtio-net-pci**. **Bridged (vmbr0).** Required: the Pi-hole edition refuses to boot without a NIC. The bridge gives the VM an L2 presence on your LAN so other hosts can point their DNS at it. |
| Display        | std (default). The framebuffer status panel is rendered here; Proxmox's noVNC viewer is the operator UI. |
| Serial port 0  | **Recommended.** Proxmox: Hardware → Add → Serial Port. The kernel writes a status line every 5 s and a per-query log to COM1. `qm terminal <vmid>` from the host shell attaches you to it. |
| Keyboard       | en-us (PS/2 emulated) — only used during shutdown.      |
| Mouse          | PS/2 (unused, but the kernel still initialises it).    |

## Networking

The Pi-hole edition needs **DHCP-bridged networking** so:

1. It gets a real LAN IP address that downstream clients can configure.
2. It learns an upstream DNS server from DHCP option 6.

The default Proxmox `vmbr0` bridge does both as long as your upstream
LAN runs DHCP. If you'd rather pin a static IP, that's not supported
in v1.0 — see the `pihole-v1.x` roadmap in `changes.md`.

## Known to work

- Proxmox VE 8.x with SeaBIOS, kvm64 CPU, virtio-net, IDE disk.
- QEMU 7.x and 8.x with the equivalent CLI:
  ```
  qemu-system-x86_64 \
      -drive format=raw,file=smolos-pihole-v1.0.img,if=ide \
      -m 1024 \
      -nic user,model=virtio-net-pci,hostfwd=udp::5353-:53 \
      -serial stdio \
      -boot order=c
  ```
  In QEMU's slirp default the VM gets `10.0.2.15` and the upstream
  DNS is `10.0.2.3`. Test from the host:
  ```
  dig @127.0.0.1 -p 5353 ads.googlesyndication.com   # 0.0.0.0
  dig @127.0.0.1 -p 5353 example.com                 # forwarded
  ```

## Known to NOT work

- OVMF / UEFI — the bootloader is BIOS-only.
- USB-only network adapters — the driver is virtio-net-pci specifically.
- Less than 1 GiB RAM — `kheap_init` panics during boot.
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
2. Watch the status panel — `Queries`, `Blocked`, `Recent queries`
   should all increment.
3. Check the serial log:
   ```
   qm terminal <vmid>
   ```
   You'll see `[pihole] status=online ip=... q=N blk=N fwd=N fail=N up=Ns`
   every five seconds.
