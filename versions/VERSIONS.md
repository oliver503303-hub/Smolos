# SmolOS — version index

This is the master list of every released SmolOS image. **Never delete
an old version directory.** When you make a change to the OS, build a
new image and create a new `vX.Y/` folder beside the existing ones.
Old versions stay around so the user can always boot back to a known
state.

SmolOS now ships in **two parallel version lines** — both built from
the same kernel tree, but with different boot behaviour and so
different binaries:

1. **`vMAJOR.MINOR`** — the *desktop* edition. Splash, login, WM,
   ~30 apps. Default build path.
2. **`pihole-vMAJOR.MINOR`** — the *Pi-hole* edition. Headless DNS
   sinkhole — no login, no WM. Built with `make PIHOLE=1`.

Within each line the version-number rules are:

- bump `MAJOR` when something on-disk changes shape (new boot layout,
  new SmolFS revision, an ABI break for user binaries),
- bump `MINOR` for new features, drivers, or non-trivial bug-fix
  rollups that ship as their own image.

The two lines move independently. `pihole-v1.1` does not need to wait
for `v1.1`, and vice versa. They share the kernel tree, so a kernel
fix usually triggers a release on **both** lines.

Each `vX.Y/` folder contains:

- `README.md`   — short description of what's in this version.
- `proxmox.md`  — exact steps to boot it on Proxmox (required: include
                  the full VM spec — CPU, RAM, disk, NIC — not just a
                  pointer to another file).
- `specs.md`    — minimum and recommended hardware/VM specs.
- `changes.md`  — what changed compared to the previous version
                  (features, bug fixes, known issues).
- `BUILD.md`    — step-by-step instructions for building the ISO from
                  source (toolchain install, `make` targets, common
                  errors, expected outputs). **Mandatory from v0.4
                  onward** — no more "see the top-level Makefile"
                  hand-waving. A first-timer must be able to follow
                  this file alone and reproduce the shipped binary.
- `Makefile`    — a copy of the build Makefile, frozen at this
                  release. Future kernels may refactor it; the
                  release-shipped copy stays runnable forever.
- `src/`        — full source tree as it was at this release
                  (`src/boot/` + `src/kernel/`). **Mandatory from v0.4
                  onward.** Old version dirs without a `src/` are
                  recoverable by `git checkout <commit>`, but new
                  releases ship the source inline so the version
                  folder is a complete, self-contained snapshot.
- `smolos.iso`  — the BIOS-bootable El-Torito ISO.
- `smolos.img`  — the raw bootable disk image (where present).

If a version's binary isn't shipped (e.g. it predates this folder),
the README will say so explicitly.

### Why both source and BUILD.md per version

A version folder should be a hermetic snapshot. Six months from now,
someone landing on `versions/v0.3/` should be able to read four files
and have a running OS, without spelunking through git history or
guessing which Makefile target produces the right ISO. The Proxmox
spec lives in `proxmox.md` so a copy/paste of the VM config works
without leaving the folder.

Folders that already meet the spec (source + BUILD.md + complete
proxmox.md): :)
- `versions/v0.4/` :)
- `versions/v1.0/` :)
- `versions/pihole-v1.0/` :)

## Releases — desktop line (`vMAJOR.MINOR`)

| Version | Date       | ISO | IMG | Headline                                             |
| ------- | ---------- | --- | --- | ---------------------------------------------------- |
| v0.1    | 2026-04-?? | yes | no  | Pre-network baseline: WM, ~30 apps, SmolFS.          |
| v0.2    | 2026-05-03 | yes | yes | virtio-net + reliability fixes from STABILITY.md.    |
| v0.3    | 2026-05-03 | yes | yes | Bug-fix rollup: syscall ptr validation, PMM cursor, build hygiene. |
| v0.4    | 2026-05-03 | yes | yes | 30-bug sweep: PML4 leak, snake OOB, isqrt, ext-keys, PIT div0, +25 more. :) |
| v1.0    | 2026-05-03 | yes | yes | Major: 1 GiB PMM / 8 MiB SmolFS / 64 MiB image, Ubuntu reskin, entry.asm BSS bug + 5 more security fixes. :) |

## Releases — Pi-hole line (`pihole-vMAJOR.MINOR`)

| Version       | Date       | ISO | IMG | Headline                                                              |
| ------------- | ---------- | --- | --- | --------------------------------------------------------------------- |
| pihole-v1.0   | 2026-05-03 | yes | yes | First headless DNS-sinkhole release. 43-entry blocklist, suffix-match, upstream forwarder, watchdog auto-reset, passive ARP. Built off the v1.0 kernel. :) |

Newer releases append rows below. **Do not rewrite the older rows** —
treat both tables as append-only history.

## Workflow when shipping a new version

1. Build the new image: `make` (desktop line) or `make PIHOLE=1`
   (Pi-hole line).
2. Pick the next version number on the relevant line (see scheme above).
3. `mkdir versions/vX.Y` (desktop) or `mkdir versions/pihole-vX.Y`
   (Pi-hole).
4. Copy `build/smolos.iso` and `build/smolos.img` into it.
5. Snapshot the source: `cp -r src versions/<dir>/src && cp Makefile
   versions/<dir>/Makefile`.
6. Write `README.md`, `proxmox.md`, `specs.md`, `changes.md`, and
   `BUILD.md` for the new folder. Easiest path is to copy the five
   files from the previous release on the same line and edit. Keep
   them short and concrete; `proxmox.md` must spell out the full VM
   spec (BIOS, CPU, RAM, disk, NIC) and `BUILD.md` must include
   toolchain install commands plus the `make` invocation that
   produced the shipped ISO (mention `PIHOLE=1` for Pi-hole builds).
7. Append a row to the **right** table above with a smiley after the
   headline if the folder ships source + BUILD.md (so future readers
   know which versions are fully self-contained). Don't edit the old
   rows.
8. Commit with a message like `Release v0.X — <short summary>` or
   `Release pihole-v1.X — <short summary>`.
