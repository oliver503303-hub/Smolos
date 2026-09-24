// SmolOS — checks the web test site (tools/websuite, copied to C:\www) as a
// real browser sees it, against the plain web server (src/kernel/httpd.c)
// and the secure one (user/daemons/httpsd).
//
//   NODE_PATH=$(npm root -g) node tools/web_pages_check.js OUTDIR URL [URL...]
//   e.g. ... http://127.0.0.1:18080 https://127.0.0.1:10443
//
// For each server:
//   * headers: Content-Type of every kind of file (HTML, CSS, JavaScript
//     classic and module, JSON, PNG, SVG, icon, font), charset on text,
//     X-Content-Type-Options: nosniff, HEAD = GET without a body, query
//     strings ignored, "/sub" -> "/sub/", names with a space or a "+",
//     the 404 page, site.cfg never sent, Content-Length right for 400 KB;
//   * Chromium (headless, Playwright): the page loads with no console
//     error, no failed request and no HTTP error; the style sheet and the
//     one it @imports apply; UTF-8 in HTML and CSS survives; the classic
//     script, the 400 KB script, the module script and the module it
//     imports run; fetch() of JSON and localStorage work; images (PNG,
//     SVG) decode; links to the sub folder and to the odd names work;
//     screenshots at desktop and phone size (OUTDIR/<label>-*.png);
//   * a client that connects and sends nothing, or sends its request
//     slowly, must not hold up other visitors (page within 3 s);
//   * 12 parallel downloads of the 400 KB script all arrive whole.
// Prints "ok ..." / "FAIL ..." lines and "web_pages_check: N passed, M failed".
'use strict';
const { chromium } = require('playwright');
const http = require('http');
const https = require('https');
const net = require('net');
const tls = require('tls');
const fs = require('fs');
const path = require('path');

const OUT = process.argv[2];
const BASES = process.argv.slice(3);
const SITE = path.join(__dirname, 'websuite');
let pass = 0, fail = 0;
function ok(what) { pass++; console.log('  ok   ' + what); }
function bad(what, why) { fail++; console.log('  FAIL ' + what + (why ? ': ' + why : '')); }
function check(what, cond, why) { if (cond) ok(what); else bad(what, why); }

// one request with Node's own client (no browser caching or sniffing)
function req(base, method, p, timeoutMs = 20000) {
  const u = new URL(base);
  const mod = u.protocol === 'https:' ? https : http;
  return new Promise((resolve) => {
    const t0 = Date.now();
    const r = mod.request({ host: u.hostname, port: u.port, method, path: p, rejectUnauthorized: false,
                            agent: false, headers: { Connection: 'close' } }, (res) => {
      const chunks = [];
      res.on('data', (c) => chunks.push(c));
      res.on('end', () => resolve({ status: res.statusCode, headers: res.headers, body: Buffer.concat(chunks), ms: Date.now() - t0 }));
      res.on('error', (e) => resolve({ error: String(e), ms: Date.now() - t0 }));
    });
    r.on('error', (e) => resolve({ error: String(e), ms: Date.now() - t0 }));
    r.setTimeout(timeoutMs, () => { r.destroy(new Error('timeout after ' + timeoutMs + ' ms')); });
    r.end();
  });
}

// a raw connection (TLS for https) that sends `send` and then stays open
function idleClient(base, send) {
  const u = new URL(base);
  return new Promise((resolve) => {
    const opts = { host: u.hostname, port: Number(u.port), rejectUnauthorized: false };
    const s = u.protocol === 'https:' ? tls.connect(opts, () => { if (send) s.write(send); resolve(s); })
                                      : net.connect(opts, () => { if (send) s.write(send); resolve(s); });
    s.on('error', () => {});
  });
}

