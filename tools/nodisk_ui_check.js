// SmolOS Server: without an IDE disk C: is in memory, and the setup page
// must say so before anyone sets the server up (v5.5). tools/test_vm.py
// runs it against a server started on a q35 machine (its disk sits on
// AHCI, which SmolOS does not drive):
//
//   NODE_PATH=$(npm root -g) node tools/nodisk_ui_check.js OUTDIR http://127.0.0.1:PORT
//
// Screenshot: OUTDIR/nodisk-setup.png. The last line reads
// "nodisk_ui_check: N passed, 0 failed".
const { chromium } = require('playwright');
const path = require('path');

const [OUT, BASE] = process.argv.slice(2);
let passed = 0, failed = 0;
const errors = [];
function ok(what, cond, extra) {
  if (cond) { passed++; console.log('  ok   ' + what); }
  else { failed++; console.log('  FAIL ' + what + (extra ? '  (' + String(extra).slice(0, 300) + ')' : '')); }
}

(async () => {
  const b = await chromium.launch();
  const page = await (await b.newContext({ viewport: { width: 1440, height: 900 } })).newPage();
  page.on('pageerror', e => errors.push('page error: ' + e.message));
  try {
    await page.goto(BASE + '/', { waitUntil: 'networkidle' });
    await page.waitForSelector('.wz-welcome', { timeout: 30000 });
    await new Promise(r => setTimeout(r, 500));
    const t = await page.textContent('.card.wizard');
    ok('the setup page warns: No disk found', /No disk found/.test(t) && /lost when it restarts/.test(t) && /IDE/.test(t), t.slice(0, 300));
    ok('the button says "Set up anyway"', /Set up anyway/.test(t), t.slice(0, 300));
    await page.screenshot({ path: path.join(OUT, 'nodisk-setup.png') });
  } catch (e) {
    ok('the setup page loaded', false, e.message);
  }
  ok('no JavaScript errors', errors.length === 0, errors.join(' | '));
  await b.close();
  console.log(`nodisk_ui_check: ${passed} passed, ${failed} failed`);
  process.exit(failed ? 1 : 0);
})();
