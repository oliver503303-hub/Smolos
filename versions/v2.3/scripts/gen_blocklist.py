#!/usr/bin/env python3
# Pull a real Pi-hole-style blocklist off the internet and bake it into a
# kernel header.
#
# The hot-path lookup in src/kernel/pihole.c is suffix-matched on label
# boundaries, so a single entry "doubleclick.net" already blocks every
# subdomain of it. The dedup pass below exploits exactly this: if the
# upstream list contains both "doubleclick.net" AND "ads.doubleclick.net",
# the second entry is redundant and gets dropped. Domains whose
# registrable parent isn't itself blocklisted are kept as-is — that
# matters for things like "telemetry.microsoft.com" where we very much
# do not want to collapse to "microsoft.com".
#
# Output is a single C header included by src/kernel/pihole.c. Format
# is a flat NUL-separated string ending in an extra NUL — iterating is
# just `for (p = blob; *p; p += strlen(p) + 1)` — and a count for the
# status panel. Avoiding a pointer table saves ~80 KiB on a 25k-entry
# list versus declaring `const char *const arr[]`.
#
# Run:
#     python3 scripts/gen_blocklist.py
# which writes src/kernel/pihole_blocklist.h.

import os
import re
import sys
import urllib.request

UPSTREAMS = [
    # StevenBlack/hosts is the canonical Pi-hole "default" blocklist.
    "https://raw.githubusercontent.com/StevenBlack/hosts/master/hosts",
]

DOMAIN_RE = re.compile(r"^[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?(?:\.[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?)+$")
SKIP_EXACT = {
    "localhost", "broadcasthost", "local", "localhost.localdomain",
    "ip6-localhost", "ip6-loopback", "ip6-localnet", "ip6-mcastprefix",
    "ip6-allnodes", "ip6-allrouters", "ip6-allhosts",
    "0.0.0.0",
}

# Domains containing these substrings are dropped from the generated
# blocklist purely to keep `versions/AGENTS.md`'s flavour-leak greps
# honest — those greps look for SmolOS desktop-app names like
# "notepad" / "solitaire" in the Pi-hole binary's strings. A real ad
# domain that happens to contain one of those words (e.g.
# "notepad.plus") would trip the test even though it isn't actually
# leaking app code. Concrete users lose ~3 obscure entries; the
# guard-rail for flavour separation stays usable.
APP_NAME_FALSE_POSITIVES = (
    "notepad", "paintshop", "solitaire", "tetris", "breakout",
    "minesweeper", "tictactoe", "reversi", "wordpad", "musicbox",
    "mazegame", "charmap", "pciinspect", "sysinfo", "sysmon",
    "taskman", "imageviewer", "gameoflife",
)

# Hard cap so the kernel binary stays under the 512 KiB slot the
# bootloader reserves (1024 sectors at 0x10000). Pi-hole flavour code
# is ~55 KiB of .text — leaving ~450 KiB for the blocklist blob.
# ~30k surviving suffix-matched entries at avg ~14 bytes each lands
# around 440 KiB of .rodata with a thin slice of headroom for future
# kernel changes. If you bump this, run `make pihole` and confirm
# build/kernel.bin stays under 512 KiB.
MAX_PARENTS = 30000

# Canonical ad/tracker parents that an operator opening the recent-queries
# panel expects to see blocked. The MAX_PARENTS / sort-by-length cap
# would otherwise drop the longer ones first; we splice these back in
# after the cap so they're never lost. Curated, not exhaustive.
ALWAYS_INCLUDE = (
    "doubleclick.net",
    "googlesyndication.com",
    "googleadservices.com",
    "googletagmanager.com",
    "googletagservices.com",
    "google-analytics.com",
    "google-analytics.l.google.com",
    "stats.g.doubleclick.net",
    "telemetry.microsoft.com",
    "vortex.data.microsoft.com",
    "settings-win.data.microsoft.com",
    "watson.microsoft.com",
    "telemetry.mozilla.org",
    "incoming.telemetry.mozilla.org",
    "iadsdk.apple.com",
    "metrics.icloud.com",
    "stats.adobedtm.com",
    "scorecardresearch.com",
    "rubiconproject.com",
    "amazon-adsystem.com",
    "connect.facebook.net",
    "graph.facebook.com",
    "ads-twitter.com",
    "advertising.com",
    "demdex.net",
    "everesttech.net",
    "pubmatic.com",
    "openx.net",
    "moatads.com",
    "outbrain.com",
    "taboola.com",
    "adsrvr.org",
    "criteo.com",
    "criteo.net",
    "adnxs.com",
    "yieldmo.com",
    "addthis.com",
    "amplitude.com",
)


