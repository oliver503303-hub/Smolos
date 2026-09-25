// SmolOS Server: the web admin in a real browser (headless Chromium via
// Playwright), against a Server edition VM whose ports 5000/5001 are
// forwarded to the same ports on 127.0.0.1.
//
//   NODE_PATH=$(npm root -g) node tools/server_ui_check.js OUTDIR [http://127.0.0.1:5000]
//
// Walks what an owner does with a new server: the setup wizard, the move
// to HTTPS, sign-in (a wrong password first), the desktop, the main
// menu, every app (Control Panel pages, User & Group, File Station with
// an upload and a download, Terminal, Resource Monitor, Log Center,
// Package Center, Storage Manager, Help), the user menu and sign-out.
// Screenshots go to OUTDIR/ui-NN-name.png. Fails on a failed check, a
// JavaScript error or a failed request of the page.
const { chromium } = require('playwright');
const fs = require('fs');
const path = require('path');

const OUT = process.argv[2] || '.';
const BASE = process.argv[3] || 'http://127.0.0.1:5000';
const U = new URL(BASE);
const HTTPS = `https://${U.hostname}:5001`;
// v5.6: the version the build carries
const VER = /SMOLOS_VERSION_STR\s+"([^"]+)"/.exec(fs.readFileSync(path.join(__dirname, '..', 'include', 'smolos', 'version.h'), 'utf8'))[1];
const VER_RE = VER.replace(/\./g, '\\.');
let passed = 0, failed = 0, shot = 0;
const errors = [];
function ok(what, cond, extra) {
  if (cond) { passed++; console.log('  ok   ' + what); }
  else { failed++; console.log('  FAIL ' + what + (extra ? '  (' + String(extra).slice(0, 300) + ')' : '')); }
}
async function snap(page, name) {
  // nothing on the page may read null / undefined / NaN (a value that went missing)
  const bad = await page.evaluate(() => (document.body.innerText.match(/\b(null|undefined|NaN)\b/g) || []).length);
  ok(`no "null/undefined/NaN" on the page (${name})`, bad === 0, bad);
  shot++;
  const f = path.join(OUT, `ui-${String(shot).padStart(2, '0')}-${name}.png`);
  await page.screenshot({ path: f });
  console.log('  shot ' + f);
}
const sleep = ms => new Promise(r => setTimeout(r, ms));

