// SmolOS Server: Storage Manager's "Expand C:" in a real browser
// (headless Chromium via Playwright), v5.5. tools/test_grow.py runs it
// against a set-up server whose virtual disk was made bigger:
//
//   NODE_PATH=$(npm root -g) node tools/storage_ui_check.js OUTDIR https://127.0.0.1:PORT USER PASSWORD
//
// Signs in, opens Storage Manager (the disk shows unused space), presses
// Expand C:..., confirms, sees "C: grows at the next restart", presses
// Restart now and confirms. Screenshots: OUTDIR/storage-NN-name.png.
// The last line reads "storage_ui_check: N passed, 0 failed".
const { chromium } = require('playwright');
const path = require('path');

const [OUT, BASE, USER, PW] = process.argv.slice(2);
let passed = 0, failed = 0, shot = 0;
const errors = [];
function ok(what, cond, extra) {
  if (cond) { passed++; console.log('  ok   ' + what); }
  else { failed++; console.log('  FAIL ' + what + (extra ? '  (' + String(extra).slice(0, 300) + ')' : '')); }
}
async function snap(page, name) {
  shot++;
  await page.screenshot({ path: path.join(OUT, `storage-${String(shot).padStart(2, '0')}-${name}.png`) });
}
const sleep = ms => new Promise(r => setTimeout(r, ms));

(async () => {
  const b = await chromium.launch();
  const ctx = await b.newContext({ ignoreHTTPSErrors: true, viewport: { width: 1440, height: 900 } });
  const page = await ctx.newPage();
  page.on('pageerror', e => errors.push('page error: ' + e.message));
  try {
    await page.goto(BASE + '/', { waitUntil: 'networkidle' });
    await page.waitForSelector('.card.login');
    await page.fill('.card.login input', USER);
    await page.click('button.round');
    await page.fill('.card.login input[type=password]', PW);
    await page.click('button.round');
    await page.waitForSelector('.topbar', { timeout: 30000 });
    await sleep(1000);
    await page.dblclick('.desk-icon:has-text("Storage Manager")');
    await page.waitForSelector('.win[aria-label="Storage Manager"] .notice', { timeout: 30000 });
    await sleep(500);
    const t = await page.textContent('.win[aria-label="Storage Manager"]');
    ok('Storage Manager shows the unused part of the disk', /of the disk is not used/.test(t) && /QEMU HARDDISK/.test(t), t.slice(0, 300));
    await snap(page, 'unused-space');
    await page.click('.win .notice button:has-text("Expand C:")');
    await page.waitForSelector('.dialog .dh:has-text("Expand volume C:?")');
    await sleep(300);
    await snap(page, 'expand-confirm');
    await page.click('.dialog .btn:has-text("Expand at the next restart")');
    await page.waitForSelector('.win .notice >> text=C: grows at the next restart', { timeout: 30000 });
    await sleep(500);
    await snap(page, 'expand-pending');
    ok('after confirming: C: grows at the next restart', true);
    await page.click('.win .notice button:has-text("Restart now")');
    await page.waitForSelector('.dialog .dh:has-text("Restart the server?")');
    await page.click('.dialog .btn:has-text("Restart")');
    await page.waitForSelector('.shutdown-screen', { timeout: 30000 });
    ok('the server restarts', true);
    await snap(page, 'restarting');
  } catch (e) {
    ok('the Storage Manager journey ran to its end', false, e.message);
  }
  ok('no JavaScript errors', errors.length === 0, errors.join(' | '));
  await b.close();
  console.log(`storage_ui_check: ${passed} passed, ${failed} failed`);
  process.exit(failed ? 1 : 0);
})();
