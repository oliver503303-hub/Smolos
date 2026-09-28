// SmolOS Server — the web desktop: talking to the server, the setup
// wizard, sign-in, the desktop (top bar, main menu, windows, widgets).
// The apps themselves are in apps.js. Plain JavaScript, no libraries.
'use strict';

const S = { state: null, csrf: '', user: '', info: null, timers: [] };

// ------------------------------------------------------------ small helpers
const $ = (sel, root) => (root || document).querySelector(sel);
const $$ = (sel, root) => Array.from((root || document).querySelectorAll(sel));
function esc(s) {
  return String(s == null ? '' : s).replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c]);
}
// h('div.cls#id', {attr: v, onclick: fn}, child, 'text', ...)
function h(spec, attrs, ...kids) {
  const m = /^([a-z0-9]+)?((?:[.#][\w-]+)*)$/i.exec(spec) || [];
  const el = document.createElement(m[1] || 'div');
  (m[2] || '').replace(/([.#])([\w-]+)/g, (_, k, v) => { if (k === '.') el.classList.add(v); else el.id = v; });
  if (attrs && (typeof attrs !== 'object' || attrs instanceof Node || Array.isArray(attrs))) { kids.unshift(attrs); attrs = null; }
  for (const k in attrs || {}) {
    const v = attrs[k];
    if (v == null || v === false) continue;
    if (k.startsWith('on')) el.addEventListener(k.slice(2), v);
    else if (k === 'value') el.value = v;
    else if (k === 'checked') el.checked = !!v;
    else el.setAttribute(k, v === true ? '' : v);
  }
  for (const k of kids.flat()) {
    if (k == null || k === false) continue;
    el.appendChild(k instanceof Node ? k : document.createTextNode(String(k)));
  }
  return el;
}
// the built-in icons only (icons.js): never text from the server
function svg(html) { const t = document.createElement('template'); t.innerHTML = html.trim(); return t.content.firstChild; }
function fmtBytes(n) {
  n = Number(n) || 0;
  const u = ['B', 'KB', 'MB', 'GB', 'TB'];
  let i = 0;
  while (n >= 1024 && i < u.length - 1) { n /= 1024; i++; }
  return (i === 0 ? n : n.toFixed(n < 10 ? 1 : 0)) + ' ' + u[i];
}
function fmtRate(n) { return fmtBytes(n) + '/s'; }
function fmtUptime(s) {
  s = Math.floor(s || 0);
  const d = Math.floor(s / 86400), hh = Math.floor(s / 3600) % 24, mm = Math.floor(s / 60) % 60;
  if (d) return `${d} day${d === 1 ? '' : 's'} ${hh} hour${hh === 1 ? '' : 's'}`;
  if (hh) return `${hh} hour${hh === 1 ? '' : 's'} ${mm} minute${mm === 1 ? '' : 's'}`;
  return `${mm} minute${mm === 1 ? '' : 's'}`;
}
function fmtDate(unix) {
  if (!unix) return '';
  const d = new Date(unix * 1000);         // the server's clock is local time: show it as it is
  const p = n => String(n).padStart(2, '0');
  return `${d.getUTCFullYear()}-${p(d.getUTCMonth() + 1)}-${p(d.getUTCDate())} ${p(d.getUTCHours())}:${p(d.getUTCMinutes())}`;
}
function every(ms, fn) { const t = setInterval(fn, ms); S.timers.push(t); return t; }
function stopTimers() { S.timers.forEach(clearInterval); S.timers = []; }

// ------------------------------------------------------------ talking to the server
class ApiError extends Error { constructor(msg, status) { super(msg); this.status = status; } }
async function api(path, fields, opts) {
  const o = Object.assign({ method: fields ? 'POST' : 'GET', credentials: 'same-origin', headers: {} }, opts || {});
  if (fields) {
    o.body = fields instanceof URLSearchParams ? fields : new URLSearchParams(fields);
    o.headers['Content-Type'] = 'application/x-www-form-urlencoded';
  }
  if (S.csrf) o.headers['X-CSRF-Token'] = S.csrf;
  let r;
  try { r = await fetch('/webapi/' + path, o); }
  catch (e) { throw new ApiError('The server does not answer. Check that it is running and on the network.', 0); }
  let j = null;
  try { j = await r.json(); } catch (e) { /* not JSON */ }
  if (r.status === 401 && S.user && path !== 'login') { sessionEnded(); throw new ApiError((j && j.error) || 'Please sign in again.', 401); }
  if (!r.ok) throw new ApiError((j && j.error) || `The server answered ${r.status}.`, r.status);
  return j || {};
}

// ------------------------------------------------------------ toasts, dialogs, menus
function toast(msg, bad) {
  let box = $('.toasts');
  if (!box) { box = h('div.toasts'); document.body.appendChild(box); }
  const t = h('div.toast' + (bad ? '.bad' : ''), { role: 'status' }, msg);
  box.appendChild(t);
  setTimeout(() => t.remove(), bad ? 6000 : 3500);
}
function dialog(title, body, buttons) {
  return new Promise(resolve => {
    const ov = h('div.overlay');
    const close = v => { ov.remove(); document.removeEventListener('keydown', key); resolve(v); };
    const foot = h('div.df');
    (buttons || [{ label: 'OK', value: true, primary: true }]).forEach(b => {
      foot.appendChild(h('button.btn' + (b.primary ? '.primary' : '') + (b.danger ? '.danger' : ''), { type: 'button', onclick: () => close(b.value) }, b.label));
    });
    const d = h('div.dialog', { role: 'dialog', 'aria-modal': 'true' }, h('div.dh', title), h('div.db', body), foot);
    ov.appendChild(d);
    ov.addEventListener('mousedown', e => { if (e.target === ov) close(null); });
    const key = e => { if (e.key === 'Escape') close(null); };
    document.addEventListener('keydown', key);
    document.body.appendChild(ov);
    const first = $('.btn.primary', d) || $('.btn', d);
    if (first) first.focus();
  });
}
const confirmBox = (title, text, label, danger) => dialog(title, text, [{ label: 'Cancel', value: false }, { label: label || 'OK', value: true, primary: !danger, danger }]);
// a small form in a dialog; fields [{name, label, type, value, hint}] -> values or null
function formDialog(title, fields, okLabel, intro) {
  return new Promise(resolve => {
    const ov = h('div.overlay');
    const inputs = {};
    const body = h('div.db');
    if (intro) body.appendChild(h('p', { style: 'margin:0 0 14px' }, intro));
    fields.forEach(f => {
      let inp;
      if (f.type === 'select') inp = h('select.input', { name: f.name }, (f.options || []).map(o => h('option', { value: o[0], selected: String(o[0]) === String(f.value) }, o[1])));
      else if (f.type === 'checkbox') {
        inp = h('input', { type: 'checkbox', name: f.name, checked: !!f.value });
        inputs[f.name] = inp;
        body.appendChild(h('label.check', inp, f.label));
        return;
      } else inp = h('input.input', { name: f.name, type: f.type || 'text', value: f.value || '', autocomplete: f.autocomplete || 'off', spellcheck: 'false' });
      inputs[f.name] = inp;
      body.appendChild(h('div.field', h('label', f.label), inp, f.hint ? h('div.hint', f.hint) : null));
    });
    const err = h('div.error');
    body.appendChild(err);
    const close = v => { ov.remove(); resolve(v); };
    const ok = () => {
      const v = {};
      for (const k in inputs) v[k] = inputs[k].type === 'checkbox' ? (inputs[k].checked ? '1' : '0') : inputs[k].value;
      close(v);
    };
    const d = h('div.dialog', { role: 'dialog', 'aria-modal': 'true' }, h('div.dh', title), body,
      h('div.df', h('button.btn', { type: 'button', onclick: () => close(null) }, 'Cancel'),
        h('button.btn.primary', { type: 'button', onclick: ok }, okLabel || 'OK')));
    d.addEventListener('keydown', e => { if (e.key === 'Enter' && e.target.tagName === 'INPUT') ok(); if (e.key === 'Escape') close(null); });
    ov.appendChild(d);
    document.body.appendChild(ov);
    const f = $('input.input, select.input', d);
    if (f) f.focus();
  });
}
function popupMenu(x, y, items) {
  closeMenus();
  const m = h('div.menu.popup', { role: 'menu' });
  items.forEach(it => {
    if (!it) { m.appendChild(h('div.sep')); return; }
    if (it.head) { m.appendChild(h('div.mh', h('b', it.head), it.sub ? h('span', it.sub) : null)); return; }
    const b = h('button', { type: 'button', role: 'menuitem', disabled: it.disabled, onclick: () => { closeMenus(); it.run(); } },
      it.icon ? svg(line(it.icon)) : null, it.label);
    m.appendChild(b);
  });
  document.body.appendChild(m);
  const r = m.getBoundingClientRect();
  m.style.left = Math.max(4, Math.min(x, innerWidth - r.width - 4)) + 'px';
  m.style.top = Math.max(4, Math.min(y, innerHeight - r.height - 4)) + 'px';
  setTimeout(() => document.addEventListener('mousedown', menuAway), 0);
  return m;
}
function menuAway(e) { if (!e.target.closest('.popup')) closeMenus(); }
function closeMenus() { $$('.popup').forEach(m => m.remove()); document.removeEventListener('mousedown', menuAway); }

// ------------------------------------------------------------ start
async function boot() {
  try {
    S.state = await api('state');
  } catch (e) {
    render(h('div.center-screen', h('div.card', h('h1', 'Cannot reach the server'), h('p.sub', e.message),
      h('div.actions', h('button.btn.primary', { onclick: boot }, 'Try again')))));
    return;
  }
  document.title = S.state.name + ' - SmolOS Server';
  if (S.state.damaged) {
    render(h('div.center-screen', h('div.card', h('h1', 'The account list is damaged'),
      h('p.sub', 'C:\\system\\users.cfg could not be read, so nobody can sign in. See the serial console of the server.'))));
  } else if (!S.state.setup) showWizard();
  else if (S.state.user) { S.csrf = S.state.csrf; S.user = S.state.user; showDesktop(); }
  else showLogin();
}
function render(node) { const root = $('#root'); root.innerHTML = ''; root.appendChild(node); }

// ------------------------------------------------------------ the setup wizard
function strength(pw) {
  let s = 0;
  if (pw.length >= 8) s++;
  if (pw.length >= 12) s++;
  if (/[a-z]/.test(pw) && /[A-Z]/.test(pw)) s++;
  if (/\d/.test(pw)) s++;
  if (/[^A-Za-z0-9]/.test(pw)) s++;
  return Math.min(4, s);
}
function strengthBar(input) {
  const bar = h('i');
  const label = h('div.hint', '');
  const wrap = h('div', h('div.strength', bar), label);
  const upd = () => {
    const s = strength(input.value);
    const w = [0, 25, 50, 75, 100][s], col = ['#d93b3b', '#d93b3b', '#f08c1a', '#1aa260', '#128a50'][s];
    bar.style.width = (input.value ? Math.max(8, w) : 0) + '%';
    bar.style.background = col;
    label.textContent = input.value ? ['Weak', 'Weak', 'Fair', 'Good', 'Strong'][s] + ' password' : 'Use 8 or more characters: upper and lower case letters, digits and symbols.';
  };
  input.addEventListener('input', upd);
  upd();
  return wrap;
}

// v5.5: no disk (v5.7: IDE and SATA work, on the pc and the q35 machine): C: is in memory
function noDiskNotice() {
  return h('div.notice.bad', { role: 'alert' }, h('b', 'No disk found'),
    'This server runs from memory: everything set up here is lost when it restarts. ' +
    'Shut it down, attach the virtual disk as IDE or SATA (not SCSI or VirtIO Block), and start it again.');
}

function showWizard() {
  const data = { name: (S.state.name && S.state.name !== 'SmolOS') ? S.state.name : 'SmolServer', user: '', password: '', confirm: '',
    ssh: false, smb: false, web: false, ntp: true };
  let step = 0;
  const card = h('div.card.wizard');
  render(h('div.center-screen', card));

  const steps = n => h('div.steps', [0, 1, 2, 3].map(i => h('i' + (i < n ? '.on' : ''))));
  function page(title, sub, body, foot, n) {
    card.innerHTML = '';
    card.appendChild(h('div.wz-head', steps(n), h('h2', title), sub ? h('p.sub', sub) : null));
    card.appendChild(h('div.wz-body', body));
    card.appendChild(h('div.wz-foot', foot));
    const f = $('input', card);
    if (f) f.focus();
  }
  function welcome() {
    card.innerHTML = '';
    card.appendChild(h('div.wz-body.wz-welcome',
      h('div.wz-hero', svg(icon('logo', 'logo')), h('h1', 'Welcome to SmolOS Server'),
        h('p.sub', 'Let\'s set up your server. It only takes a minute: you create the administrator account, choose how updates are installed and which services start.'),
        S.state.ramdisk ? noDiskNotice() : null,
        h('button.btn.primary.big', { type: 'button', onclick: () => { step = 1; show(); } }, S.state.ramdisk ? 'Set up anyway' : 'Set up'),
        h('p.hint', { style: 'margin-top:18px' }, `Server address: ${location.host}  ·  SmolOS ${S.state.version}`))));
  }
  function account() {
    const f = {};
    const field = (k, label, type, hint, extra) => {
      f[k] = h('input.input', Object.assign({ type: type || 'text', value: data[k], autocomplete: 'off', spellcheck: 'false', name: k }, extra || {}));
      f[k].addEventListener('input', () => { data[k] = f[k].value; err.textContent = ''; });
      return h('div.field', h('label', { for: 'wz-' + k }, label), Object.assign(f[k], { id: 'wz-' + k }), hint ? h('div.hint', hint) : null);
    };
    const err = h('div.error', { role: 'alert' });
    const body = h('div',
      field('name', 'Server name', 'text', 'Shown in the browser and on the network: 1 to 15 letters, digits or "-".', { maxlength: 15 }),
      field('user', 'Administrator account', 'text', 'Your user name: 1 to 20 letters, digits, ".", "_" or "-".', { maxlength: 20, autocomplete: 'username' }),
      h('div.row',
        field('password', 'Password', 'password', null, { maxlength: 100, autocomplete: 'new-password' }),
        field('confirm', 'Confirm password', 'password', null, { maxlength: 100, autocomplete: 'new-password' })),
      null, err);
    body.insertBefore(strengthBar(f.password), err);
    const next = () => {
      if (!/^[A-Za-z0-9](?:[A-Za-z0-9-]{0,13}[A-Za-z0-9])?$/.test(data.name)) { err.textContent = 'The server name must be 1 to 15 letters, digits or "-" (not first or last).'; f.name.focus(); return; }
      if (!/^[A-Za-z0-9_][A-Za-z0-9._-]{0,19}$/.test(data.user)) { err.textContent = 'The user name must be 1 to 20 letters, digits, ".", "_" or "-".'; f.user.focus(); return; }
      if (data.password.length < 8) { err.textContent = 'The password must have at least 8 characters.'; f.password.focus(); return; }
      if (data.password !== data.confirm) { err.textContent = 'The passwords do not match.'; f.confirm.focus(); return; }
      step = 2; show();
    };
    body.addEventListener('keydown', e => { if (e.key === 'Enter') next(); });
    page('Create your administrator account', 'This account manages the server. Keep the password safe: there is no way to recover it.', body,
      [h('button.btn', { type: 'button', onclick: () => { step = 0; show(); } }, 'Back'), h('button.btn.primary', { type: 'button', onclick: next }, 'Next')], 1);
  }
  function updates() {
    const body = h('div',
      h('label.radio-card.on', h('input', { type: 'radio', name: 'upd', checked: true }),
        h('div', h('b', 'Notify me and let me install updates myself'),
          h('span', 'SmolOS Server updates come as a file (smolos-update-*.sup). Upload it in Control Panel > Update & Restore; the server checks it and restarts.'))),
      h('label.radio-card.off', h('input', { type: 'radio', name: 'upd', disabled: true }),
        h('div', h('b', 'Install updates automatically'), h('span', 'Not available: the server never downloads software by itself.'))));
    page('Choose how to update SmolOS Server', 'You can change this later in Control Panel > Update & Restore.', body,
      [h('button.btn', { type: 'button', onclick: () => { step = 1; show(); } }, 'Back'), h('button.btn.primary', { type: 'button', onclick: () => { step = 3; show(); } }, 'Next')], 2);
  }
  function packages() {
    const opt = (k, ic, title, text) => {
      const cb = h('input', { type: 'checkbox', checked: data[k], onchange: e => { data[k] = e.target.checked; } });
      return h('label.pkg-choice', svg(icon(ic, 'icon')), h('div.txt', h('b', title), h('span', text)), h('span.switch', cb, h('span')));
    };
    const err = h('div.error', { role: 'alert' });
    const body = h('div',
      opt('ntp', 'time', 'Time sync (NTP)', 'Keeps the clock right using pool.ntp.org.'),
      opt('ssh', 'ssh', 'Terminal & SSH', 'Log on with SSH, copy files with sftp and scp (port 22).'),
      opt('smb', 'smb', 'File Services (SMB)', 'Share the disk with Windows, macOS and Linux computers (port 445).'),
      opt('web', 'web', 'Web Station', 'Host a web site from C:\\www (port 80).'),
      h('p.hint', 'Everything else stays off until you switch it on in Package Center. Nothing answers the network unless you choose it.'),
      err);
    const create = async btn => {
      btn.disabled = true;
      btn.textContent = 'Setting up...';
      try {
        const r = await api('setup', { name: data.name, user: data.user, password: data.password, confirm: data.confirm,
          ssh: data.ssh ? 1 : 0, smb: data.smb ? 1 : 0, web: data.web ? 1 : 0, ntp: data.ntp ? 1 : 0 });
        data.password = data.confirm = '';
        ready(r);
      } catch (e) {
        err.textContent = e.message;
        btn.disabled = false;
        btn.textContent = 'Create';
        if (e.status === 409) setTimeout(boot, 1500);
      }
    };
    const go = h('button.btn.primary', { type: 'button' }, 'Create');
    go.addEventListener('click', () => create(go));
    page('Recommended packages', 'Choose the services this server starts with.', body,
      [h('button.btn', { type: 'button', onclick: () => { step = 2; show(); } }, 'Back'), go], 3);
  }
  function ready(r) {
    const host = location.hostname;
    const url = `https://${host}:${r.https_port}/`;
    const local = `https://${String(r.name || data.name).toLowerCase().replace(/[^a-z0-9-]/g, '-')}.local:${r.https_port}/`;
    card.innerHTML = '';
    card.appendChild(h('div.wz-head', steps(4)));
    card.appendChild(h('div.wz-body',
      h('div.wz-hero', h('div.done-mark', svg(line('check'))), h('h1', 'Your server is ready'),
        h('p.sub', 'From now on it is managed securely over HTTPS. Your browser warns once about the server\'s own certificate: its fingerprint is shown on the next page after you sign in (Control Panel > Security).'),
        h('p', h('a', { href: url }, url), h('br'), h('span.hint', 'or ' + local)))));
    // disabled until the server says HTTPS answers (below)
    const go = h('a.btn.primary.disabled', { href: url }, 'Go');
    const wait = h('span.hint', h('span.spin'), ' Preparing the secure connection...');
    card.appendChild(h('div.wz-foot', wait, go));
    // HTTPS needs the server's new certificate: wait for it
    const check = async () => {
      try {
        const st = await api('state');
        if (st.https_ready) { wait.textContent = ''; go.classList.remove('disabled'); return; }
      } catch (e) { /* try again */ }
      go.classList.add('disabled');
      wait.innerHTML = '';
      wait.append(h('span.spin'), ' Preparing the secure connection...');
      setTimeout(check, 1500);
    };
    check();
  }
  function show() { [welcome, account, updates, packages][step](); }
  show();
}

// ------------------------------------------------------------ sign-in
function showLogin(msg) {
  stopTimers();
  S.user = ''; S.csrf = '';
  let user = localStorage.getItem('smolos.lastuser') || '';
  const card = h('div.card.login');
  render(h('div.center-screen', card));
  const brand = () => h('div.login-brand', svg(icon('logo', 'logo')), h('div', h('div.name', S.state.name), h('div.ver', 'SmolOS Server ' + S.state.version)));
  function stepUser(err) {
    card.innerHTML = '';
    const inp = h('input.input.big', { type: 'text', value: user, placeholder: 'Account', autocomplete: 'username', spellcheck: 'false', 'aria-label': 'Account' });
    const e = h('div.error', { role: 'alert' }, err || msg || '');
    const next = () => { user = inp.value.trim(); if (!user) { e.textContent = 'Type your account name.'; return; } stepPw(); };
    inp.addEventListener('keydown', ev => { if (ev.key === 'Enter') next(); });
    card.append(brand(), h('h2', 'Sign in'), h('div.login-row', inp, h('button.round', { type: 'button', 'aria-label': 'Next', onclick: next }, svg(arrowIcon()))), e);
    if (!S.state.secure) card.append(h('p.hint.warn', 'This connection is not encrypted. ', h('a', { href: `https://${location.hostname}:${S.state.https_port}/` }, 'Use HTTPS')));
    inp.focus();
    msg = '';
  }
  function stepPw(err) {
    card.innerHTML = '';
    const inp = h('input.input.big', { type: 'password', placeholder: 'Password', autocomplete: 'current-password', 'aria-label': 'Password' });
    const e = h('div.error', { role: 'alert' }, err || '');
    const btn = h('button.round', { type: 'button', 'aria-label': 'Sign in' }, svg(arrowIcon()));
    const go = async () => {
      if (!inp.value) { e.textContent = 'Type your password.'; return; }
      btn.disabled = true; inp.disabled = true;
      btn.innerHTML = '<span class="spin white"></span>';
      try {
        const r = await api('login', { user, password: inp.value });
        S.csrf = r.csrf; S.user = r.user;
        try { localStorage.setItem('smolos.lastuser', r.user); } catch (x) { /* private mode */ }
        showDesktop();
      } catch (x) {
        inp.disabled = false; btn.disabled = false;
        btn.innerHTML = ''; btn.appendChild(svg(arrowIcon()));
        inp.value = '';
        e.textContent = x.message;
        inp.focus();
      }
    };
    btn.addEventListener('click', go);
    inp.addEventListener('keydown', ev => { if (ev.key === 'Enter') go(); });
    card.append(brand(),
      h('div.login-user', h('span.avatar', user.slice(0, 1).toUpperCase()), h('b', user),
        h('button.link', { type: 'button', onclick: () => stepUser() }, 'Change')),
      h('div.login-row', inp, btn), e);
    inp.focus();
  }
  if (user && !msg) stepPw(); else stepUser();
}
function arrowIcon() { return '<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M5 12h13M13 6l6 6-6 6" fill="none" stroke="currentColor" stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round"/></svg>'; }
function sessionEnded() {
  if (!S.user) return;
  S.user = ''; S.csrf = '';
  stopTimers();
  $$('.overlay,.popup,.mainmenu,.notes').forEach(x => x.remove());
  showLogin('Your sign-in has ended. Please sign in again.');
}
async function signOut() {
  try { await api('logout', {}); } catch (e) { /* ended anyway */ }
  S.user = ''; S.csrf = '';
  location.reload();
}

// ------------------------------------------------------------ the desktop
const APPS = {};                  // filled by apps.js: id -> {title, icon, open(win), w, h, single}
const WM = { wins: [], z: 10, seq: 0 };

function showDesktop() {
  stopTimers();
  const bar = h('div.topbar', { role: 'banner' });
  const mm = h('button.tb-btn', { type: 'button', title: 'Main Menu', 'aria-label': 'Main Menu', onclick: toggleMainMenu }, svg(line('grid')));
  const tasks = h('div.tb-tasks', { role: 'toolbar', 'aria-label': 'Open windows' });
  const bell = h('button.tb-btn.badge', { type: 'button', title: 'Notifications', 'aria-label': 'Notifications', onclick: toggleNotes }, svg(line('bell')));
  const userBtn = h('button.tb-btn.tb-user', { type: 'button', title: 'Options', onclick: e => userMenu(e) }, svg(line('user')), h('span', S.user));
  const wBtn = h('button.tb-btn', { type: 'button', title: 'Widgets', 'aria-label': 'Widgets', onclick: () => { $('.widgets').classList.toggle('hidden'); } }, svg(line('widgets')));
  const clock = h('div.tb-clock');
  bar.append(mm, tasks, h('div.tb-right', bell, userBtn, wBtn, clock));
  const icons = h('div.desk-icons', { role: 'list' });
  ['packages', 'controlpanel', 'files', 'terminal', 'resmon', 'logs', 'storage', 'help'].forEach(id => {
    const a = APPS[id];
    if (!a) return;
    icons.appendChild(h('button.desk-icon', { type: 'button', role: 'listitem', ondblclick: () => openApp(id), onkeydown: e => { if (e.key === 'Enter') openApp(id); } },
      svg(icon(a.icon, 'icon')), h('span', a.title)));
  });
  const desk = h('div.desk', icons, h('div.wins'), widgets());
  const root = h('div.desktop', bar, desk);
  render(root);
  WM.wins = []; WM.bar = tasks;
  const tick = () => {
    const d = new Date();
    clock.textContent = d.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });
    clock.title = d.toLocaleDateString([], { weekday: 'long', year: 'numeric', month: 'long', day: 'numeric' });
  };
  tick();
  every(10000, tick);
  refreshInfo();
  every(5000, refreshInfo);
  notesPoll();
  every(15000, notesPoll);
  document.addEventListener('keydown', deskKeys);
  // a hint of what is new, once
  if (!sessionStorage.getItem('smolos.welcomed')) {
    sessionStorage.setItem('smolos.welcomed', '1');
    toast(`Welcome, ${S.user}. Double-click an icon, or open the Main Menu at the top left.`);
  }
}
function deskKeys(e) {
  if (!S.user) return;
  if (e.key === 'Escape') { closeMenus(); $$('.mainmenu,.notes').forEach(x => x.remove()); }
}

// ------------------------------------------------------------ widgets
function widgets() {
  const w = h('div.widgets', { 'aria-label': 'Widgets' },
    h('div.widget#w-health', h('h4', svg(line('check')), 'System Health'), h('div.body', h('div.spin'))),
    h('div.widget#w-res', h('h4', svg(line('grid')), 'Resource Monitor'), h('div.body')),
    h('div.widget#w-storage', h('h4', svg(line('widgets')), 'Storage'), h('div.body')));
  return w;
}
function meter(label, pct, text) {
  const cls = pct >= 90 ? 'red' : pct >= 75 ? 'orange' : '';
  return h('div.meter', h('div.top', h('span', label), h('span', text)), h('div.track' + (cls ? '.' + cls : ''), h('i', { style: `width:${Math.max(0, Math.min(100, pct))}%` })));
}
async function refreshInfo() {
  let i;
  try { i = await api('info'); } catch (e) { return; }
  S.info = i;
  const hb = $('#w-health .body'), rb = $('#w-res .body'), sb = $('#w-storage .body');
  if (!hb) return;
  const svc = i.services || {}, net = i.net || {};
  const warn = [];
  if (i.ramdisk) warn.push('No disk: C: is in memory and lost at the next restart');
  if (!net.ip) warn.push('No network address');
  if (i.vol_total && i.vol_free / i.vol_total < 0.1) warn.push('The disk is almost full');
  if (net.source === 'fallback') warn.push('No DHCP server: using the fallback address');
  hb.innerHTML = '';
  hb.append(h('div.health', h('div.dot' + (warn.length ? '.warn' : ''), svg(line(warn.length ? 'warn' : 'check'))),
    h('div', h('b', warn.length ? 'Needs attention' : 'Healthy'), h('div.hint', warn.length ? warn[0] : 'Your server works well.'))),
    h('div.kv', h('span', 'Server name'), h('span', i.name), h('span', 'Address'), h('span', net.ip || '-'),
      h('span', 'Uptime'), h('span', fmtUptime(i.uptime)), h('span', 'Time'), h('span', i.time)));
  rb.innerHTML = '';
  const mp = i.mem_total ? Math.round(i.mem_used * 100 / i.mem_total) : 0;
  rb.append(meter('CPU', i.cpu_use, i.cpu_use + ' %'), meter('Memory', mp, `${fmtBytes(i.mem_used)} of ${fmtBytes(i.mem_total)}`),
    h('div.kv', h('span', 'Connections'), h('span', String(i.tcp_conns)), h('span', 'Programs'), h('span', String(i.procs))));
  sb.innerHTML = '';
  const used = i.vol_total - i.vol_free, sp = i.vol_total ? Math.round(used * 100 / i.vol_total) : 0;
  sb.append(h('div.vol', svg(icon('storage', 'icon')), h('div', h('b', 'Volume C:'), h('div.hint' + (i.ramdisk ? '.warn' : ''), i.ramdisk ? 'In memory · lost at restart' : 'Healthy · ' + ((i.volc || {}).fs || 'FAT32')))),
    meter('Used', sp, `${fmtBytes(used)} of ${fmtBytes(i.vol_total)}`));
  // the Package Center / Control Panel pages that show live state
  WM.wins.forEach(w => { if (w.onInfo) try { w.onInfo(i); } catch (e) { /* a closed page */ } });
}

// ------------------------------------------------------------ notifications (from the log)
let notesSeen = 0, notes = [];
async function notesPoll() {
  let r;
  try { r = await api('log?src=webadmin&limit=60'); } catch (e) { return; }
  notes = (r.entries || []).filter(e => /signed in|failed|paused|set up|restart|shut|certificate|imported|renamed/i.test(e[3])).slice(-20).reverse();
  if (!notesSeen) notesSeen = notes.length ? notes[0][0] : 0;
  const fresh = notes.filter(n => n[0] > notesSeen).length;
  const b = $('.tb-btn.badge');
  if (b) { const old = $('b', b); if (old) old.remove(); if (fresh) b.appendChild(h('b', String(fresh))); }
}
function toggleNotes() {
  const open = $('.notes');
  closeMenus();
  $$('.mainmenu').forEach(x => x.remove());
  if (open) { open.remove(); return; }
  const n = h('div.notes', { role: 'dialog', 'aria-label': 'Notifications' }, h('div.notes-h', h('b', 'Notifications'),
    h('button.link', { type: 'button', onclick: () => { openApp('logs'); n.remove(); } }, 'Log Center')));
  if (!notes.length) n.appendChild(h('div.empty', 'Nothing new.'));
  notes.forEach(e => n.appendChild(h('div.n' + (e[0] > notesSeen ? '.new' : ''), h('b', e[3]), h('span', e[1]))));
  if (notes.length) notesSeen = notes[0][0];
  const b = $('.tb-btn.badge b');
  if (b) b.remove();
  document.body.appendChild(n);
}

// ------------------------------------------------------------ the user menu
function userMenu(e) {
  const r = e.currentTarget.getBoundingClientRect();
  popupMenu(r.right - 220, r.bottom + 6, [
    { head: S.user, sub: 'Administrator · ' + (S.state.name || '') },
    { icon: 'user', label: 'Personal (password)', run: () => changeMyPassword() },
    null,
    { icon: 'restart', label: 'Restart', run: () => power('restart') },
    { icon: 'power', label: 'Shut down', run: () => power('shutdown') },
    null,
    { icon: 'signout', label: 'Sign out', run: signOut },
  ]);
}
async function changeMyPassword() {
  const v = await formDialog('Change your password', [
    { name: 'old', label: 'Current password', type: 'password', autocomplete: 'current-password' },
    { name: 'password', label: 'New password', type: 'password', autocomplete: 'new-password', hint: 'At least 8 characters.' },
    { name: 'confirm', label: 'Confirm the new password', type: 'password', autocomplete: 'new-password' }], 'Change');
  if (!v) return;
  if (v.password !== v.confirm) { toast('The new passwords do not match.', true); return; }
  try { await api('users', { op: 'password', name: S.user, old: v.old, password: v.password }); toast('Your password was changed.'); }
  catch (e) { toast(e.message, true); }
}
async function power(op) {
  const restart = op === 'restart';
  const ok = await confirmBox(restart ? 'Restart the server?' : 'Shut down the server?',
    restart ? 'Everyone connected (file sharing, SSH, web sites) is disconnected while the server restarts. It takes about a minute.'
      : 'The server stops all services and turns off. You need to start it again from the hypervisor (Proxmox, QEMU).', restart ? 'Restart' : 'Shut down', true);
  if (!ok) return;
  try { await api('power', { op }); } catch (e) { toast(e.message, true); return; }
  if (restart) { waitForRestart('Restarting ' + S.state.name + '...'); return; }
  stopTimers();
  render(h('div.shutdown-screen', h('div.spin.white.big'), h('div', 'Shutting down ' + S.state.name + '...'),
    h('div.hint', { style: 'color:#cfe0f5' }, 'You can close this page.')));
}
// the server is restarting: say so, and reload the page once it answers again
async function waitForRestart(msg) {
  stopTimers();
  render(h('div.shutdown-screen', h('div.spin.white.big'), h('div', msg),
    h('div.hint', { style: 'color:#cfe0f5' }, 'This page reloads when the server is back.')));
  await new Promise(r => setTimeout(r, 15000));
  for (let i = 0; i < 120; i++) {
    try { const r = await fetch('/webapi/state', { cache: 'no-store' }); if (r.ok) { location.reload(); return; } } catch (e) { /* not yet */ }
    await new Promise(r => setTimeout(r, 3000));
  }
}

// ------------------------------------------------------------ the main menu
function toggleMainMenu() {
  const open = $('.mainmenu');
  $$('.notes').forEach(x => x.remove());
  closeMenus();
  if (open) { open.remove(); return; }
  const grid = h('div.mm-grid', { role: 'menu' });
  const search = h('input', { type: 'search', placeholder: 'Search', 'aria-label': 'Search apps' });
  const fill = () => {
    grid.innerHTML = '';
    const q = search.value.trim().toLowerCase();
    Object.keys(APPS).filter(id => !APPS[id].hidden && (!q || APPS[id].title.toLowerCase().includes(q) || (APPS[id].keywords || '').includes(q))).forEach(id => {
      grid.appendChild(h('button.mm-item', { type: 'button', role: 'menuitem', onclick: () => { m.remove(); openApp(id); } }, svg(icon(APPS[id].icon, 'icon')), APPS[id].title));
    });
    if (!grid.children.length) grid.appendChild(h('div.empty', { style: 'color:#cfe0f5' }, 'No app matches.'));
  };
  search.addEventListener('input', fill);
  search.addEventListener('keydown', e => { if (e.key === 'Enter') { const b = $('.mm-item', grid); if (b) b.click(); } });
  const m = h('div.mainmenu', h('div.search', search), grid);
  fill();
  document.body.appendChild(m);
  search.focus();
  setTimeout(() => document.addEventListener('mousedown', function away(e) {
    if (!e.target.closest('.mainmenu') && !e.target.closest('.tb-btn')) { m.remove(); document.removeEventListener('mousedown', away); }
  }), 0);
}

// ------------------------------------------------------------ windows
function openApp(id, arg) {
  const a = APPS[id];
  if (!a) return null;
  $$('.mainmenu,.notes').forEach(x => x.remove());
  if (a.single !== false) {
    const w = WM.wins.find(x => x.app === id);
    if (w) { if (w.min) restoreWin(w); focusWin(w); if (w.onArg && arg != null) w.onArg(arg); return w; }
  }
  const area = $('.desk .wins');
  const W = Math.min(a.w || 900, innerWidth - 40), H = Math.min(a.h || 600, innerHeight - 90);
  const n = WM.wins.length;
  const x = Math.max(10, (innerWidth - W) / 2 - 160 + n * 28), y = Math.max(10, (innerHeight - 44 - H) / 2 - 20 + n * 24);
  const w = { id: ++WM.seq, app: id, title: a.title, min: false, max: false };
  const titleText = h('div.t', a.title);
  const ctl = h('div.win-ctl',
    a.help ? h('button', { type: 'button', title: 'Help', 'aria-label': 'Help', onclick: () => openApp('help', id) }, svg(line('help'))) : null,
    h('button', { type: 'button', title: 'Minimize', 'aria-label': 'Minimize', onclick: () => minimizeWin(w) }, svg(line('min'))),
    h('button.maxbtn', { type: 'button', title: 'Maximize', 'aria-label': 'Maximize', onclick: () => toggleMax(w) }, svg(line('max'))),
    h('button.close', { type: 'button', title: 'Close', 'aria-label': 'Close', onclick: () => closeWin(w) }, svg(line('close'))));
  const title = h('div.win-title', svg(icon(a.icon, 'icon')), titleText, ctl);
  const body = h('div.win-body');
  const grip = h('div.win-resize', { 'aria-hidden': 'true' });
  const el = h('div.win', { role: 'dialog', 'aria-label': a.title, style: `left:${x}px;top:${y}px;width:${W}px;height:${H}px` }, title, body, grip);
  w.el = el; w.body = body; w.titleEl = titleText;
  w.setTitle = t => { titleText.textContent = t; w.task.querySelector('.t').textContent = t; };
  el.addEventListener('mousedown', () => focusWin(w), true);
  dragWin(w, title);
  resizeWin(w, grip);
  title.addEventListener('dblclick', e => { if (!e.target.closest('.win-ctl')) toggleMax(w); });
  area.appendChild(el);
  w.task = h('button.tb-btn.tb-task', { type: 'button', title: a.title, onclick: () => { if (w.min) { restoreWin(w); focusWin(w); } else if (w.el.classList.contains('inactive')) focusWin(w); else minimizeWin(w); } },
    svg(icon(a.icon, 'icon')), h('span.t', a.title));
  WM.bar.appendChild(w.task);
  WM.wins.push(w);
  focusWin(w);
  try { a.open(w, arg); } catch (e) { body.appendChild(h('div.main', h('div.error', 'This app could not start: ' + e.message))); }
  return w;
}
function focusWin(w) {
  WM.wins.forEach(x => { x.el.classList.toggle('inactive', x !== w); x.task.classList.toggle('active', x === w && !x.min); });
  w.el.style.zIndex = ++WM.z;
}
function minimizeWin(w) {
  w.min = true;
  w.el.style.display = 'none';
  w.task.classList.remove('active');
  const top = WM.wins.filter(x => !x.min).sort((a, b) => b.el.style.zIndex - a.el.style.zIndex)[0];
  if (top) focusWin(top);
}
function restoreWin(w) { w.min = false; w.el.style.display = ''; }
function toggleMax(w) {
  w.max = !w.max;
  if (w.max) { w.prev = w.el.getAttribute('style'); Object.assign(w.el.style, { left: '0px', top: '0px', width: '100%', height: '100%' }); }
  else if (w.prev) { const z = w.el.style.zIndex; w.el.setAttribute('style', w.prev); w.el.style.zIndex = z; }
  w.el.classList.toggle('max', w.max);
  const b = $('.maxbtn', w.el);
  b.innerHTML = ''; b.appendChild(svg(line(w.max ? 'restore' : 'max')));
  if (w.onResize) w.onResize();
}
function closeWin(w) {
  if (w.onClose) try { w.onClose(); } catch (e) { /* closing anyway */ }
  (w.timers || []).forEach(clearInterval);
  w.el.remove();
  w.task.remove();
  WM.wins = WM.wins.filter(x => x !== w);
  const top = WM.wins.filter(x => !x.min).sort((a, b) => b.el.style.zIndex - a.el.style.zIndex)[0];
  if (top) focusWin(top);
}
function winEvery(w, ms, fn) { w.timers = w.timers || []; const t = setInterval(() => { if (!w.min) fn(); }, ms); w.timers.push(t); return t; }
function dragWin(w, handle) {
  handle.addEventListener('mousedown', e => {
    if (e.button !== 0 || e.target.closest('.win-ctl') || w.max) return;
    e.preventDefault();
    const r = w.el.getBoundingClientRect(), area = w.el.parentNode.getBoundingClientRect();
    const dx = e.clientX - r.left, dy = e.clientY - r.top;
    const move = ev => {
      w.el.style.left = Math.max(-r.width + 80, Math.min(area.width - 80, ev.clientX - area.left - dx)) + 'px';
      w.el.style.top = Math.max(0, Math.min(area.height - 40, ev.clientY - area.top - dy)) + 'px';
    };
    const up = () => { document.removeEventListener('mousemove', move); document.removeEventListener('mouseup', up); };
    document.addEventListener('mousemove', move);
    document.addEventListener('mouseup', up);
  });
}
function resizeWin(w, grip) {
  grip.addEventListener('mousedown', e => {
    if (e.button !== 0 || w.max) return;
    e.preventDefault();
    const r = w.el.getBoundingClientRect();
    const move = ev => {
      w.el.style.width = Math.max(380, ev.clientX - r.left) + 'px';
      w.el.style.height = Math.max(240, ev.clientY - r.top) + 'px';
      if (w.onResize) w.onResize();
    };
    const up = () => { document.removeEventListener('mousemove', move); document.removeEventListener('mouseup', up); };
    document.addEventListener('mousemove', move);
    document.addEventListener('mouseup', up);
  });
}

window.addEventListener('DOMContentLoaded', boot);
