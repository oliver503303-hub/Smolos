# SmolOS v0.1 — pre-network baseline

This is the state of SmolOS just before networking landed. The OS boots
from BIOS, comes up at the Win98-style login dialog, and lands on a
desktop with ~30 apps and games. There is no network stack; the
"Network Neighborhood" icon opens an empty placeholder window.

## What's in this folder

- `smolos-win98-v0.1.iso` — BIOS-bootable El-Torito ISO (4.4 MiB). This is the
  artifact you give to Proxmox.
- `smolos.img` — **not shipped for v0.1.** This version predates the
  versioning convention; only the ISO was archived. If you need a
  writeable disk image to persist files, see v0.2 or later.
- `proxmox.md` — boot instructions for Proxmox.
- `specs.md` — minimum and recommended VM specs.
- `changes.md` — what's in this version (it's the baseline, so this
  documents the starting feature set).

## How to run

See `proxmox.md`. Headline: BIOS, IDE CD, 256 MiB RAM, no network needed.

## Known limitations

- No network of any kind. The Network app is a placeholder.
- `task_exit` leaks the kernel heap by 16 KiB per launched app — after
  ~64 app launches the system stops being able to spawn new tasks.
  (Fixed in v0.2.)
- PMM and kheap allocations are not protected from concurrent access.
  (Fixed in v0.2.)
- See `STABILITY.md` at the repository root for the full known-issue
  list as it stood at this point in development.