async function headers(label, base) {
  const want = {
    '/index.html': 'text/html; charset=utf-8',
    '/css/style.css': 'text/css; charset=utf-8',
    '/js/app.js': 'text/javascript; charset=utf-8',
    '/js/main.mjs': 'text/javascript; charset=utf-8',
    '/data/info.json': 'application/json',
    '/img/logo.png': 'image/png',
    '/img/icon.svg': 'image/svg+xml',
    '/favicon.ico': ['image/x-icon', 'image/vnd.microsoft.icon'],
    '/fonts/test.woff2': 'font/woff2',
  };
  for (const [p, type] of Object.entries(want)) {
    const r = await req(base, 'GET', p);
    const file = fs.readFileSync(path.join(SITE, p));
    const types = Array.isArray(type) ? type : [type];
    check(`${label} ${p}: 200, ${types[0]}, nosniff, whole file`,
          r.status === 200 && types.includes(r.headers['content-type']) && r.headers['x-content-type-options'] === 'nosniff' &&
          r.body.equals(file),
          r.error || `${r.status} ${r.headers['content-type']} nosniff=${r.headers['x-content-type-options']} ${r.body.length}/${file.length} B`);
  }
  const g = await req(base, 'GET', '/js/big.js');
  const h = await req(base, 'HEAD', '/js/big.js');
  const size = fs.statSync(path.join(SITE, 'js/big.js')).size;
  check(`${label} 400 KB script: Content-Length and body`, g.status === 200 && Number(g.headers['content-length']) === size && g.body.length === size,
        g.error || `${g.headers['content-length']} / ${g.body.length} / ${size}`);
  check(`${label} HEAD = GET without a body`, h.status === 200 && Number(h.headers['content-length']) === size && h.body.length === 0 &&
        h.headers['content-type'] === g.headers['content-type'], h.error || `${h.status} ${h.headers['content-length']} ${h.body.length}`);
  const q = await req(base, 'GET', '/js/app.js?v=2#frag');
  check(`${label} query string ignored`, q.status === 200 && q.body.equals(fs.readFileSync(path.join(SITE, 'js/app.js'))), q.error || String(q.status));
  const s = await req(base, 'GET', '/sub');
  check(`${label} /sub redirects to /sub/`, s.status === 301 && /\/sub\/$/.test(s.headers.location || ''), s.error || `${s.status} ${s.headers.location}`);
  const sp = await req(base, 'GET', '/my%20page.html');
  check(`${label} name with a space`, sp.status === 200 && /space in its name/.test(sp.body), sp.error || String(sp.status));
  const pl = await req(base, 'GET', '/c++.html');
  check(`${label} name with a +`, pl.status === 200 && /\+ in its name/.test(pl.body), pl.error || String(pl.status));
  const pl2 = await req(base, 'GET', '/c%2B%2B.html');
  check(`${label} name with an escaped +`, pl2.status === 200, pl2.error || String(pl2.status));
  const nf = await req(base, 'GET', '/no-such-page.html');
  check(`${label} missing page: 404 with the site's 404 page`, nf.status === 404 && /text\/html/.test(nf.headers['content-type'] || '') &&
        /Page not found/.test(nf.body), nf.error || `${nf.status} ${nf.headers['content-type']}`);
  for (const p of ['/site.cfg', '/SITE.CFG', '/site.cfg.', '/site.cfg%20', '/./site.cfg', '//site.cfg', '/sub/../site.cfg', '/site.cfg%00.html']) {
    const c = await req(base, 'GET', p);
    check(`${label} ${p} not sent`, c.status === 404 || c.status === 400 || c.status === 403, c.error || `${c.status} ${c.body.slice(0, 40)}`);
  }
  const bad1 = await req(base, 'GET', '/../system/setup.cfg');
  check(`${label} /../ stays inside C:\\www`, bad1.status === 404 || bad1.status === 400, bad1.error || String(bad1.status));
}

