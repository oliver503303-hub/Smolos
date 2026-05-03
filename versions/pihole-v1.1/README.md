# SmolOS Pi-hole Edition v1.1

Second release on the **`pihole-vMAJOR.MINOR`** line. Two big things
ship here:

1. **A real blocklist.** v1.0 used a 43-domain hardcoded array baked
   into the kernel binary. v1.1 replaces it with **30 000+ entries**
   sourced from the canonical
   [StevenBlack/hosts](https://github.com/StevenBlack/hosts) Pi-hole
   blocklist, downloaded at build time, suffix-deduped, and emitted as
   a flat NUL-separated blob into a generated header. The first time
   you boot it the panel will read **`Blocklist: 30007 entries`**
   instead of `43`. Subdomain matching still applies, so a single
   entry like `doubleclick.net` blocks every `*.doubleclick.net`.

2. **The "almost empty" disk-image footprint is fixed.** Same fixes
   as Ubuntu v1.1: image trimmed from 64 MiB to 16 MiB and a real
   MBR partition table written at sector 0. `fdisk -l` and `parted`
   now recognise the SmolFS region as partition 1, type `0xDA`
   (non-FS data), starting at LBA 2048. v1.0 was an unpartitioned
   raw blob.

The runtime behaviour is byte-compatible with v1.0 otherwise — same
DNS responder code, same status panel, same headless boot path.
Just a vastly bigger blocklist and a saner disk image.

## Headline numbers

| Metric                | v1.0           | v1.1                |
| --------------------- | -------------- | ------------------- |
| Blocklist entries     | 43             | **30 007**          |
| Blocklist source      | hardcoded      | StevenBlack/hosts   |
| Blocklist storage     | `const char *[]` pointer table | flat NUL-separated blob |
| Blocklist size in binary | ~1 KiB     | ~445 KiB            |
| Pi-hole kernel.bin    | ~57 KiB        | ~490 KiB            |
| Disk image            | 64 MiB         | 16 MiB              |
| MBR partition table   | none           | 1× type 0xDA, LBA 2048..32767 |

The blocklist is regenerable by anyone with internet access — the
generator script is shipped at `scripts/gen_blocklist.py` (also
inside the snapshot under `src/` for hermeticity, though strictly
speaking the script lives at the repo root). It downloads the live
StevenBlack list and rewrites `src/kernel/pihole_blocklist.h` in
place. Re-run before cutting a future release if you want a
fresher blocklist; otherwise the shipped header is fine.

## What it does (recap)

- **Listens on UDP/53** for DNS A/AAAA queries from any client on the
  same Layer-2 LAN segment as the VM.
- **Suffix-matches** each query against the 30 000-entry blocklist
  (case-insensitive, label-aligned). Subdomain hits also block, so
  e.g. `pixel.googlesyndication.com` is blocked by the entry
  `googlesyndication.com`.
- **Sinkholes** matched queries with `0.0.0.0` (A) or `::` (AAAA),
  TTL 60. Anything else is **forwarded** to the upstream DNS server
  the VM learned by DHCP, and the upstream's reply is relayed
  verbatim back to the client.
- **Falls back** to NXDOMAIN on a 3-second forward timeout or when
  no upstream is configured.
- **Logs** every query to COM1 serial (`[pihole] status=...`) and a
  rolling 16-entry recent-queries panel on the framebuffer.

## Reliability features (recap from v1.0, unchanged)

- 32-slot fixed forward table; saturation drops with a counter bump
  rather than queueing unboundedly.
- Bounded DNS parser; pointers in the question section refused.
- Watchdog auto-reboot after 30 s of stalled main-loop heartbeat.
- Passive ARP learning so first-reply latency is one packet, not
  two.
- Mandatory NIC bring-up; boot panics if no `virtio-net-pci` is
  attached.
- Zero allocator on the hot path.

## Files in this folder

- `README.md`   — this file.
- `BUILD.md`    — toolchain install + `make pihole` build steps,
                  including how to regenerate the blocklist header.
- `proxmox.md`  — full Proxmox VM spec.
- `specs.md`    — minimum + recommended VM specs.
- `changes.md`  — itemised differences vs pihole-v1.0.
- `Makefile`    — frozen build pipeline copy.
- `src/`        — full kernel + boot source snapshot at this release,
                  including the generated `kernel/pihole_blocklist.h`
                  so the snapshot is hermetic without internet access.
- `smolos-pihole-v1.1.iso`  — BIOS-bootable El-Torito ISO.
- `smolos-pihole-v1.1.img`  — raw bootable disk image (16 MiB,
                  partitioned).

## Quick start (Proxmox)

1. Upload `smolos-pihole-v1.1.iso` to your Proxmox node's
   `local:iso/` storage.
2. Create a VM matching `proxmox.md` (SeaBIOS, 1 GiB RAM, 1 vCPU,
   virtio-net-pci, IDE CD = `local:iso/smolos-pihole-v1.1.iso`,
   IDE disk = 16 MiB).
3. **Boot it.** The Proxmox noVNC console will show the status
   panel within a couple of seconds. Header reads
   `Blocklist: 30007 entries`.
4. Read the IP address off the panel (or off serial under
   Hardware → Serial → console).
5. Point a downstream client's DNS at that IP and watch the
   "Recent queries" panel fill in. Try a known-blocked domain like
   `dig @<vm-ip> ads.googlesyndication.com` — should answer
   `0.0.0.0`.

## Quick start (QEMU)

```bash
make pihole
qemu-system-x86_64 \
    -drive format=raw,file=build/smolos-pihole.img,if=ide \
    -m 1024 -serial stdio \
    -nic user,model=virtio-net-pci,hostfwd=udp::5353-:53
# in another terminal:
dig @127.0.0.1 -p 5353 ads.googlesyndication.com   # 0.0.0.0
dig @127.0.0.1 -p 5353 doubleclick.net              # 0.0.0.0
dig @127.0.0.1 -p 5353 example.com                  # forwarded
```

`make run-pihole` wraps the same QEMU invocation.

## What does NOT yet work

- **No web UI.** Same as v1.0; SmolOS has no HTTP server. The status
  panel + serial log are the only operator interfaces.
- **No persistent runtime override.** The blocklist is still
  compiled-in. To change it, regenerate the header and rebuild.
- **No DHCP server.** SmolOS only has a DHCP client.
- **No regex / wildcard rules.** Suffix match only.
- **Stats reset on reboot.** No persistence.
- **TCP DNS, DoH, DoT.** Not supported. UDP/53 only.
- **Real hardware.** Proxmox/QEMU only — the kernel is pinned to
  `virtio-net-pci`.
