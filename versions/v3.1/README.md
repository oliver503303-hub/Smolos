# SmolOS v3.1 — Desktop Edition (classic-XP-style)

Second release on the **XP-style desktop line** (`v3.MINOR`), following
v3.0. Same desktop, same apps, same disk layout; **only the network
path changed**. This is the groundwork release for the planned SMB
client and web browser: before building TCP on top of the
ARP / IPv4 / ICMP / UDP / DHCP / DNS layer, that layer was fuzzed under
AddressSanitizer + UBSan and hardened against the classic LAN attacks.

Headlines (full list in `changes.md`):

- **ARP-cache poisoning is closed.** Passive learning and unsolicited
  ARP can only fill empty entries; rebinding an IP (e.g. the gateway)
  needs a reply to a request we sent. Conflicts on our own address are
  logged and ignored.
- **DNS replies are validated** by resolver address, ephemeral port,
  transaction ID, QR and RCODE; negative answers are cached and
  reported immediately.
- **DHCP** parses the real lease time, handles NAK, backs off, drops an
  expired lease.
- **IPv4** header checksum verified, fragments dropped; **ICMP** echo
  not answered for non-unicast sources.
- **virtio-net** validates everything the device writes to the used
  rings.
- New host-side fuzzer `tools/fuzz_netproto.c` — the regression test
  for all of the above.

## Files in this folder

| File                    | What                                                   |
| ----------------------- | ------------------------------------------------------ |
| `smolos-xp-v3.1.iso`    | El Torito BIOS-bootable CD (ramfs fallback)            |
| `smolos-xp-v3.1.img`    | 16 MiB raw disk image, SmolFS pre-seeded (the supported path) |
| `src/`, `include/`, `scripts/`, `tools/`, `iso_root/`, `assets/`, `Makefile` | frozen source snapshot |
| `BUILD.md`              | how to rebuild exactly this binary                     |
| `proxmox.md`            | full VM spec + QEMU command line                       |
| `specs.md`              | minimum / recommended VM specs                         |
| `changes.md`            | everything that changed vs v3.0                        |
| `screenshots/`          | QEMU captures of this build (Network app + desktop)    |
