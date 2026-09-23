# SmolOS v5.2 — changes

A web browser, and secure (HTTPS) web hosting. Compared with v5.1.

## Web Browser (Start menu > Web Browser, desktop icon; `user/browser`)

- **Loading**: `http://`, `https://`, `file://` (and typed paths such as
  `C:\www\index.html`), `data:` pictures, `about:home`, `about:version`,
  `about:certificates`, `view-source:`. HTTP/1.1 with keep-alive (one
  connection is kept for the next request: a page's pictures share it),
  chunked and gzip/deflate bodies, redirects (at most 10, a `#fragment`
  survives), `Refresh` headers and `<meta http-equiv=refresh>` (at most
  5 in a row), `Referer` (never from https to http), cookies (Domain,
  Path, Secure, Max-Age=0, past Expires; in memory only, gone when the
  window closes). Text typed into the address bar becomes an address
  (`example.com` -> `http://example.com`, one word -> a computer on the
  LAN) or, with spaces, a DuckDuckGo HTML search.
- **Secure connections**: TLS 1.2 by BearSSL. Suites: ECDHE with
  AES-GCM or ChaCha20-Poly1305 first, then ECDHE/RSA with AES-CBC for
  old servers; no RC4, 3DES, TLS 1.0/1.1. Certificates are checked
  against Mozilla's 121 roots (plus `C:\system\certs`), with the RTC
  date and the host name. The padlock is green (verified), red (a
  certificate you accepted), grey-open (plain http); clicking it shows
  the TLS version, suite, certificate name and SHA-256 fingerprint.
  Sessions are resumed (8 servers remembered). **No TLS 1.3**: a server
  that only speaks 1.3 gets a clear message.
- **Untrusted certificates** (self-signed: a router, a SmolOS server):
  a warning page with the certificate's name and fingerprint, and
  "Continue this time" (until the window closes, and only for that
  exact certificate: its SHA-256 is remembered, so a different
  certificate for the same site warns again) or "Always trust this
  certificate" (saved into `C:\system\certs`). Those links carry a
  random one-time token, so no web page can link to them. Wrong name,
  expired, bad signature: an error page, no way around it.
- **Pages**: an HTML5-style forgiving parser (implied end tags, tables
  fixed up, script/style/SVG skipped, entities, UTF-8 or Windows-1252
  into the 8x8 ASCII font with look-alike characters). Layout: text
  with word wrap and alignment, headings, bold/italic/underline/strike,
  `<pre>`, lists (bullets, numbers, letters, roman), block quotes,
  rules, pictures, and tables with automatic column widths (min/max
  content widths, colspan, rowspan, cellpadding/spacing, border, widths
  in px and %, cell colours, vertical alignment). A few inline styles:
  display:none, color, background-color, text-align, font-weight,
  font-style, text-decoration, white-space. No JavaScript, no style
  sheets.
- **Pictures**: PNG, JPEG, GIF (first frame), BMP by stb_image 2.30,
  loaded after the text, scaled to their width/height attributes and to
  the window. Transparent pixels are blended with the page colour.
- **Forms**: text, password, hidden, check boxes, radio buttons,
  drop-down lists, text areas, submit / reset / image buttons,
  `<button>`; GET and POST, `application/x-www-form-urlencoded` or
  `multipart/form-data`. Enter submits; Tab moves between fields and
  links.
- **Downloads**: anything the browser does not show (or right-click a
  link / picture: "save") goes into `C:\Downloads` under a safe name
  that never overwrites (`name (1).ext`), streamed to disk (up to 256
  MiB); a message box says where.
- **Window**: Back, Forward, Reload/Stop, Home, padlock, address bar,
  Go; scroll bar; status bar with the link under the mouse and loading
  progress. Keys: arrows, Page Up/Down, Home/End, Space, Backspace
  (back), Esc (stop), Tab / Enter.
- Explorer opens `.html .htm .png .jpg .jpeg .gif .bmp` files in the
  browser; the Terminal's `open` does too, and `run browser <address>`.

## Secure web hosting (Control Panel > Web Hosting; `user/daemons/httpsd`)

- **"Also serve it securely"** publishes `C:\www` over https on
  `https_port=` (site.cfg, default 443), with the same rules as the web
  server: home page, not-found page, folder lists, request log
  (`C:\system\web.log`, marked "https"), `site.cfg` never sent. Service
  `https` (Network Services, `services https on|off`), off by default.
- **TLS 1.2 only, ECDHE with AES-GCM or ChaCha20-Poly1305 only**
  (forward secrecy and AEAD), session resumption, keep-alive (up to 100
  requests per connection), 12 connections (6 per address).
- **Certificate**: `C:\system\https\cert.pem` + `key.pem`. Without them
  SmolOS makes a P-256 key and a self-signed certificate for its name,
  `name.local`, `localhost` and its address (made again when the name
  or address changes; "New certificate" on the page makes a new one).
  The page shows who made it and its SHA-256 fingerprint. Your own
  chain and key (EC or RSA >= 2048, SEC1 / PKCS#1 / PKCS#8 PEM) are used
  instead when present.

## Kernel

- **Loopback**: datagrams to our own address are queued in the network
  stack and delivered by the net task instead of going to the wire;
  `connect()` to 127.x goes to our own address. The browser opens
  `http://localhost/` and `https://localhost/`. TCP still refuses
  segments with our own source address from the wire.
- `SYS_CONNECT` takes `SMOL_MSG_DONTWAIT`: a non-blocking connect
  (poll reports OUT when connected, HUP when refused / timed out).
- Services: `https` (httpsd) beside `ssh` and `smb`.
- Start menu: Web Browser pinned (Solitaire stays under Games); a new
  procedural browser icon (`tools/gen_icons.py`).

## Third-party code (copied unchanged)

| What | Where | Source |
| ---- | ----- | ------ |
| BearSSL | `lib/bearssl/{src,inc,tools}` | git 7bea48e5e850ab4cafbe68d3765cdaba13a86d6f (2026-04-06) = v0.6 + 39 fixes; MIT |
| stb_image 2.30 | `lib/stb/stb_image.h` | github.com/nothings/stb 2c980bb, sha256 594c2fe3...; public domain / MIT |
| Mozilla CA list | `lib/certs/cacert.pem` | curl.se/ca/cacert.pem of 2026-08-13, sha256 f66dff1b..., 121 roots |

## Tooling

- `tools/test_browser.sh` + `tools/test_browser.c` + `tools/browser_host.c`:
  the browser's portable code on Linux with ASan/UBSan; unit checks,
  `fetch URL`, `fuzz N seeds...`.
- `tools/browser_testsite.py`: the web site the browser tests load
  (http + https with a test CA, self-signed, wrong name, TLS 1.3 only).
- `tools/fuzz_httpsd.py`: garbage, mutated ClientHellos, broken HTTP,
  held connections, path tricks against the HTTPS server.
- `tools/gen_trust_anchors.sh`: `lib/certs/cacert.pem` -> `user/browser/roots.c`.
- `tools/run_regression.sh`: every QEMU script, with set-up and checks.
- QEMU scripts `qemu_browser.txt`, `qemu_browser2.txt`, `qemu_https.txt`;
  driver ops `mark` / `waitmark`.
- `tools/qemu_drive.py` keeps its QMP socket in a short temporary folder
  (a long output folder made the socket path too long for AF_UNIX).

## Verified for this release

| Test                                   | Result |
| -------------------------------------- | ------ |
| `tools/test_browser.sh` unit checks (ASan/UBSan): URLs, cookies, HTTP parsing, chunked/gzip, HTML, layout, forms, downloads, images | 83 checks, 0 failed |
| browser fuzz (HTML + HTTP + pictures, ASan/UBSan) | 4 x 500 000 iterations, 0 reports |
| BearSSL's own `testx509` and `testcrypto` (vendored source) | pass |
| host httpsd + OpenSSL/curl, ASan: certificate check, TLS matrix (1.0/1.1/1.3 and weak suites refused), path tricks | pass, 0 sanitizer reports |
| `tools/fuzz_httpsd.py` against host httpsd with an EC key and with an RSA key (ASan) | all phases, 0 sanitizer reports |
| QEMU browser (links, redirects, cookies, chunked, gzip, Latin-1, pictures, download hashes, GET/POST forms, https OK / self-signed / wrong name / TLS 1.3 only, Stop, 1 MB page, Refresh, file://, about:) | pass |
| QEMU browser2: "Always trust" survives a restart, real saved pages, `open` from the Terminal | pass |
| QEMU https: service toggle, new certificate, localhost http + https, fuzz_httpsd against the VM, off again | pass |
| QEMU: smoke, libc (827 checks), proc, fs, kill, net, web, ssh, share, account, 8 GiB RAM | pass |
| QEMU: installer CD + first boot + logon | pass |
| All 15 suites of `tools/run_regression.sh` on the release image | 15 PASS, 0 FAIL |
| Pi-hole flavour builds, fits the 574 KiB CD window | 571 849 bytes |
