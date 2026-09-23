# SmolOS v5.2 — Desktop Edition (classic-XP-style)

A **Web Browser** and **secure web hosting**. The browser opens web
sites over http and https, files on this computer and pictures; the
Web Hosting page can now also publish `C:\www` over https. Secure
connections use BearSSL (TLS 1.2) and check every certificate against
Mozilla's list of authorities. As before, every server is OFF until
you switch it on.

Headlines (full list in `changes.md`):

- **Web Browser** (Start menu, desktop icon): Back / Forward / Reload /
  Stop / Home, an address bar that also searches, links, lists, tables,
  forms (GET and POST), PNG / JPEG / GIF / BMP pictures, cookies (in
  memory only), downloads into `C:\Downloads`, `view-source:`. No
  JavaScript and no style sheets: pages look the way they did around
  2000, which most pages survive.
- **HTTPS the careful way**: TLS 1.2 by BearSSL (no TLS 1.3 — BearSSL
  does not have it), strong ciphers only, certificates checked with the
  date and the site name. A padlock shows the result. For a server that
  made its own certificate (a router, another SmolOS) the browser shows
  the certificate's fingerprint and lets you continue once or trust it
  for good; expired or wrong-name certificates cannot be waved through.
- **Secure web hosting**: Control Panel > Web Hosting > "Also serve it
  securely" publishes the same site on `https://` (port 443). SmolOS
  makes its own key and certificate and shows the fingerprint for
  visitors to compare, or uses yours from `C:\system\https`.
- **localhost**: the browser can open this computer's own web site
  (`http://localhost/`, `https://localhost/`).

## Files in this folder

| File                    | What                                                   |
| ----------------------- | ------------------------------------------------------ |
| `smolos-xp-v5.2.iso`    | Installer CD (El Torito, ~2.4 MiB): boot with an empty IDE disk attached |
| `smolos-xp-v5.2.img`    | 16 MiB raw disk image with SmolOS pre-installed (FAT32 C: with the starter folders, no account yet) |
| `src/`, `user/`, `lib/`, `include/`, `scripts/`, `tools/`, `iso_root/`, `assets/`, `Makefile` | frozen source snapshot |
| `BUILD.md`              | how to rebuild exactly these binaries                  |
| `proxmox.md`            | full VM spec + QEMU command lines                      |
| `specs.md`              | minimum / recommended VM specs                         |
| `changes.md`            | everything that changed vs v5.1, and what was tested   |
| `screenshots/`          | QEMU captures of the browser and HTTPS hosting, host-side transcripts |

## Try it

Boot `smolos-xp-v5.2.iso` with an empty disk to install, or boot
`smolos-xp-v5.2.img` directly. Then:

**Browse**: Start > Web Browser. Type `example.com`, or
`C:\www\index.html`, or a few words to search. Click the padlock for
the certificate. Right-click a link to save it.

**Host securely**: Control Panel > Web Hosting > tick "Host this web
site" and/or "Also serve it securely". On another computer open
`https://<SmolOS address>/`; its browser warns once — compare the
SHA-256 fingerprint it shows with the one on the Web Hosting page.

Under QEMU user networking, forward the ports to try it from the host:

```
-nic user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:18080-:80,hostfwd=tcp:127.0.0.1:10443-:443
curl http://127.0.0.1:18080/
curl -k https://127.0.0.1:10443/
```

Inside SmolOS the host is `10.0.2.2` under QEMU user networking.