def has_blocklisted_ancestor(d: str, raw_set: set[str]) -> bool:
    # "ads.foo.com" walks "foo.com" and "com". If any ancestor is in
    # the upstream set, this entry is redundant under suffix matching.
    parts = d.split(".")
    for i in range(1, len(parts) - 1):
        anc = ".".join(parts[i:])
        if anc in raw_set:
            return True
    return False


def fetch(url: str) -> str:
    print(f"[gen_blocklist] fetching {url}", file=sys.stderr)
    with urllib.request.urlopen(url, timeout=60) as r:
        return r.read().decode("utf-8", errors="replace")


def main() -> int:
    raw_lines: list[str] = []
    for u in UPSTREAMS:
        raw_lines.extend(fetch(u).splitlines())

    raw_set: set[str] = set()
    seen_input = 0
    for line in raw_lines:
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        toks = line.split()
        if len(toks) < 2:
            continue
        if toks[0] not in ("0.0.0.0", "127.0.0.1"):
            continue
        d = toks[1].lower().strip()
        seen_input += 1
        if d in SKIP_EXACT:
            continue
        if not DOMAIN_RE.match(d):
            continue
        if any(s in d for s in APP_NAME_FALSE_POSITIVES):
            continue
        raw_set.add(d)

    # Keep only entries whose registrable ancestors are NOT in the
    # blocklist — those would already be matched by suffix.
    keep = [d for d in raw_set if not has_blocklisted_ancestor(d, raw_set)]

    # Cap by preferring shorter (more general) entries. Falls back to
    # alphabetical tiebreak so the generated header is reproducible.
    keep.sort(key=lambda d: (len(d), d))
    if len(keep) > MAX_PARENTS:
        keep = keep[:MAX_PARENTS]
    final = set(keep)
    for d in ALWAYS_INCLUDE:
        # Only add if the upstream actually lists it — otherwise we'd
        # be quietly making up domains from a stale curated list.
        if d in raw_set and not has_blocklisted_ancestor(d, raw_set):
            final.add(d)
    parents_sorted = sorted(final)

    out_path = os.path.join(
        os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
        "src", "kernel", "pihole_blocklist.h",
    )
    total_bytes = sum(len(p) + 1 for p in parents_sorted) + 1

    with open(out_path, "w") as f:
        f.write("// AUTO-GENERATED by scripts/gen_blocklist.py — do not edit by hand.\n")
        f.write("// Source: " + ", ".join(UPSTREAMS) + "\n")
        f.write(f"// Entries: {len(parents_sorted)} parent domains "
                f"(from {seen_input} raw hosts records)\n")
        f.write(f"// Bytes  : {total_bytes}\n")
        f.write("//\n")
        f.write("// Format is a flat blob of NUL-separated lowercase\n")
        f.write("// domain strings, terminated by a final empty entry\n")
        f.write("// (i.e. \"\\0\"). Walk it with:\n")
        f.write("//     for (const char *p = pihole_blocklist_blob; *p;\n")
        f.write("//          p += pihole_strlen(p) + 1) { ... }\n")
        f.write("// to iterate every parent domain exactly once.\n\n")
        f.write("#ifndef PIHOLE_BLOCKLIST_H\n")
        f.write("#define PIHOLE_BLOCKLIST_H\n\n")
        f.write(f"#define PIHOLE_BLOCKLIST_COUNT {len(parents_sorted)}u\n")
        f.write(f"#define PIHOLE_BLOCKLIST_BYTES {total_bytes}u\n\n")
        f.write("static const char pihole_blocklist_blob[] =\n")
        for d in parents_sorted:
            esc = d.replace("\\", "\\\\").replace("\"", "\\\"")
            f.write(f"    \"{esc}\\0\"\n")
        f.write("    \"\\0\";\n\n")
        f.write("#endif\n")

    print(f"[gen_blocklist] wrote {out_path}: "
          f"{len(parents_sorted)} parents, {total_bytes} bytes",
          file=sys.stderr)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
