// SmolOS Server: VM Station and Container Manager in a real browser
// (headless Chromium via Playwright), for tools/test_vmstation.py.
//
//   NODE_PATH=$(npm root -g) node tools/vm_ui_check.js OUTDIR HTTPS-URL USER PASSWORD [VM] [--containers NAME]
//
// Signs in, opens Package Center > VM Station, checks the list shows VM
// (when given) and opens its console (the Linux shell it runs), then opens
// Container Manager: with --containers NAME it must show Docker running and
// the container NAME in its list (tools/test_containers.py), and see Docker
// again after Shut down and a start from VM Station; else its Install page.
// Without --containers, with VM (it runs Linux; C:\Users\Public holds
// Alpine's vmlinuz-virt and initramfs-virt), VM Station's own dialogs too:
// a VM called "containers" is refused; VM is stopped with its Stop button;
// Create... with the default disk makes "uivm" with its kernel, initrd and
// command line saved (Settings... shows them), it starts to a Linux shell
// that answers in its Console; Settings... refuses a value it cannot pass
// and saves one it can; Disks... adds and removes a disk; Delete... deletes.
// Screenshots go to OUTDIR/vm-NN-name.png; "ok" / "FAIL" lines; exit 1 on a
// failed check or a JavaScript error of the page.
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
// every toast shown, "OK text" / "BAD text" (they go away after a few seconds)
const watchToasts = page => page.evaluate(() => {
  window.__toasts = [];
  new MutationObserver(ms => ms.forEach(m => m.addedNodes.forEach(e => {
    if (e.classList && e.classList.contains('toast')) window.__toasts.push((e.classList.contains('bad') ? 'BAD ' : 'OK ') + e.textContent);
  }))).observe(document.body, { childList: true, subtree: true });
});
const toastCount = page => page.evaluate(() => window.__toasts.length);
// the first toast after the first n; '' when none came within ms
async function toastAfter(page, n, ms) {
  for (let t = 0; t < ms; t += 250) {
    const all = await page.evaluate(() => window.__toasts);
    if (all.length > n) return all[n];
    await sleep(250);
  }
  return '';
}
// the `vm` command's key=value answer, through the web admin's Terminal API
const vmKv = (page, line) => page.evaluate(async l => vmKV((await api('shell', { line: l, cwd: '/' })).out), line);
async function waitFor(fn, ms, step) {
  for (let t = 0; t < ms; t += step || 1000) { const v = await fn(); if (v) return v; await sleep(step || 1000); }
  return null;
}