async function browser(label, base) {
  const b = await chromium.launch();
  const ctx = await b.newContext({ ignoreHTTPSErrors: true, viewport: { width: 1280, height: 800 } });
  const page = await ctx.newPage();
  const problems = [];
  page.on('console', (m) => { if (m.type() === 'error' || m.type() === 'warning') problems.push(`console ${m.type()}: ${m.text()}`); });
  page.on('pageerror', (e) => problems.push('page error: ' + e.message));
  page.on('requestfailed', (r) => problems.push(`request failed: ${r.url()} ${r.failure() && r.failure().errorText}`));
  page.on('response', (r) => { if (r.status() >= 400) problems.push(`HTTP ${r.status()}: ${r.url()}`); });
  const t0 = Date.now();
  let resp;
  try { resp = await page.goto(base + '/', { waitUntil: 'load', timeout: 30000 }); } catch (e) { problems.push('goto: ' + e.message); }
  const loadMs = Date.now() - t0;
  try { await page.waitForSelector('body[data-ok]', { timeout: 15000 }); } catch (e) { problems.push('scripts did not finish: ' + e.message.split('\n')[0]); }
  const st = await page.evaluate(() => {
    const cs = (id, prop, pseudo) => { const e = document.getElementById(id); return e ? getComputedStyle(e, pseudo)[prop] : null; };
    const img = (id) => { const e = document.getElementById(id); return e && e.complete ? e.naturalWidth : -1; };
    return {
      ok: document.body.dataset.ok, probe: cs('probe', 'color'), imported: cs('imported', 'borderLeftColor'),
      after: cs('utf8', 'content', '::after'), utf8: document.getElementById('utf8').textContent,
      bg: getComputedStyle(document.body).backgroundImage, logo: img('logo'), icon: img('icon'),
      texts: ['classic', 'big', 'module', 'json', 'storage'].map((k) => document.getElementById(k).textContent),
      scrollW: document.documentElement.scrollWidth, title: document.title,
    };
  });
  check(`${label} page loads (HTTP 200)`, resp && resp.status() === 200, resp ? String(resp.status()) : 'no response');
  check(`${label} every script ran and passed its own checks`, st.ok === 'yes', `data-ok=${st.ok}; ${st.texts.join(' | ')}`);
  check(`${label} style sheet applies`, st.probe === 'rgb(12, 34, 56)', st.probe);
  check(`${label} @import'ed style sheet applies`, st.imported === 'rgb(200, 10, 10)', st.imported);
  check(`${label} UTF-8 in HTML and CSS`, st.utf8 === 'UTF-8: äöü – €' && st.after === '" ✓"', `${st.utf8} / ${st.after}`);
  check(`${label} CSS background image`, /bg\.png/.test(st.bg), st.bg);
  check(`${label} PNG and SVG images decode`, st.logo === 32 && st.icon === 32, `logo=${st.logo} icon=${st.icon}`);
  check(`${label} no console errors, failed requests or HTTP errors`, problems.length === 0, problems.join('; '));
  check(`${label} whole page in under 5 s (${loadMs} ms)`, loadMs < 5000, `${loadMs} ms`);
  await page.screenshot({ path: path.join(OUT, `${label}-desktop.png`), fullPage: true });

  // links
  await page.click('#sub');
  await page.waitForLoadState('load');
  const sub = await page.evaluate(() => ({ url: location.pathname, color: getComputedStyle(document.getElementById('probe')).color }));
  check(`${label} link to the sub folder (styled from ../css)`, sub.url === '/sub/' && sub.color === 'rgb(12, 34, 56)', JSON.stringify(sub));
  await page.goBack({ waitUntil: 'load' });
  await page.click('#space');
  await page.waitForLoadState('load');
  check(`${label} link to "my page.html"`, (await page.title()) === 'my page', await page.title());
  await page.goBack({ waitUntil: 'load' });
  await page.click('#plus');
  await page.waitForLoadState('load');
  check(`${label} link to "c++.html"`, (await page.title()) === 'c++', await page.title());
  await ctx.close();

  // a phone
  const phone = await b.newContext({ ignoreHTTPSErrors: true, viewport: { width: 390, height: 844 }, isMobile: true, hasTouch: true, deviceScaleFactor: 2 });
  const pp = await phone.newPage();
  await pp.goto(base + '/', { waitUntil: 'load', timeout: 30000 }).catch(() => {});
  await pp.waitForSelector('body[data-ok]', { timeout: 15000 }).catch(() => {});
  const w = await pp.evaluate(() => document.documentElement.scrollWidth);
  check(`${label} phone: no sideways scrolling (${w} px wide)`, w <= 390, `${w} px`);
  await pp.screenshot({ path: path.join(OUT, `${label}-phone.png`), fullPage: true });
  await phone.close();

  // the site's 404 page, as a browser shows it
  const nf = await b.newContext({ ignoreHTTPSErrors: true });
  const np = await nf.newPage();
  const r404 = await np.goto(base + '/no-such-page.html', { waitUntil: 'load' }).catch(() => null);
  check(`${label} 404 page in the browser`, r404 && r404.status() === 404 && /not found/i.test(await np.title()), r404 ? String(r404.status()) : 'none');
  await np.screenshot({ path: path.join(OUT, `${label}-404.png`) });
  await nf.close();
  await b.close();
}

async function resilience(label, base) {
  // one visitor connects and sends nothing; another sends a request one byte a second
  const idle = await idleClient(base, '');
  const slow = await idleClient(base, 'GET /index.html HTTP/1.1\r\nHo');
  const t0 = Date.now();
  const r = await req(base, 'GET', '/index.html', 10000);
  const ms = Date.now() - t0;
  check(`${label} a silent and a slow client do not hold up others (${ms} ms)`, r.status === 200 && ms < 3000, r.error || `${r.status} in ${ms} ms`);
  idle.destroy(); slow.destroy();
  // 12 downloads at once (two browsers on one computer open 6 connections each)
  const size = fs.statSync(path.join(SITE, 'js/big.js')).size;
  const t1 = Date.now();
  const all = await Promise.all(Array.from({ length: 12 }, () => req(base, 'GET', '/js/big.js', 60000)));
  const good = all.filter((x) => x.status === 200 && x.body.length === size).length;
  check(`${label} 12 parallel downloads of 400 KB (${good}/12 whole, ${Date.now() - t1} ms)`, good === 12,
        all.filter((x) => !(x.status === 200 && x.body.length === size)).map((x) => x.error || `${x.status} ${x.body && x.body.length}`).slice(0, 3).join('; '));
}

(async () => {
  for (const base of BASES) {
    const label = new URL(base).protocol.replace(':', '');
    console.log(`== ${label}: ${base}`);
    try { await headers(label, base); } catch (e) { bad(`${label} headers`, e.stack); }
    try { await browser(label, base); } catch (e) { bad(`${label} browser`, e.stack); }
    try { await resilience(label, base); } catch (e) { bad(`${label} resilience`, e.stack); }
  }
  console.log(`web_pages_check: ${pass} passed, ${fail} failed`);
  process.exit(fail ? 1 : 0);
})();