(async () => {
  const b = await chromium.launch();
  const ctx = await b.newContext({ ignoreHTTPSErrors: true, viewport: { width: 1440, height: 900 }, acceptDownloads: true });
  const page = await ctx.newPage();
  page.on('pageerror', e => errors.push('page error: ' + e.message));
  page.on('console', m => { if (m.type() === 'error' && !/401|429|403|409|Failed to load resource/.test(m.text())) errors.push('console: ' + m.text()); });
  // (a request the browser itself cancelled, net::ERR_ABORTED, is no fault:
  // the notifications poll in flight when Sign out changes the page)
  page.on('requestfailed', r => {
    const why = (r.failure() || {}).errorText || '';
    if (!/webapi\/(state|power)/.test(r.url()) && !/ERR_ABORTED/.test(why)) errors.push('request failed: ' + r.url() + ' ' + why);
  });

  console.log('== setup wizard (' + BASE + ')');
  await page.goto(BASE + '/', { waitUntil: 'networkidle' });
  await page.waitForSelector('text=Welcome to SmolOS Server', { timeout: 20000 });
  await snap(page, 'setup-welcome');
  await page.click('button:has-text("Set up")');
  await page.waitForSelector('text=Create your administrator account');
  await page.fill('#wz-name', 'HomeServer');
  await page.fill('#wz-user', 'Oliver');
  await page.fill('#wz-password', 'short');
  await page.fill('#wz-confirm', 'short');
  await page.click('button:has-text("Next")');
  ok('the wizard refuses a short password', await page.isVisible('text=at least 8 characters'));
  await page.fill('#wz-password', 'Server-Pass-2026');
  await page.fill('#wz-confirm', 'Server-Pass-2026');
  await sleep(400);                                 // the strength bar's animation
  await snap(page, 'setup-account');
  await page.click('button:has-text("Next")');
  await page.waitForSelector('text=Choose how to update SmolOS Server');
  await snap(page, 'setup-updates');
  await page.click('button:has-text("Next")');
  await page.waitForSelector('text=Recommended packages');
  await page.click('.pkg-choice:has-text("Terminal & SSH") .switch');
  await snap(page, 'setup-packages');
  await page.click('button:has-text("Create")');
  await page.waitForSelector('text=Your server is ready', { timeout: 60000 });
  await page.waitForSelector('a.btn.primary:not(.disabled):has-text("Go")', { timeout: 180000 });
  await snap(page, 'setup-ready');
  const href = await page.getAttribute('a.btn.primary:has-text("Go")', 'href');
  ok('"Go" leads to HTTPS on 5001', href === HTTPS + '/', href);

  console.log('== HTTP now points to HTTPS');
  const r0 = await page.request.get(BASE + '/', { maxRedirects: 0 });
  ok('HTTP / answers 302 to HTTPS', r0.status() === 302 && (r0.headers()['location'] || '').startsWith('https://'), r0.status());

  console.log('== sign-in');
  await page.goto(HTTPS + '/', { waitUntil: 'networkidle' });
  await page.waitForSelector('.card.login');
  const name = await page.textContent('.login-brand .name');
  ok('the sign-in page shows the server name', name === 'HomeServer', name);
  await snap(page, 'sign-in');
  await page.fill('.card.login input', 'Oliver');
  await page.click('button.round');
  await page.fill('.card.login input[type=password]', 'wrong-password');
  await page.click('button.round');
  await page.waitForSelector('.card.login .error:has-text("incorrect")', { timeout: 30000 });
  ok('a wrong password is refused', true);
  await page.fill('.card.login input[type=password]', 'Server-Pass-2026');
  await snap(page, 'sign-in-password');
  await page.click('button.round');
  await page.waitForSelector('.topbar', { timeout: 30000 });
  await page.waitForSelector('#w-health .health', { timeout: 30000 });
  await sleep(1500);
  await snap(page, 'desktop');
  ok('the desktop shows its icons', (await page.$$('.desk-icon')).length >= 7);
  ok('System Health says Healthy', await page.isVisible('#w-health >> text=Healthy'));

  console.log('== main menu');
  await page.click('.topbar .tb-btn[title="Main Menu"]');
  await page.waitForSelector('.mainmenu .mm-item');
  await snap(page, 'main-menu');
  await page.fill('.mainmenu input', 'file');
  ok('the main menu search finds File Station', (await page.$$('.mainmenu .mm-item')).length === 1 && await page.isVisible('.mainmenu >> text=File Station'));
  await page.keyboard.press('Escape');
  await page.click('.desk', { position: { x: 700, y: 500 } });

  const openApp = async title => {
    await page.dblclick(`.desk-icon:has-text("${title}")`);
    await page.waitForSelector(`.win[aria-label="${title}"]`);
    await sleep(800);
  };
  const closeTop = async () => {
    const wins = await page.$$('.win');
    for (const w of wins) { const c = await w.$('button.close'); if (c) await c.click(); }
  };

  console.log('== Control Panel');
  await openApp('Control Panel');
  await snap(page, 'control-panel');
  await page.click('.win .cp-item:has-text("Network")');
  await page.waitForSelector('.win h2:has-text("Network")');
  await sleep(500);
  await snap(page, 'cp-network');
  ok('Network shows the address', await page.isVisible('.win >> text=10.0.2.15'));
  await page.click('.win .side button:has-text("File Services")');
  await page.waitForSelector('.win h2:has-text("File Services")');
  await sleep(400);
  await snap(page, 'cp-file-services');
  await page.click('.win .side button:has-text("User & Group")');
  await page.waitForSelector('.win table.grid >> text=Oliver');
  await page.click('.win button:has-text("Create")');
  await page.fill('.dialog input[name=name]', 'anna');
  await page.fill('.dialog input[name=password]', 'anna-pass-123');
  await page.fill('.dialog input[name=confirm]', 'anna-pass-123');
  await page.click('.dialog button:has-text("Create")');
  await page.waitForSelector('.win table.grid >> text=anna', { timeout: 30000 });
  ok('User & Group created the account anna', true);
  await sleep(500);
  await snap(page, 'cp-users');
  // v5.5: Delete with "Also delete its folder" ticked removes C:\Users\<name>
  // (the box was read after the dialog had left the page: always "no")
  await page.click('.win button:has-text("Create")');
  await page.fill('.dialog input[name=name]', 'temp');
  await page.fill('.dialog input[name=password]', 'temp-pass-123');
  await page.fill('.dialog input[name=confirm]', 'temp-pass-123');
  await page.click('.dialog button:has-text("Create")');
  await page.waitForSelector('.win table.grid >> text=temp', { timeout: 30000 });
  await page.evaluate(() => api('files', { op: 'mkdir', path: '/Users', name: 'temp' }).catch(() => 0));
  const homes = () => page.evaluate(async () => (await api('files?path=' + encodeURIComponent('/Users'))).entries.map(e => e[0]));
  const before = await homes();
  await page.click('.win table.grid >> text=temp');
  await page.click('.win button.danger:has-text("Delete")');
  await page.check('.dialog #deltree');
  await page.click('.dialog button:has-text("Delete")');
  await page.waitForFunction(() => !/\btemp\b/.test((document.querySelector('.win table.grid') || {}).textContent || ''), null, { timeout: 30000 });
  await sleep(500);
  const after = await homes();
  ok('Delete with "Also delete its folder" removes C:\\Users\\temp', before.includes('temp') && !after.includes('temp'), JSON.stringify([before, after]));
  await page.click('.win .side button:has-text("Info Center")');
  await page.waitForSelector('.win h2:has-text("Info Center")');
  await sleep(800);
  await snap(page, 'cp-info-center');
  ok('Info Center shows the product', await page.isVisible('.win >> text=SmolOS Server ' + VER));
  // v5.6 Phase 6: the Memory tab: programs, the disk cache, the kernel, free, swap
  await page.click('.win .tabs button:has-text("Memory")');
  await sleep(400);
  {
    const t = await page.textContent('.win');
    ok('Info Center: the Memory tab shows the programs, the disk cache, the kernel, free memory and swap',
      ['Programs', 'Disk cache', 'Kernel', 'Free', 'Swap'].every(w => t.includes(w)), t.slice(0, 300));
    await snap(page, 'cp-info-memory');
  }
  await page.click('.win .side button:has-text("Terminal & SSH")');
  await page.waitForSelector('.win h2:has-text("Terminal & SSH")');
  await sleep(500);
  await snap(page, 'cp-ssh');
  ok('SSH was switched on in the wizard', await page.isChecked('.win .setrow:has-text("Enable SSH service") input'));
  await page.click('.win .side button:has-text("Regional Options")');
  await page.waitForSelector('.win h2:has-text("Regional Options")');
  await sleep(400);
  await snap(page, 'cp-regional');
  await page.click('.win .side button:has-text("Login Portal")');
  await page.waitForSelector('.win h2:has-text("Login Portal")');
  await sleep(400);
  await snap(page, 'cp-login-portal');
  await page.click('.win .side button:has-text("Hardware & Power")');
  await page.waitForSelector('.win h2:has-text("Hardware & Power")');
  await sleep(400);
  await snap(page, 'cp-power');
  // v5.6 Phase 5: the Processor section: a row per running core, core 0 the kernel's
  {
    const info = await page.evaluate(() => api('info'));
    const nrun = +((info.cores_cfg || {}).running || info.cores || 1);
    const rows = await page.$$('.win table.grid.cores tbody tr');
    const first = rows.length ? await rows[0].textContent() : '';
    ok('Hardware & Power shows the Processor section, a row per core (' + nrun + ')',
      await page.isVisible('.win h3:has-text("Processor")') && rows.length === nrun && /Kernel/.test(first), rows.length + ' rows; ' + first);
  }
  await page.click('.win .side button:has-text("Web Station")');
  await page.waitForSelector('.win h2:has-text("Web Station")');
  await sleep(400);
  await snap(page, 'cp-web-station');
  await page.click('.win .side button:has-text("Security")');
  await page.waitForSelector('.win h2:has-text("Security")');
  await sleep(400);
  await snap(page, 'cp-security');
  ok('Security shows a certificate fingerprint', /[0-9A-F]{2}(:[0-9A-F]{2}){31}/.test(await page.textContent('.win code.fp')));
  // v5.5: the manual update: upload the real update file, see what it is,
  // cancel (installing restarts the VM: tools/test_vm.py does that part)
  await page.click('.win .side button:has-text("Update & Restore")');
  await page.waitForSelector('.win h2:has-text("Update & Restore")');
  const sup = path.join(__dirname, '..', 'build-server', `smolos-${VER}-server.sup`);
  if (fs.existsSync(sup)) {
    await page.setInputFiles('.win input[type=file][accept=".sup"]', sup);
    await page.waitForSelector('.dialog .dh:has-text("Update SmolOS Server?")', { timeout: 180000 });
    await sleep(300);
    await snap(page, 'cp-update-confirm');
    const txt = await page.textContent('.dialog');
    ok('the update dialog shows the file\'s version and the snapshot advice', new RegExp('SmolOS Server ' + VER_RE).test(txt) && /snapshot/i.test(txt), txt.slice(0, 200));
    await page.click('.dialog .btn:has-text("Cancel")');
    await sleep(500);
    ok('cancel closes the dialog', !(await page.$('.dialog')));
  } else ok('the update file exists for the UI test (' + sup + ')', false);
  await snap(page, 'cp-update');
  await closeTop();

  console.log('== File Station');
  await openApp('File Station');
  await page.waitForSelector('.win .fs-tree button:has-text("Users")');
  await page.click('.win .fs-tree button:has-text("Oliver")');
  await page.waitForSelector('.win .fs-path .crumbs >> text=Oliver');
  await page.waitForSelector('.win table.grid.fs >> text=Documents');
  const up = path.join(OUT, 'upload-test.txt');
  const content = 'Hello from the File Station test.\n'.repeat(3000);
  fs.writeFileSync(up, content);
  await page.setInputFiles('.win input[type=file]', up);
  await page.waitForSelector('.win table.grid.fs >> text=upload-test.txt', { timeout: 60000 });
  ok('File Station uploaded a file', true);
  await page.click('.win button:has-text("Create folder")');
  await page.fill('.dialog input[name=name]', 'Projects');
  await page.click('.dialog button:has-text("Create")');
  await page.waitForSelector('.win table.grid.fs >> text=Projects');
  await sleep(500);
  await snap(page, 'file-station');
  const [dl] = await Promise.all([page.waitForEvent('download'), page.dblclick('.win table.grid.fs tr:has-text("upload-test.txt")')]);
  const dlPath = path.join(OUT, 'download-test.txt');
  await dl.saveAs(dlPath);
  ok('File Station downloaded the same file', fs.readFileSync(dlPath, 'utf8') === content);
  await page.click('.win table.grid.fs tr:has-text("upload-test.txt")', { button: 'right' });
  await page.waitForSelector('.popup');
  await snap(page, 'file-station-menu');
  await page.click('.popup button:has-text("Delete")');
  await page.click('.dialog button:has-text("Delete")');
  // (the list comes back when the server has deleted it: 20 s at most on a busy host)
  await page.waitForSelector('.win table.grid.fs >> text=upload-test.txt', { state: 'detached', timeout: 20000 }).catch(() => {});
  ok('File Station deleted the file', !(await page.isVisible('.win table.grid.fs >> text=upload-test.txt')));
  await closeTop();

  console.log('== Terminal');
  await openApp('Terminal');
  const term = '.win .term input';
  for (const cmd of ['ver', 'whoami', 'net', 'services']) {
    await page.fill(term, cmd);
    await page.press(term, 'Enter');
    await sleep(900);
  }
  await snap(page, 'terminal');
  const tout = await page.textContent('.win .term .out');
  ok('Terminal: ver says SmolOS Server', new RegExp('SmolOS Server v' + VER_RE).test(tout), tout.slice(0, 200));
  ok('Terminal: whoami is Oliver (Administrator)', /Oliver \(Administrator\)/.test(tout));
  // v5.5: only cls clears the window: a file with a "clear screen" escape
  // in it (shown with type) cannot wipe what is there or colour it
  const upStatus = await page.evaluate(async () => {
    const r = await fetch('/webapi/upload?dir=' + encodeURIComponent('/Users/Oliver') + '&name=esc.txt&overwrite=1',
      { method: 'POST', headers: { 'X-CSRF-Token': S.csrf, 'Content-Type': 'application/octet-stream' }, body: 'before\x1b[2J\x1b[Hafter\x1b[31m red\n' });
    await r.text();                                   // (an answer left unread counts as a failed request at sign-out)
    return r.status;
  });
  await page.fill(term, 'type esc.txt');
  await page.press(term, 'Enter');
  await sleep(1200);
  const t2 = await page.textContent('.win .term .out');
  ok('Terminal: a file\'s escape codes do not clear the window', upStatus === 200 && new RegExp('SmolOS Server v' + VER_RE).test(t2) && /beforeafter red/.test(t2) && !/\x1b/.test(t2), t2.slice(-200));
  await page.fill(term, 'cls');
  await page.press(term, 'Enter');
  await sleep(900);
  const t3 = await page.textContent('.win .term .out');
  ok('Terminal: cls clears it', !new RegExp('SmolOS Server v' + VER_RE).test(t3) && !/before/.test(t3), t3.slice(0, 200));
  await closeTop();

  console.log('== Resource Monitor, Log Center, Package Center, Storage Manager, Help');
  await openApp('Resource Monitor');
  await sleep(6000);
  await snap(page, 'resource-monitor');
  ok('Resource Monitor shows CPU and memory', /%/.test(await page.textContent('.win .graph .gh span')));
  {
    // v5.6 Phase 5: a graph per core with 2 or more, none with one; the Cores tab
    const info = await page.evaluate(() => api('info'));
    const n = info.cores || 1;
    const graphs = (await page.$$('.win .graphs.cores .graph')).length;
    ok('Resource Monitor: ' + (n >= 2 ? 'a graph per core (' + n + ')' : 'no core graphs with one core'), n >= 2 ? graphs === n : graphs === 0, graphs + ' core graphs');
    await page.click('.win .side button:has-text("Cores")');
    await page.waitForSelector('.win pre.log.box:has-text("core 0")', { timeout: 20000 });
    await snap(page, 'resource-monitor-cores');
    ok('Resource Monitor\'s Cores tab shows each core', /core 0\s+APIC id/.test(await page.textContent('.win pre.log.box')));
  }
  await closeTop();
  await openApp('Log Center');
  await page.waitForSelector('.win table.logt tbody tr', { timeout: 20000 });
  await sleep(500);
  await snap(page, 'log-center');
  ok('Log Center lists the sign-in', await page.isVisible('.win table.logt >> text=signed in'));
  await closeTop();
  await openApp('Package Center');
  await page.waitForSelector('.win .pkg');
  await page.click('.win .pkg:has-text("Web Station") >> nth=0 >> button:has-text("Run")');
  await page.waitForSelector('.toast:has-text("Web Station started")', { timeout: 30000 });
  await sleep(6000);
  await snap(page, 'package-center');
  ok('Package Center started Web Station', await page.isVisible('.win .pkg:has-text("Web Station") >> nth=0 >> button:has-text("Stop")'));
  await closeTop();
  await openApp('Storage Manager');
  await snap(page, 'storage-manager');
  await closeTop();
  await openApp('Help');
  await snap(page, 'help');
  await closeTop();

  console.log('== windows');
  await openApp('Control Panel');
  await openApp('File Station');
  await page.dblclick('.win[aria-label="File Station"] .win-title');
  await sleep(400);
  ok('a window maximizes', await page.$eval('.win[aria-label="File Station"]', e => e.classList.contains('max')));
  await page.dblclick('.win[aria-label="File Station"] .win-title');
  await page.click('.win[aria-label="File Station"] button[title="Minimize"]');
  ok('a window minimizes', await page.$eval('.win[aria-label="File Station"]', e => e.style.display === 'none'));
  await page.click('.tb-task[title="File Station"]');
  ok('the task bar brings it back', await page.$eval('.win[aria-label="File Station"]', e => e.style.display === ''));
  await snap(page, 'two-windows');
  await closeTop();

  console.log('== user menu, sign-out');
  await page.click('.tb-user');
  await page.waitForSelector('.popup');
  await snap(page, 'user-menu');
  await page.click('.popup button:has-text("Sign out")');
  await page.waitForSelector('.card.login', { timeout: 30000 });
  ok('signed out', true);
  const st = await page.request.get(HTTPS + '/webapi/info');
  ok('the API refuses the old session', st.status() === 401, st.status());

  ok('no JavaScript errors or failed requests', errors.length === 0, errors.join(' | '));
  await b.close();
  console.log(`server_ui_check: ${passed} passed, ${failed} failed`);
  process.exit(failed ? 1 : 0);
})().catch(e => { console.log('server_ui_check: FAILED: ' + e.stack); console.log(`server_ui_check: ${passed} passed, ${failed + 1} failed`); process.exit(1); });
