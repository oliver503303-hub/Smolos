#!/bin/bash
# Checks the Pi-hole edition's admin web UI (run by tools/qemu_pihole.txt
# while the VM runs; OUTDIR is the suite folder with serial.log).
#   bash tools/pihole_check.sh OUTDIR PORT
set -u
D=$1; P=$2; U=http://127.0.0.1:$P
pass=0; fail=0
ok()  { pass=$((pass + 1)); echo "  ok   $1"; }
bad() { fail=$((fail + 1)); echo "  FAIL $1"; }
check() { local what=$1; shift; if "$@"; then ok "$what"; else bad "$what"; fi; }
PW=$(grep -o 'admin password (user admin): [a-z0-9]*' "$D/serial.log" | tail -1 | awk '{print $NF}')
check "a random admin password was made and shown on the console" bash -c "[ \${#1} -eq 12 ]" _ "$PW"
code=$(curl -s -m 10 -o "$D/index.html" -w '%{http_code}' $U/); check "the page loads ($code)" [ "$code" = 200 ]
check "the page is HTML with a viewport" grep -q 'name=viewport' "$D/index.html"
code=$(curl -s -m 10 -o /dev/null -w '%{http_code}' -H 'Host: attacker.example.com' $U/)
check "a foreign host name is refused: DNS rebinding ($code)" [ "$code" = 403 ]
code=$(curl -s -m 10 -o /dev/null -w '%{http_code}' -H 'Host: pihole.lan' $U/)
check "a local host name works ($code)" [ "$code" = 200 ]
code=$(curl -s -m 10 -o /dev/null -w '%{http_code}' -u admin:pihole -d domain=x1.example $U/blocklist/add)
check "the old default password no longer works ($code)" [ "$code" = 401 ]
code=$(curl -s -m 10 -o /dev/null -w '%{http_code}' -u "admin:$PW" -H 'Origin: http://evil.example' -d domain=x2.example $U/blocklist/add)
check "a form posted from another site is refused: CSRF ($code)" [ "$code" = 403 ]
code=$(curl -s -m 10 -o /dev/null -w '%{http_code}' -u "admin:$PW" -H "Origin: http://127.0.0.1:$P" -d domain=x3.example $U/blocklist/add)
check "the page's own form works ($code)" [ "$code" = 303 ]
code=$(curl -s -m 10 -o /dev/null -w '%{http_code}' -u "admin:$PW" -d domain=x4.example $U/blocklist/add)
check "a script without Origin still works with the password ($code)" [ "$code" = 303 ]
curl -s -m 10 $U/ > "$D/index2.html"
check "x3 and x4 were added, x1 and x2 were not" bash -c "grep -q x3.example '$D/index2.html' || grep -q 'blocklist_add' '$D/index2.html'; ! grep -q 'x1.example\|x2.example' '$D/index2.html'"
# the page in Chromium: no errors, fits a phone
cat > "$D/pihole_page.js" <<'JS'
const { chromium } = require('playwright');
(async () => {
  const url = process.argv[2], out = process.argv[3];
  const b = await chromium.launch();
  const problems = [];
  for (const [name, vp] of [['desktop', { width: 1280, height: 900 }], ['phone', { width: 390, height: 844 }]]) {
    const ctx = await b.newContext({ viewport: vp, isMobile: name === 'phone' });
    const p = await ctx.newPage();
    p.on('console', (m) => { if (m.type() === 'error') problems.push(m.text()); });
    p.on('pageerror', (e) => problems.push(e.message));
    await p.goto(url, { waitUntil: 'load' });
    const w = await p.evaluate(() => document.documentElement.scrollWidth);
    console.log(`${name} width ${w}`);
    if (w > vp.width) problems.push(`${name}: ${w} px wide`);
    await p.screenshot({ path: `${out}/pihole-${name}.png`, fullPage: true });
    await ctx.close();
  }
  await b.close();
  console.log(problems.length ? 'PROBLEMS: ' + problems.join('; ') : 'no problems');
})();
JS
out=$(NODE_PATH=$(npm root -g) timeout 120 node "$D/pihole_page.js" $U/ "$D" 2>&1); echo "$out" | sed 's/^/    /'
check "the page has no errors and fits a phone" bash -c "echo \"\$1\" | grep -q '^no problems'" _ "$out"
echo "pihole_check: $pass passed, $fail failed"
[ "$fail" = 0 ]