(async () => {
  const b = await chromium.launch();
  const ctx = await b.newContext({ ignoreHTTPSErrors: true, viewport: { width: 1440, height: 900 } });
  const page = await ctx.newPage();
  page.on('pageerror', e => errors.push('page error: ' + e.message));
  page.on('console', m => { if (m.type() === 'error' && !/401|429|403|409|Failed to load resource/.test(m.text())) errors.push('console: ' + m.text()); });
  const VS = '.win[aria-label="VM Station"]', CM = '.win[aria-label="Container Manager"]';
  const row = name => `${VS} tr:has(b:text-is("${name}"))`;
  // More > item of a VM's row
  const more = async (name, item) => {
    await page.click(`${row(name)} button:has-text("More")`);
    await page.click(`.menu.popup button:has-text("${item}")`);
  };
  // a form dialog: fill its inputs, press the button
  const form = async (values, button) => {
    await page.waitForSelector('.overlay .dialog', { timeout: 15000 });
    for (const k in values) await page.fill(`.overlay .dialog input[name="${k}"]`, String(values[k]));
    await page.click(`.overlay .dialog .df button:has-text("${button}")`);
  };
  const confirmIt = async label => { await page.waitForSelector('.overlay .dialog', { timeout: 15000 }); await page.click(`.overlay .dialog .df button:has-text("${label}")`); };
  const stateOf = async name => ((await vmKv(page, 'vm show ' + name)).state || '');
  try {
    await page.goto(BASE + '/', { waitUntil: 'networkidle' });
    await page.waitForSelector('.card.login', { timeout: 30000 });
    await page.fill('.card.login input', USER);
    await page.click('button.round');
    await page.fill('.card.login input[type=password]', PASS);
    await page.click('button.round');
    await page.waitForSelector('.topbar', { timeout: 60000 });
    await watchToasts(page);
    await sleep(1500);
    ok('signed in', true);
    await page.dblclick('.desk-icon:has-text("Package Center")');
    await page.waitForSelector('.win[aria-label="Package Center"] >> text=Virtualization', { timeout: 30000 });
    await snap(page, 'package-center');
    ok('Package Center lists VM Station and Container Manager',
      await page.isVisible('.win[aria-label="Package Center"] >> text=VM Station') && await page.isVisible('.win[aria-label="Package Center"] >> text=Container Manager'));
    ok('VM Station is not a row of the main menu', !(await page.evaluate(() => Object.keys(APPS).filter(k => !APPS[k].hidden).includes('vmstation'))));
    await page.click('.win[aria-label="Package Center"] .pkg:has-text("VM Station") button:has-text("Open")');
    await page.waitForSelector(`${VS} h2:has-text("VM Station")`, { timeout: 30000 });
    await page.waitForSelector(`${VS} .bar-actions`, { timeout: 60000 });
    await sleep(2500);
    if (VMNAME) {
      await page.waitForSelector(`${VS} table.grid >> text=${VMNAME}`, { timeout: 60000 });
      ok(`VM Station lists ${VMNAME}, running`, await page.isVisible(`${row(VMNAME)} >> text=Running`));
    }
    await snap(page, 'vm-station');
    if (VMNAME) {
      await page.click(`${row(VMNAME)} button:has-text("Console")`);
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
    if (VMNAME && !CTNAME) {
      // the Processor page VM Station links to when no core is kept free (it was "hardware": no such page)
      await page.evaluate(() => openApp('controlpanel', 'power'));
      ok('the Processor settings link opens Control Panel > Hardware & Power',
        await page.waitForSelector('.win[aria-label="Control Panel"] h2:has-text("Hardware & Power")', { timeout: 30000 }).then(() => true, () => false));
      await page.click('.win[aria-label="Control Panel"] button.close');
      await page.evaluate(() => openApp('vmstation'));

      // a VM called "containers" (Container Manager's) is refused, and nothing changes
      let n = await toastCount(page);
      await page.click(`${VS} button:has-text("Create...")`);
      await form({ name: 'containers', mem: 256, disk: 16, kernel: 'C:\\Users\\Public\\vmlinuz-virt', cmdline: 'console=ttyS0' }, 'Create');
      let t = await toastAfter(page, n, 15000);
      ok('Create... refuses the name "containers" with a message (' + t + ')', /^BAD .*VM Station's own name/.test(t), t);
      ok('... and nothing was made or changed', /no virtual machine/.test((await page.evaluate(async () => (await api('shell', { line: 'vm show containers', cwd: '/' })).out))));

      // VM's Stop button (one core is kept free: the new VM needs it)
      n = await toastCount(page);
      await page.click(`${row(VMNAME)} button:has-text("Stop")`);
      await confirmIt('Stop');
      t = await toastAfter(page, n, 30000);
      ok(`Stop stops ${VMNAME} (${t})`, /^OK Stopp/.test(t) && await waitFor(async () => (await stateOf(VMNAME)) === 'stopped', 30000), t);

      // Create... with the default disk (1024 MiB): kernel, initrd and command line in the same request
      n = await toastCount(page);
      await page.click(`${VS} button:has-text("Create...")`);
      await page.waitForSelector('.overlay .dialog input[name="disk"]', { timeout: 15000 });
      const ddef = await page.inputValue('.overlay .dialog input[name="disk"]');
      await form({ name: 'uivm', mem: 256, kernel: 'C:\\Users\\Public\\vmlinuz-virt', initrd: 'C:\\Users\\Public\\initramfs-virt', cmdline: 'console=ttyS0 rdinit=/bin/sh' }, 'Create');
      t = await toastAfter(page, n, 30000);
      ok(`Create... with the default disk (${ddef} MiB) makes uivm (${t})`, ddef === '1024' && /^OK uivm was created/.test(t), t);
      await page.waitForSelector(`${row('uivm')}`, { timeout: 30000 });
      await snap(page, 'vm-station-making-disk');
      const t0 = Date.now();
      const made = await waitFor(async () => (await stateOf('uivm')) === 'stopped', 600000, 3000);
      ok(`its 1024 MiB disk was written (${Math.round((Date.now() - t0) / 1000)} s)`, !!made);
      const kv = await vmKv(page, 'vm show uivm');
      ok('the server has its kernel, initrd, command line and disk', kv.kernel === 'C:\\Users\\Public\\vmlinuz-virt' && kv.initrd === 'C:\\Users\\Public\\initramfs-virt' &&
        kv.cmdline === 'console=ttyS0 rdinit=/bin/sh' && kv.disk1_mib === '1024' && kv.mem === '256', JSON.stringify(kv));

      // More > Settings...: what it shows, a value it cannot pass (refused), one it can (saved)
      await sleep(3500);                 // (the list redraws every 3 s)
      await more('uivm', 'Settings...');
      await page.waitForSelector('.overlay .dialog input[name="cmdline"]', { timeout: 15000 });
      const shown = {};
      for (const k of ['kernel', 'initrd', 'cmdline', 'mem']) shown[k] = await page.inputValue(`.overlay .dialog input[name="${k}"]`);
      ok('More > Settings... opens and shows them', shown.kernel === kv.kernel && shown.initrd === kv.initrd && shown.cmdline === kv.cmdline && shown.mem === '256', JSON.stringify(shown));
      n = await toastCount(page);
      await form({ cmdline: 'console=ttyS0 rdinit=/bin/sh dyndbg="file a.c +p"' }, 'Save');
      t = await toastAfter(page, n, 15000);
      ok(`Settings... refuses a value with a space and a " (${t})`, /^BAD .*double quote/.test(t) && (await vmKv(page, 'vm show uivm')).cmdline === kv.cmdline, t);
      const cc = await page.evaluate(async () => (await api('shell', { line: 'vm set uivm "cmdline=a\nb"', cwd: '/' })).out);
      ok('the server refuses a line break in a value (vm.cfg would get a line of it)', /no control characters/.test(cc) && (await vmKv(page, 'vm show uivm')).cmdline === kv.cmdline, cc);
      await sleep(3500);
      await more('uivm', 'Settings...');
      n = await toastCount(page);
      await form({ mem: 320 }, 'Save');
      t = await toastAfter(page, n, 15000);
      ok(`Settings... saves a change (${t})`, /^OK Saved/.test(t) && (await vmKv(page, 'vm show uivm')).mem === '320', t);

      // it starts to a Linux shell that answers in its Console
      await sleep(3500);
      n = await toastCount(page);
      await page.click(`${row('uivm')} button:has-text("Start")`);
      t = await toastAfter(page, n, 30000);
      ok(`Start starts uivm (${t})`, /^OK Starting 'uivm'/.test(t), t);
      await sleep(3500);
      await page.click(`${row('uivm')} button:has-text("Console")`);
      await page.waitForSelector('.win[aria-label="VM console"] pre', { timeout: 30000 });
      const shell = await waitFor(async () => /[~/] # /.test(await page.textContent('.win[aria-label="VM console"] pre')), 300000, 2000);
      let answered = false;
      if (shell) {
        const inp = '.win[aria-label="VM console"] input.input';
        await page.fill(inp, 'echo UI-VM-$((6*7))');
        await page.press(inp, 'Enter');
        answered = !!(await waitFor(async () => /UI-VM-42/.test(await page.textContent('.win[aria-label="VM console"] pre')), 60000));
      }
      ok('the VM made with Create... starts to a Linux shell that answers (UI-VM-42)', shell && answered, (await page.textContent('.win[aria-label="VM console"] pre')).slice(-300));
      await snap(page, 'uivm-console');
      await page.click('.win[aria-label="VM console"] button.close');
      await page.evaluate(() => openApp('vmstation'));
      n = await toastCount(page);
      await page.click(`${row('uivm')} button:has-text("Stop")`);
      await confirmIt('Stop');
      await toastAfter(page, n, 30000);
      ok('uivm stopped', !!(await waitFor(async () => (await stateOf('uivm')) === 'stopped', 30000)));

      // More > Disks...: add a disk, then remove it
      await sleep(3500);
      await more('uivm', 'Disks...');
      await page.waitForSelector('.overlay .dialog >> text=Disk 1', { timeout: 15000 });
      ok('More > Disks... lists disk 1 (1024 MiB)', await page.isVisible('.overlay .dialog tr:has-text("Disk 1") >> text=1024 MiB'));
      n = await toastCount(page);
      await page.fill('.overlay .dialog .field input', '16');
      await page.click('.overlay .dialog .df button:has-text("Add disk")');
      t = await toastAfter(page, n, 15000);
      const added = /^OK Making disk 2/.test(t) && await waitFor(async () => { const k = await vmKv(page, 'vm show uivm'); return k.state === 'stopped' && k.disk2_mib === '16'; }, 120000, 2000);
      ok(`Disks... adds a disk (${t})`, !!added, t);
      await sleep(3500);
      await more('uivm', 'Disks...');
      await page.waitForSelector('.overlay .dialog >> text=Disk 2', { timeout: 15000 });
      await page.click('.overlay .dialog tr:has-text("Disk 2") button:has-text("Remove")');
      n = await toastCount(page);
      await confirmIt('Remove');
      t = await toastAfter(page, n, 15000);
      ok(`Disks... removes it (${t})`, /^OK Disk removed and its file deleted/.test(t) && !(await vmKv(page, 'vm show uivm')).disk2, t);
      await page.click('.overlay .dialog .df button:has-text("Close")').catch(() => {});

      // More > Delete...
      await sleep(3500);
      await more('uivm', 'Delete...');
      n = await toastCount(page);
      await confirmIt('Delete');
      t = await toastAfter(page, n, 30000);
      ok(`Delete... deletes uivm (${t})`, /^OK Deleted 'uivm'/.test(t) && /no virtual machine/.test(await page.evaluate(async () => (await api('shell', { line: 'vm show uivm', cwd: '/' })).out)), t);
      await sleep(3500);
      ok('... and VM Station no longer lists it', !(await page.isVisible(row('uivm'))));
      await snap(page, 'vm-station-after');
    }
    await page.click('.win[aria-label="Package Center"] .pkg:has-text("Container Manager") button:has-text("Open")').catch(async () => {
      await page.dblclick('.desk-icon:has-text("Package Center")');
      await page.click('.win[aria-label="Package Center"] .pkg:has-text("Container Manager") button:has-text("Open")');
    });
    await page.waitForSelector(`${CM} h2:has-text("Container Manager")`, { timeout: 30000 });
    if (CTNAME) {
      const crow = `${CM} table.grid tr:has-text("${CTNAME}")`;
      await page.waitForSelector(crow, { timeout: 120000 }).catch(() => {});
      ok('Container Manager shows Docker running', await page.isVisible(`${CM} >> text=/Docker \\d/`));
      ok(`Container Manager lists the container ${CTNAME}, running`, await page.isVisible(`${crow} >> text=/Up /`));
      await snap(page, 'container-manager-running');
      await page.click(`${CM} .tabs button:has-text("Images")`);
      await sleep(1500);
      ok('the Images tab lists nginx:alpine', await page.isVisible(`${CM} table.grid >> text=nginx:alpine`));
      await snap(page, 'container-manager-images');
      // Shut down here, start again from VM Station: Container Manager must see Docker come back
      await page.click(`${CM} button:has-text("Shut down")`);
      await confirmIt('Shut down');
      const down = await waitFor(async () => page.isVisible(`${CM} .pill:text-is("Stopped")`), 180000, 2000);
      ok('Shut down: the containers VM stops', !!down);
      await page.evaluate(() => openApp('vmstation'));
      await sleep(3500);
      let n = await toastCount(page);
      await page.click(`${row('containers')} button:has-text("Start")`);
      const t = await toastAfter(page, n, 30000);
      ok(`started again from VM Station (${t})`, /^OK Starting 'containers'/.test(t), t);
      await page.evaluate(() => openApp('containers'));
      const t1 = Date.now();
      const back = await waitFor(async () => page.isVisible(`${CM} >> text=/Docker \\d/`), 900000, 3000);
      ok(`Container Manager sees Docker again after it (${Math.round((Date.now() - t1) / 1000)} s; it was stuck at "Starting Docker..." before)`, !!back);
      await page.click(`${CM} .tabs button:has-text("Containers")`).catch(() => {});
      ok(`... and lists ${CTNAME} running again`, !!(await waitFor(async () => page.isVisible(`${crow} >> text=/Up /`), 120000, 3000)));
      await snap(page, 'container-manager-again');
    } else {
      await sleep(4000);
      ok('Container Manager offers Install (not installed yet)', await page.isVisible(`${CM} button:has-text("Install")`));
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
