# SmolOS Pi-hole Edition v2.0 — Proxmox VM spec

**This image targets Proxmox (and plain QEMU/KVM) only.** v2.0 does
not boot on real hardware: the bootloader assumes 512-byte IDE
sectors and the network stack is wired to the QEMU `virtio-net-pci`
device.

The disk image is 16 MiB and carries a real DOS partition table —
the SmolFS region appears as partition 1 (`type=0xDA`) starting at
sector 2048, covering 30 720 sectors. Image shape is identical to
pihole-v1.4.

## Full VM spec (copy-paste)

| Field          | Value                                                   |
| -------------- | ------------------------------------------------------- |
| BIOS           | SeaBIOS (NOT OVMF / UEFI — SmolOS will not boot)        |
| Machine        | `pc` (i440fx). `q35` works too.                         |
| CPU            | 1 socket × 1 core, type `kvm64` (or `host` if KVM)      |
| RAM            | 1024 MiB minimum.  v2's heap-using subsystems (cache, qdb, audit, lease table) cost ~600 KiB at peak; 1 GiB has plenty of headroom. |
| Boot order     | CD-ROM first, then IDE disk                             |
| CD-ROM (ide2)  | `local:iso/smolos-pihole-v2.0.iso`                      |
| Hard disk      | IDE bus, ide0 — at least **16 MiB**.                    |
| Network device | **virtio-net-pci**, **bridged (vmbr0)**. *Recommended*. v1.4's offline-mode behaviour carries forward — boot without a NIC still works, the box just runs in degraded mode (no DNS, no web UI). |
| Display        | std (default). The framebuffer status panel renders here; Proxmox's noVNC viewer is the operator UI. v1.3's VESA→text fallback applies. |
| Serial port 0  | **Strongly recommended.** Heartbeats, audit log tee, and v2 module banners all go to COM1. On a panic the v1.3 register dump goes here too. |
| Keyboard       | en-us (PS/2 emulated) — used only during shutdown / panic-reboot. |
| Mouse          | PS/2 (unused, but the kernel still initialises it).    |

## v2.0-specific notes

- **Boot banner.** `=== SmolOS Pi-hole Edition v2.0 booting (build
  <date>) ===` from the version macros.
- **Status panel header.** `SmolOS Pi-hole Edition v2.0` from the
  same macros. The blocklist line now reads
  `Blocklist: 30007 entries (+N runtime)` and a new line under it
  shows `Cache: M/128 hits=H`.
- **HTTP web UI / setup screen on port 80.** Once DHCP binds and the
  v2 modules initialise, `http://<vm-ip>/` serves a full setup page:
  status, runtime blocklist (add/remove), client policy groups
  (add/remove), DHCP server config + enable toggle, admin password
  change, recent queries, audit log. JSON `/api/stats` endpoint is
  available for monitoring tooling. HTTP-only — TLS is not
  implemented in v2.0.
- **Web UI auth.** HTTP Basic, user `admin`, password loaded from
  the SmolFS file `pihole2-admin.pw` (one line, trimmed). If the
  file is missing the default password `pihole` is used and a
  warning prints on serial. **Set a real password before exposing
  the UI on a network you don't fully control.**
- **Audit log.** Every admin action prints to serial as
  `[audit] <unix> <actor> <action> <detail>` and is appended to
  SmolFS `audit.log` every 30 s.
- **DHCP server.** Off by default. Configure + enable via the web UI
  (DHCP section: pool low/high, subnet, gateway, lease seconds, then
  the toggle). The state machine + lease table are real; the wire-side
  RX dispatch from `net_proto.c::handle_udp` is the one remaining
  one-line wiring patch documented in `BUILD.md`.

## Networking

The Pi-hole edition's **job** still requires DHCP-bridged virtio-net.
v2.0 doesn't change that. The default Proxmox `vmbr0` bridge with
DHCP available remains the recommended config. Static-IP
configuration is not supported.

## Importing the raw image

```
qm importdisk <vmid> smolos-pihole-v2.0.img <storage-pool>
qm set <vmid> --ide0 <storage-pool>:vm-<vmid>-disk-0
qm set <vmid> --boot order=ide0
```

> **No pre-built image ships in this folder.** Build it from
> `BUILD.md` first, then `qm importdisk` the result.

## Known to work

- Proxmox VE 8.x with SeaBIOS, kvm64 CPU, virtio-net, IDE disk.
- QEMU 7.x and 8.x with the equivalent CLI:
  ```
  qemu-system-x86_64 \
      -drive format=raw,file=smolos-pihole-v2.0.img,if=ide \
      -m 1024 \
      -nic user,model=virtio-net-pci,hostfwd=udp::5353-:53,hostfwd=tcp::8080-:80 \
      -serial stdio \
      -boot order=c
  ```
- QEMU with **no** `-nic` line at all, to verify offline mode (same
  behaviour as v1.4).

## Known to NOT work

- **Real hardware.** Not a supported target.
- OVMF / UEFI — the bootloader is BIOS-only.
- USB-only network adapters — the driver is virtio-net-pci
  specifically.
- Less than 1 GiB RAM.
- DNS-over-HTTPS / DNS-over-TLS clients pointed at the VM (UI hooks
  exist; the TLS layer doesn't).
- HTTPS to the web UI (HTTP-only).
- DNSSEC validation by downstream — AD bit always 0.
- The DHCP server in production — RX wiring is the one-line follow-up
  patch documented in `BUILD.md` / `README.md`.

## Verifying it works

After the VM boots and the panel shows `Status: online`:

1. From any host on the same LAN as the VM:
   ```
   dig @<vm-ip> ads.googlesyndication.com
   ```
   Expected `;; ANSWER SECTION: ads.googlesyndication.com. 60 IN A 0.0.0.0`.
2. Run `dig @<vm-ip> ads.googlesyndication.com` a second time —
   the v2 cache should serve from RAM and the cache-hit counter on
   the status panel ticks up.
3. Browse `http://<vm-ip>/` — full setup screen loads. Try editing
   the runtime blocklist; add a domain (e.g. `nytimes.com`) and
   `dig @<vm-ip> nytimes.com` from another host on the LAN — should
   return `0.0.0.0`. Remove it from the UI; re-`dig` returns the
   real upstream answer.
4. The status panel header reads `SmolOS Pi-hole Edition v2.0` and
   `Blocklist: 30007 entries (+0 runtime)`.
5. Check the serial log:
   ```
   qm terminal <vmid>
   ```
   In addition to v1.x's `[pihole] status=…` heartbeat, v2 emits:
   ```
   [pihole2] v2.0 subsystems online: cache(N/128) policy(0) ...
   [pihole2/webui] listening on http://<ip>:80/  (TLS not implemented)
   [pihole2/dnssec] stub — validation disabled, AD always 0
   [pihole2/ipv6] link-local fe80::...
   [audit] <ts> system init pihole2 audit log online
   ```

## Verifying offline mode

Boot the same `.img` with no NIC attached. The status panel says
`Status: no NIC`, `[boot] warning: no NIC detected — pihole running
offline ...` is logged, and the v2 modules still initialise (cache,
audit, qdb work). The web UI listener registers but is unreachable
because there's no IP.
