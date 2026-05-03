# SmolOS v0.1 — system requirements

## Minimum

| Component | Required                                              |
| --------- | ----------------------------------------------------- |
| Firmware  | BIOS / SeaBIOS. UEFI is not supported.                |
| CPU       | x86-64 with long mode (any 64-bit Intel or AMD).      |
| RAM       | 256 MiB. The kernel hard-codes a 256 MiB PMM ceiling. |
| Storage   | None required — v0.1 runs entirely in RAM (ramfs).    |
| Display   | A VESA-capable graphics adapter. QEMU's default works. |
| Input     | PS/2 keyboard and mouse (the QEMU default).           |
| Network   | None. v0.1 has no networking.                         |

## Recommended

The same as the minimum. SmolOS doesn't benefit from extra cores
(the scheduler is single-CPU only) or extra RAM (the PMM caps at
256 MiB by design).

## What does NOT work

- UEFI firmware. Use SeaBIOS.
- Multiple CPU cores — the scheduler is uniprocessor; extras are idle.
- USB keyboard/mouse without legacy emulation in BIOS. Real hardware
  may need its BIOS set to "USB Legacy: enabled".
- Networking of any kind. Don't add a NIC; it does nothing.
