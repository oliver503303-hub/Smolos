# SmolOS v0.2 — system requirements

## Minimum

| Component | Required                                              |
| --------- | ----------------------------------------------------- |
| Firmware  | BIOS / SeaBIOS. UEFI is not supported.                |
| CPU       | x86-64 with long mode.                                |
| RAM       | 256 MiB. The PMM caps at 256 MiB.                     |
| Storage   | None required (ramfs fallback). IDE disk for SmolFS persistence. |
| Display   | A VESA-capable graphics adapter.                      |
| Input     | PS/2 keyboard and mouse.                              |
| Network   | None required, but if you want the Network app to     |
|           | actually do anything, attach a **virtio-net** NIC.    |

## Recommended

| Component | Recommended                                           |
| --------- | ----------------------------------------------------- |
| CPU       | 1 core. Extras are wasted (uniprocessor scheduler).   |
| RAM       | 256 MiB exactly. More is harmlessly ignored.          |
| Storage   | A 32 MiB IDE disk attached as the boot disk          |
|           | (or `smolos-win98-v0.2.img` imported as IDE 0). This unlocks    |
|           | SmolFS file persistence across reboots.              |
| Network   | virtio-net. SmolOS detects PCI vendor `0x1AF4`,       |
|           | device `0x1000` and brings it up automatically.       |
|           | Other NIC models (Intel E1000, Realtek 8139, virtio   |
|           | 1.0 modern with VERSION_1 negotiated only) are NOT    |
|           | driven and will appear as "no NIC" in the Network app. |

## What does NOT work

- UEFI firmware. Use SeaBIOS.
- Multiple CPU cores (uniprocessor scheduler — extras are idle).
- USB keyboard/mouse without legacy emulation in BIOS.
- TCP. ICMP, UDP, DHCP, DNS work; TCP-based protocols (HTTP, SSH) do
  not. There is no socket layer.
- NIC models other than virtio-net (legacy PCI).
