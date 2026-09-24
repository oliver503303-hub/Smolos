// SmolOS Server: VM Station and Container Manager in a real browser
// (headless Chromium via Playwright), for tools/test_vmstation.py.
//
//   NODE_PATH=$(npm root -g) node tools/vm_ui_check.js OUTDIR HTTPS-URL USER PASSWORD [VM] [--containers NAME]
//
// Signs in, opens Package Center > VM Station, checks the list shows VM
// (when given) and opens its console (the Linux shell it runs), then opens
// Container Manager: with --containers NAME it must show Docker running and
// the container NAME in its list (tools/test_containers.py), else its
// Install page. Screenshots go to OUTDIR/vm-NN-name.png; "ok" / "FAIL"
// lines; exit 1 on a failed check or a JavaScript error of the page.
const { chromium } = require('playwright');
const path = require('path');

const argv = process.argv.slice(2);
const ci = argv.indexOf('--containers');
const CTNAME = ci >= 0 ? argv[ci + 1] : '';
if (ci >= 0) argv.splice(ci, 2);
const [OUT, BASE, USER, PASS, VMNAME] = argv;
let passed = 0, failed = 0, shot = 0;
const errors = [];
const sleep = ms => new Promise(r => setTimeout(r, ms));
function ok(what, cond, extra) {
  if (cond) { passed++; console.log('  ok   ' + what); }
  else { failed++; console.log('  FAIL ' + what + (extra ? '  (' + String(extra).slice(0, 300) + ')' : '')); }
}
async function snap(page, name) {
  // (a VM's console shows what the guest wrote: its words are not the page's)
  const bad = await page.evaluate(() => {
    const c = document.body.cloneNode(true);
    c.querySelectorAll('pre').forEach(p => p.remove());
    return (c.innerText.match(/\b(null|undefined|NaN)\b/g) || []).length;
  });
  ok(`no "null/undefined/NaN" on the page (${name})`, bad === 0, bad);
  const f = path.join(OUT, `vm-${String(++shot).padStart(2, '0')}-${name}.png`);
  await page.screenshot({ path: f });
  console.log('  shot ' + f);
}

(async () => {
  const b = await chromium.launch();
  const ctx = await b.newContext({ ignoreHTTPSErrors: true, viewport: { width: 1440, height: 900 } });
  const page = await ctx.newPage();
  page.on('pageerror', e => errors.push('page error: ' + e.message));
  page.on('console', m => { if (m.type() === 'error' && !/401|429|403|409|Failed to load resource/.test(m.text())) errors.push('console: ' + m.text()); });
  try {
    await page.goto(BASE + '/', { waitUntil: 'networkidle' });
    await page.waitForSelector('.card.login', { timeout: 30000 });
    await page.fill('.card.login input', USER);
    await page.click('button.round');
    await page.fill('.card.login input[type=password]', PASS);
    await page.click('button.round');
    await page.waitForSelector('.topbar', { timeout: 60000 });
    await sleep(1500);
    ok('signed in', true);
    await page.dblclick('.desk-icon:has-text("Package Center")');
    await page.waitForSelector('.win[aria-label="Package Center"] >> text=Virtualization', { timeout: 30000 });
    await snap(page, 'package-center');
    ok('Package Center lists VM Station and Container Manager',
      await page.isVisible('.win[aria-label="Package Center"] >> text=VM Station') && await page.isVisible('.win[aria-label="Package Center"] >> text=Container Manager'));
    ok('VM Station is not a row of the main menu', !(await page.evaluate(() => Object.keys(APPS).filter(k => !APPS[k].hidden).includes('vmstation'))));
    await page.click('.win[aria-label="Package Center"] .pkg:has-text("VM Station") button:has-text("Open")');
    await page.waitForSelector('.win[aria-label="VM Station"] h2:has-text("VM Station")', { timeout: 30000 });
    await page.waitForSelector('.win[aria-label="VM Station"] .bar-actions', { timeout: 60000 });
    await sleep(2500);
    if (VMNAME) {
      await page.waitForSelector(`.win[aria-label="VM Station"] table.grid >> text=${VMNAME}`, { timeout: 60000 });
      ok(`VM Station lists ${VMNAME}, running`, await page.isVisible(`.win[aria-label="VM Station"] tr:has-text("${VMNAME}") >> text=Running`));
    }
    await snap(page, 'vm-station');
    if (VMNAME) {
      await page.click(`.win[aria-label="VM Station"] tr:has-text("${VMNAME}") button:has-text("Console")`);
      await page.waitForSelector('.win[aria-label="VM console"] pre', { timeout: 30000 });
      await sleep(3000);
      if (!CTNAME) {             // (Container Manager's VM shows a sign-in prompt: nothing to run there)
        const inp = '.win[aria-label="VM console"] input.input';
        await page.fill(inp, 'echo FROM-THE-BROWSER-$((20+22))');
        await page.press(inp, 'Enter');
        let seen = false;
        for (let i = 0; i < 40 && !seen; i++) {
          await sleep(1000);
          seen = /FROM-THE-BROWSER-42/.test(await page.textContent('.win[aria-label="VM console"] pre'));
        }
        ok('a line typed in the console window runs in the VM (FROM-THE-BROWSER-42)', seen);
      }
      await snap(page, 'vm-console');
      const c = await page.$('.win[aria-label="VM console"] button.close');
      if (c) await c.click();
    }
    await page.click('.win[aria-label="Package Center"] .pkg:has-text("Container Manager") button:has-text("Open")').catch(async () => {
      await page.dblclick('.desk-icon:has-text("Package Center")');
      await page.click('.win[aria-label="Package Center"] .pkg:has-text("Container Manager") button:has-text("Open")');
    });
    await page.waitForSelector('.win[aria-label="Container Manager"] h2:has-text("Container Manager")', { timeout: 30000 });
    if (CTNAME) {
      const row = `.win[aria-label="Container Manager"] table.grid tr:has-text("${CTNAME}")`;
      await page.waitForSelector(row, { timeout: 120000 }).catch(() => {});
      ok('Container Manager shows Docker running', await page.isVisible('.win[aria-label="Container Manager"] >> text=/Docker \\d/'));
      ok(`Container Manager lists the container ${CTNAME}, running`, await page.isVisible(`${row} >> text=/Up /`));
      await snap(page, 'container-manager-running');
      await page.click('.win[aria-label="Container Manager"] .tabs button:has-text("Images")');
      await sleep(1500);
      ok('the Images tab lists nginx:alpine', await page.isVisible('.win[aria-label="Container Manager"] table.grid >> text=nginx:alpine'));
      await snap(page, 'container-manager-images');
    } else {
      await sleep(4000);
      ok('Container Manager offers Install (not installed yet)', await page.isVisible('.win[aria-label="Container Manager"] button:has-text("Install")'));
      await snap(page, 'container-manager');
    }
  } catch (e) {
    ok('the walk through VM Station finished', false, e.message);
    await page.screenshot({ path: path.join(OUT, 'vm-error.png') }).catch(() => {});
  }
  ok('no JavaScript errors on the page', errors.length === 0, errors.join(' | '));
  console.log(`vm_ui_check: ${passed} passed, ${failed} failed`);
  await b.close();
  process.exit(failed ? 1 : 0);
})();
