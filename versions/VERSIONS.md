# SmolOS — version index

This is the master list of every released SmolOS image. **Never delete
an old version directory.** When you make a change to the OS, build a
new image and create a new `vX.Y/` folder beside the existing ones.
Old versions stay around so the user can always boot back to a known
state.

The version number scheme is `vMAJOR.MINOR`:

- bump `MAJOR` when something on-disk changes shape (new boot layout,
  new SmolFS revision, an ABI break for user binaries),
- bump `MINOR` for new features, drivers, or non-trivial bug-fix
  rollups that ship as their own image.

Each `vX.Y/` folder contains:

- `README.md`   — short description of what's in this version.
- `proxmox.md`  — exact steps to boot it on Proxmox.
- `specs.md`    — minimum and recommended hardware/VM specs.
- `changes.md`  — what changed compared to the previous version
                  (features, bug fixes, known issues).
- `smolos.iso`  — the BIOS-bootable El-Torito ISO.
- `smolos.img`  — the raw bootable disk image (where present).

If a version's binary isn't shipped (e.g. it predates this folder),
the README will say so explicitly.

## Releases

| Version | Date       | ISO | IMG | Headline                                             |
| ------- | ---------- | --- | --- | ---------------------------------------------------- |
| v0.1    | 2026-04-?? | yes | no  | Pre-network baseline: WM, ~30 apps, SmolFS.          |
| v0.2    | 2026-05-03 | yes | yes | virtio-net + reliability fixes from STABILITY.md.    |
| v0.3    | 2026-05-03 | yes | yes | Bug-fix rollup: syscall ptr validation, PMM cursor, build hygiene. |
| v0.4    | 2026-05-03 | yes | yes | 30-bug sweep: PML4 leak, snake OOB, isqrt, ext-keys, PIT div0, +25 more. |

Newer releases append rows below. **Do not rewrite the older rows** —
treat this table as append-only history.

## Workflow when shipping a new version

1. Build the new image: `make`.
2. Pick the next version number (see scheme above).
3. `mkdir versions/vX.Y`.
4. Copy `build/smolos.iso` and `build/smolos.img` into it.
5. Write `README.md`, `proxmox.md`, `specs.md`, `changes.md` for the
   new folder. The simplest path is to copy the four files from the
   previous version and edit. Keep them short and concrete.
6. Append a row to the table above. Don't edit the old rows.
7. Commit with a message like `Release v0.X — <short summary>`.
