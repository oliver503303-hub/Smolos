# SmolOS v0.2 — virtio-net + reliability hardening

This release adds a working network stack and lands the highest-impact
reliability fixes documented in `STABILITY.md`. The OS now has internet
access (ICMP + DNS) under QEMU/Proxmox when paired with a virtio-net
NIC, and survives long-running sessions without the heap-leak that
killed v0.1 after a few dozen app launches.

## What's in this folder

- `smolos-win98-v0.2.iso` — BIOS-bootable El-Torito ISO (4.4 MiB).
- `smolos-win98-v0.2.img` — raw bootable disk image (4 MiB). Use this if you want
  SmolFS to persist files between reboots.
- `proxmox.md` — boot instructions for Proxmox, including the NIC
  setup so the Network app actually has internet.
- `specs.md` — minimum and recommended VM specs.
- `changes.md` — what's new vs v0.1.

## How to run

See `proxmox.md`. Headline: BIOS, IDE CD or IDE disk, 256 MiB RAM,
a virtio-net NIC for internet.

## Verifying it works

Once booted to the desktop:

1. Double-click **Network** (or open it from Start → Programs).
2. Watch the Status field. It should walk through `DHCP discover`,
   `DHCP request`, then settle on `online` within 2–5 seconds.
3. The IPv4 address should be `10.0.2.15` (QEMU/Proxmox SLIRP
   default), the gateway `10.0.2.2`, the DNS `10.0.2.3`.
4. In the Ping field, type `10.0.2.2` and press Enter — you should
   see `Reply from 10.0.2.2: <ms>` in the log.
5. Try a hostname: `example.com`. The app DNS-resolves it to an IP
   and pings it.

## Known limitations

- No TCP. ICMP ping and UDP-based protocols (DNS) work; HTTP/HTTPS do
  not.
- DNS resolver is best-effort: only one outstanding query at a time,
  no caching beyond the most recent answer.
- ATA PIO still blocks the WM during disk I/O. Saving a Notepad file
  briefly stutters the desktop.
- See the repo's `STABILITY.md` for the full residual list.
