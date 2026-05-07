# SmolOS — top-level changelog

One-line per version, newest at the top. The detailed per-version
entries live in `versions/v<X.Y>.md` (release-style summary)
and the full hermetic snapshot lives in `versions/v<X.Y>/`.

The full version index — including the Win98 (`v0.x`) and Pi-hole
(`pihole-vX.Y`) lines, and which folders ship source + BUILD.md —
is in `versions/VERSIONS.md`.

This file is append-only. **Never rewrite older lines.**

- **v2.3** (2026-05-07) — fix `cmd_cat` chunk-boundary line tearing in shell.c; add `wc [-l|-w|-c] <file>` POSIX-style built-in. See versions/v2.3.md.
- **v2.2** (2026-05-05) — fix SmolFS atomicity ordering bug in `sfs_write` / `sfs_unlink`; add paired POSIX `head` / `tail` shell built-ins. See versions/v2.2/changes.md.
- **v2.1** (2026-05-05) — fix `ksnprintf` `%p` rendering in panic register dump; add `mv` / `move` shell built-in. See versions/v2.1/changes.md.
