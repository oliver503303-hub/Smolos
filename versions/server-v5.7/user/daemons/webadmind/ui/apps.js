// SmolOS Server — the apps of the web desktop: Control Panel, File
// Station, Terminal, Resource Monitor, Log Center, Package Center,
// Storage Manager and Help.
'use strict';

// ------------------------------------------------------------ shared bits for pages
function section(title, ...kids) { return h('div.section', title ? h('h3', title) : null, ...kids); }
function setrow(label, sub, ctl) { return h('div.setrow', h('div.l', h('b', label), sub ? h('span', sub) : null), ctl); }
function sw(checked, onchange, label) {
  const i = h('input', { type: 'checkbox', checked, 'aria-label': label || '' });
  if (onchange) i.addEventListener('change', onchange);
  return h('label.switch', i, h('span'));
}
function swVal(el) { return $('input', el).checked ? 1 : 0; }
function input(value, attrs) { return h('input.input', Object.assign({ type: 'text', value: value == null ? '' : value, spellcheck: 'false', autocomplete: 'off' }, attrs || {})); }
function select(value, options, attrs) { return h('select.input', attrs || {}, options.map(o => h('option', { value: o[0], selected: String(o[0]) === String(value) }, o[1]))); }
function applyBar(onApply, onReset) {
  const b = h('button.btn.primary', { type: 'button' }, 'Apply');
  b.addEventListener('click', async () => {
    b.disabled = true;
    const old = b.textContent;
    b.textContent = 'Saving...';
    try { await onApply(); } finally { b.disabled = false; b.textContent = old; }
  });
  return h('div.bar-actions', onReset ? h('button.btn', { type: 'button', onclick: onReset }, 'Reset') : null, b);
}
async function saveSection(fields, okMsg) {
  try {
    const r = await api('settings', fields);
    toast(okMsg || r.message || 'Saved.');
    return true;
  } catch (e) { toast(e.message, true); return false; }
}
function pill(on, onText, offText) { return h('span.pill' + (on ? '.green' : ''), on ? (onText || 'Running') : (offText || 'Stopped')); }
function statusText(s) { return String(s || '').replace(/^on: /, ''); }
function kvTable(rows) {
  return h('table.kvt', h('tbody', rows.filter(Boolean).map(r => h('tr', h('th', r[0]), h('td', r[1] == null || r[1] === '' ? '-' : r[1])))));
}
function loading() { return h('div.empty', h('span.spin')); }

// ------------------------------------------------------------ Control Panel
const CP = [
  { cat: 'File Sharing', items: [['fileservices', 'smb', 'File Services'], ['users', 'users', 'User & Group']] },
  { cat: 'Connectivity', items: [['network', 'network', 'Network'], ['security', 'security', 'Security'], ['terminal', 'ssh', 'Terminal & SSH']] },
  { cat: 'System', items: [['info', 'info', 'Info Center'], ['portal', 'login', 'Login Portal'], ['regional', 'time', 'Regional Options'],
    ['power', 'power', 'Hardware & Power'], ['update', 'update', 'Update & Restore']] },
  { cat: 'Services', items: [['web', 'web', 'Web Station']] },
];
const CP_PAGES = {};

APPS.controlpanel = {
  title: 'Control Panel', icon: 'controlpanel', w: 980, h: 640, help: true, keywords: 'settings network users',
  open(w, page) {
    const side = h('div.side', { role: 'navigation' });
    const main = h('div.main');
    w.body.append(side, main);
    w.go = async id => {
      main.innerHTML = '';
      $$('button', side).forEach(b => b.classList.toggle('on', b.dataset.id === id));
      if (!id) { side.style.display = 'none'; home(); w.setTitle('Control Panel'); return; }
      side.style.display = '';
      const item = CP.flatMap(c => c.items).find(i => i[0] === id);
      w.setTitle('Control Panel - ' + item[2]);
      main.appendChild(loading());
      let st = null;
      try { st = id === 'users' || id === 'info' ? null : await api('settings'); }
      catch (e) { main.innerHTML = ''; main.appendChild(h('div.error', e.message)); return; }
      main.innerHTML = '';
      main.scrollTop = 0;
      try { await CP_PAGES[id](main, st, w); } catch (e) { main.appendChild(h('div.error', e.message)); }
    };
    side.appendChild(h('button.home', { type: 'button', onclick: () => w.go(null) }, svg(line('grid')), 'All settings'));
    CP.forEach(c => {
      side.appendChild(h('div.grp', c.cat));
      c.items.forEach(i => side.appendChild(h('button', { type: 'button', 'data-id': i[0], onclick: () => w.go(i[0]) }, svg(icon(i[1], 'icon')), i[2])));
    });
    function home() {
      main.appendChild(h('div.cp-home', CP.map(c => h('div.cp-cat', h('div', c.cat),
        h('div.cp-grid', c.items.map(i => h('button.cp-item', { type: 'button', onclick: () => w.go(i[0]) }, svg(icon(i[1], 'icon')), h('span', i[2]))))))));
    }
    w.onArg = id => w.go(id);
    w.go(page || null);
  },
};

CP_PAGES.fileservices = (m, st) => {
  const svc = st.services, smb = st.smb;
  const on = sw(svc.smb === '1', null, 'Enable SMB');
  const share = input(smb.share || 'C', { maxlength: 32 });
  const ro = sw(smb.read_only === '1', null, 'Read only');
  const sign = select(smb.signing || 'required', [['required', 'Required (recommended)'], ['enabled', 'Enabled (older clients)']]);
  m.append(h('h2', 'File Services'), h('p.desc', 'Share this server\'s disk with Windows, macOS and Linux computers over SMB. Each account signs in with its own sharing password (set it in User & Group) and sees what that account may see.'),
    section('SMB',
      setrow('Enable SMB service', statusText(svc.smb_status), on),
      setrow('Share name', `Windows: \\\\${(S.info && S.info.net && S.info.net.ip) || 'address'}\\${smb.share || 'C'}`, share),
      setrow('Read only', 'Other computers can read but not change files.', ro),
      setrow('SMB signing', 'Signed messages cannot be changed on the way.', sign),
      applyBar(async () => {
        const ok = await saveSection({ section: 'smb', share: share.value.trim(), read_only: swVal(ro), signing: sign.value });
        if (ok) await saveSection({ section: 'services', smb: swVal(on) });
        CP_reload();
      })));
};

CP_PAGES.users = async (m) => {
  m.append(h('h2', 'User & Group'), h('p.desc', 'Accounts of this server. Administrators manage everything and may sign in here; Standard users use their own folder (C:\\Users\\name) and the shared ones, over SSH, file sharing and on the desktop.'));
  const tbl = h('table.grid'), toolbar = h('div.toolbar.inline');
  const www = h('div');
  m.append(toolbar, h('div.tablebox', tbl), www);
  let sel = null, list = [];
  const load = async () => {
    const r = await api('users');
    list = r.users || [];
    tbl.innerHTML = '';
    tbl.appendChild(h('thead', h('tr', ['Name', 'Type', 'Password', 'Sharing password', ''].map(t => h('th', t)))));
    const tb = h('tbody');
    list.forEach(u => {
      const tr = h('tr' + (sel === u.name ? '.sel' : ''), { tabindex: 0, onclick: () => { sel = u.name; load2(); } },
        h('td', h('div.fs-name', svg(icon('users', 'icon')), h('b', u.name))),
        h('td', u.admin ? h('span.pill.blue', 'Administrator') : h('span.pill', 'Standard user')),
        h('td', u.password ? 'Set' : 'None'), h('td', u.sharing ? 'Set' : 'None'), h('td', u.me ? h('span.pill.green', 'You') : ''));
      tr.addEventListener('dblclick', () => { sel = u.name; edit(); });
      tb.appendChild(tr);
    });
    tbl.appendChild(tb);
    www.innerHTML = '';
    www.appendChild(section('Web site', setrow('Standard users may edit the web site', 'They may change the files in C:\\www (Web Station).',
      sw(r.www_editors, async e => { try { await api('users', { op: 'www', on: e.target.checked ? 1 : 0 }); toast('Saved.'); } catch (x) { toast(x.message, true); e.target.checked = !e.target.checked; } }))));
  };
  const load2 = () => $$('tbody tr', tbl).forEach((tr, i) => tr.classList.toggle('sel', list[i] && list[i].name === sel));
  const need = () => { if (!sel) { toast('Choose an account first.', true); return false; } return true; };
  const run = async (fields, msg) => { try { await api('users', fields); toast(msg); await load(); } catch (e) { toast(e.message, true); } };
  const create = async () => {
    const v = await formDialog('Create an account', [
      { name: 'name', label: 'Name', hint: '1 to 20 letters, digits, ".", "_" or "-".' },
      { name: 'password', label: 'Password', type: 'password', autocomplete: 'new-password', hint: 'At least 8 characters.' },
      { name: 'confirm', label: 'Confirm password', type: 'password', autocomplete: 'new-password' },
      { name: 'admin', label: 'Type', type: 'select', value: '0', options: [['0', 'Standard user'], ['1', 'Administrator']] }], 'Create');
    if (!v) return;
    if (v.password !== v.confirm) { toast('The passwords do not match.', true); return; }
    sel = v.name;
    run({ op: 'add', name: v.name, password: v.password, admin: v.admin }, `The account ${v.name} was created.`);
  };
  const edit = async () => {
    if (!need()) return;
    const u = list.find(x => x.name === sel);
    const v = await formDialog('Edit ' + sel, [{ name: 'admin', label: 'Type', type: 'select', value: u.admin ? '1' : '0', options: [['0', 'Standard user'], ['1', 'Administrator']] }], 'Save');
    if (v) run({ op: 'type', name: sel, admin: v.admin }, 'Saved.');
  };
  const pw = async () => {
    if (!need()) return;
    const me = list.find(x => x.name === sel).me;
    const f = [{ name: 'password', label: 'New password', type: 'password', autocomplete: 'new-password', hint: 'At least 8 characters.' },
      { name: 'confirm', label: 'Confirm the new password', type: 'password', autocomplete: 'new-password' }];
    if (me) f.unshift({ name: 'old', label: 'Current password', type: 'password', autocomplete: 'current-password' });
    const v = await formDialog('Password of ' + sel, f, 'Change');
    if (!v) return;
    if (v.password !== v.confirm) { toast('The passwords do not match.', true); return; }
    run({ op: 'password', name: sel, old: v.old || '', password: v.password }, 'The password was changed.');
  };
  const share = async () => {
    if (!need()) return;
    const v = await formDialog('Sharing password of ' + sel, [
      { name: 'password', label: 'Sharing password', type: 'password', autocomplete: 'new-password', hint: 'Used by file sharing (SMB) only. 8 or more characters; empty removes it.' }], 'Save',
      'File sharing uses its own password, so the account password never has to be stored in the weaker form SMB needs.');
    if (v) run({ op: 'sharepw', name: sel, password: v.password }, v.password ? 'The sharing password was set.' : 'The sharing password was removed.');
  };
  const del = async () => {
    if (!need()) return;
    // (keep the box itself: the dialog is gone from the page when it answers)
    const tree = h('input#deltree', { type: 'checkbox' });
    const v = await dialog('Delete ' + sel + '?', h('div', h('p', { style: 'margin-top:0' }, 'The account can no longer sign in anywhere.'),
      h('label.check', tree, `Also delete its folder C:\\Users\\${sel}`)),
      [{ label: 'Cancel', value: null }, { label: 'Delete', value: 'go', danger: true }]);
    if (v !== 'go') return;
    run({ op: 'remove', name: sel, delete_files: tree.checked ? 1 : 0 }, 'The account was deleted.');
    sel = null;
  };
  toolbar.append(h('button.btn.primary.small', { type: 'button', onclick: create }, 'Create'), h('button.btn.small', { type: 'button', onclick: edit }, 'Edit'),
    h('button.btn.small', { type: 'button', onclick: pw }, 'Password'), h('button.btn.small', { type: 'button', onclick: share }, 'Sharing password'),
    h('button.btn.small.danger', { type: 'button', onclick: del }, 'Delete'));
  await load();
};

CP_PAGES.network = (m, st) => {
  const n = st.net;
  const name = input(st.name, { maxlength: 15 });
  const mode = n.mode === 'fixed' ? 'fixed' : 'dhcp';
  const rd = v => h('input', { type: 'radio', name: 'netmode', value: v, checked: mode === v });
  const r1 = rd('dhcp'), r2 = rd('fixed');
  const bits = m2 => { let b = 0; String(m2).split('.').forEach(o => { let x = +o; while (x & 128) { b++; x = (x << 1) & 255; } }); return b; };
  const ip = input(n.cfg_ip ? `${n.cfg_ip}/${bits(n.cfg_mask || '255.255.255.0')}` : (n.ip ? `${n.ip}/${bits(n.mask || '255.255.255.0')}` : ''), { placeholder: '192.168.1.20/24' });
  const gw = input(n.cfg_gateway || n.gateway, { placeholder: '192.168.1.1' });
  const dns = input(n.cfg_dns || n.dns, { placeholder: '192.168.1.1' });
  const fbOn = sw(n.fallback !== 'off');
  const fb = input(n.fallback === 'off' ? '192.168.1.250/24' : n.fallback);
  const mdns = sw(n.mdns === '1');
  const fixedBox = h('div.subfields', setrow('IP address', 'With the network size, e.g. 192.168.1.20/24', ip), setrow('Gateway', null, gw), setrow('DNS server', null, dns));
  const sync = () => { fixedBox.style.display = r2.checked ? '' : 'none'; };
  r1.addEventListener('change', sync); r2.addEventListener('change', sync);
  sync();
  const src = { dhcp: 'from DHCP', fixed: 'fixed', fallback: 'fallback (no DHCP server answered)', none: 'none yet' }[n.source] || n.source;
  m.append(h('h2', 'Network'), h('p.desc', 'The server\'s name and address. It gets its address from DHCP; with no DHCP server it uses the fallback address after a minute. It answers as name.local (mDNS) on the local network.'),
    section('General', setrow('Server name', 'Also its .local name and the name the certificate is made for. 1-15 letters, digits or "-".', name),
      applyBar(async () => { if (await saveSection({ section: 'name', name: name.value.trim() })) { S.state.name = name.value.trim(); CP_reload(); } })),
    section('Network interface (virtio-net)', kvTable([['Status', n.status], ['Address', n.ip ? `${n.ip} / ${n.mask}` : ''], ['Source', src], ['Gateway', n.gateway], ['DNS server', n.dns], ['MAC address', n.mac]])),
    section('IPv4 settings',
      h('label.radio-line', r1, h('span', h('b', 'Get the address automatically (DHCP)'))),
      h('label.radio-line', r2, h('span', h('b', 'Use a fixed address'))),
      fixedBox,
      setrow('Fallback address', 'Used when no DHCP server answers within a minute.', h('div.inline', fbOn, fb)),
      setrow('Answer as ' + (n.mdns_name || 'name.local'), 'mDNS on the local network (port 5353).', mdns),
      applyBar(async () => {
        const fixed = r2.checked;
        if (fixed && !(await confirmBox('Change the address?', 'If the address changes, this page loses the server: open it again at https://' + ip.value.split('/')[0] + ':' + S.state.https_port + '/', 'Change'))) return;
        await saveSection({ section: 'network', mode: fixed ? 'fixed' : 'dhcp', ip: ip.value.trim(), gateway: gw.value.trim(), dns: dns.value.trim(),
          fallback: swVal(fbOn) ? fb.value.trim() : '', mdns: swVal(mdns) });
        CP_reload();
      })));
};

CP_PAGES.security = (m, st) => {
  const icmp = sw(st.services.icmp === '1');
  m.append(h('h2', 'Security'), h('p.desc', 'The certificate of this web admin and what the server answers on the network.'),
    section('Certificate',
      kvTable([['Certificate', st.cert_auto ? 'Made by this server (self-signed) for its name and address' : 'Your own (C:\\system\\webadmin\\cert.pem)'],
        ['SHA-256 fingerprint', h('code.fp', st.cert_fingerprint || '-')]]),
      h('p.hint', 'Your browser warns about a self-signed certificate once: compare the fingerprint it shows with this one. To use your own certificate, put cert.pem (the chain, server certificate first) and key.pem (EC or RSA) in C:\\system\\webadmin with File Station and restart.'),
      h('div.bar-actions', h('button.btn', { type: 'button', onclick: async () => {
        if (await confirmBox('Make a new certificate?', 'Browsers warn once more for the new one.', 'Make new')) { if (await saveSection({ section: 'cert' })) setTimeout(() => location.reload(), 1500); }
      } }, 'Make a new certificate'))),
    section('Network',
      setrow('Answer ping (ICMP echo)', 'Other computers can see the server with ping.', icmp),
      applyBar(async () => { await saveSection({ section: 'services', icmp: swVal(icmp) }); })),
    section('Sign-in protection', h('p.hint', 'Failed sign-ins pause the address they come from; set how many in Login Portal.'),
      h('div.bar-actions', h('button.btn', { type: 'button', onclick: () => APPS_go('controlpanel', 'portal') }, 'Open Login Portal'))));
};

CP_PAGES.terminal = (m, st) => {
  const svc = st.services, ssh = st.ssh;
  const on = sw(svc.ssh === '1');
  const port = input(ssh.port || '22', { type: 'number', min: 1, max: 65535 });
  const pwl = sw(ssh.password_login !== '0');
  const max = input(ssh.max_sessions || '4', { type: 'number', min: 1, max: 8 });
  const serial = sw(svc.serial !== '0');
  m.append(h('h2', 'Terminal & SSH'), h('p.desc', 'Log on to this server with SSH (any account with a password), and copy files with sftp or scp. Keys go in C:\\Users\\name\\.ssh\\authorized_keys.'),
    section('SSH',
      setrow('Enable SSH service', statusText(svc.ssh_status), on),
      setrow('Port', 'The normal SSH port is 22.', port),
      setrow('Password logins', 'Off: only keys in authorized_keys work.', pwl),
      setrow('Sessions at the same time', '1 to 8', max),
      kvTable([['Host key fingerprint', h('code.fp', st.ssh_fingerprint || '(made when SSH first starts)')]]),
      applyBar(async () => {
        const ok = await saveSection({ section: 'ssh', port: port.value, password_login: swVal(pwl), max_sessions: max.value });
        if (ok) await saveSection({ section: 'services', ssh: swVal(on) });
        CP_reload();
      })),
    // v5.5: the serial console (COM1): Proxmox's Console > xterm.js, qm terminal, virsh console
    section('Serial console',
      setrow('Allow sign-in on the serial port', 'Administrators sign in with their password on the VM\'s serial port (Proxmox: add a Serial Port, then Console > xterm.js). The kernel log is written there too.', serial),
      h('p.hint', statusText(svc.serial_status || '')),
      applyBar(async () => { await saveSection({ section: 'services', serial: swVal(serial) }); CP_reload(); })));
};

function coresText(i) {
  const c = i.cores_cfg || {}, running = +c.running || i.cores || 1, machine = +c.machine || running, res = +c.reserved || 0;
  return `${running} running of ${machine}` + (res ? `, ${res} kept free for virtual machines` : '');
}
CP_PAGES.info = async (m) => {
  m.append(h('h2', 'Info Center'));
  const tabs = h('div.tabs');
  const body = h('div');
  m.append(tabs, body);
  const i = await api('info');
  const net = i.net || {}, svc = i.services || {};
  const pages = {
    General: () => kvTable([['Server name', i.name], ['Product', 'SmolOS Server ' + i.version], ['CPU', i.cpu], ['Cores', coresText(i)], ['Memory', fmtBytes(i.mem_total)],
      ['Used memory', fmtBytes(i.mem_used)], ['Time', i.time], ['Up for', fmtUptime(i.uptime)], ['Programs running', i.procs], ['Kernel tasks', i.tasks],
      ['Accounts', i.accounts], ['Signed-in web sessions', i.sessions], ['Desktop on the server\'s screen', i.desktop ? 'On' : 'Off']]),
    Network: () => kvTable([['Status', net.status], ['Address', net.ip], ['Subnet mask', net.mask], ['Gateway', net.gateway], ['DNS server', net.dns],
      ['MAC address', net.mac], ['Settings', net.mode === 'fixed' ? 'Fixed address' : 'DHCP'], ['Fallback address', net.fallback], ['mDNS name', net.mdns === '1' ? net.mdns_name : 'Off'],
      ['Web admin', `http://${net.ip || 'address'}:${i.http_port}  ·  https://${net.ip || 'address'}:${i.https_port}`]]),
    Memory: () => kvTable([['Memory', fmtBytes(i.mem_total)],               // v5.6 Phase 6
      ['Programs', fmtBytes(i.mem_programs || 0)],
      ['Disk cache', fmtBytes(i.mem_cache || 0) + '  (recently read files; given back when programs need the memory)'],
      ['Kernel', fmtBytes(Math.max(0, i.mem_total - (i.mem_free || 0) - (i.mem_cache || 0) - (i.mem_programs || 0)))],
      ['Free', fmtBytes(i.mem_free || 0)],
      ['Swap', i.swap_total ? `${fmtBytes(i.swap_total)} in C:\\system\\swapfile, encrypted; ${fmtBytes(i.swap_used || 0)} in use` : 'Off' + (i.swap_text ? ' — ' + i.swap_text.replace(/^off \(|\)$/g, '') : '')]]),
    Processor: () => {        // v5.6 Phase 5
      const c = i.cores_cfg || {}, n = +c.running || i.cores || 1, rows = [];
      for (let k = 0; k < n; k++) rows.push(h('tr', h('td', 'Core ' + k), h('td', CORE_MODE[c['core' + k + '_mode']] || '-'), h('td', c['core' + k + '_roles'] || 'helps the busy cores')));
      return h('div', kvTable([['CPU', i.cpu], ['Cores', coresText(i)], ['The network', +c.net_core ? 'on core ' + c.net_core : 'on core 0'],
        ['Device interrupts', c.ioapic === '1' ? 'I/O APIC' : '8259 PIC (to core 0)']]),
        h('table.grid.cores', h('thead', h('tr', h('th', 'Core'), h('th', 'Mode'), h('th', 'What it does'))), h('tbody', rows)));
    },
    Storage: () => kvTable([['Volume', `C: (${(i.volc || {}).fs || 'FAT32'})`], ['Capacity', fmtBytes(i.vol_total)], ['Used', fmtBytes(i.vol_total - i.vol_free)], ['Free', fmtBytes(i.vol_free)], ['Status', 'Healthy']]),
    Services: () => h('table.grid', h('thead', h('tr', h('th', 'Service'), h('th', 'State'), h('th', 'Details'))),
      h('tbody', [['webadmin', 'Web admin (this page)'], ['ssh', 'Terminal & SSH'], ['smb', 'File Services (SMB)'], ['http', 'Web Station (HTTP)'],
        ['https', 'Web Station (HTTPS)'], ['ntp', 'Time sync (NTP)'], ['icmp', 'Ping']].map(s => h('tr', h('td', s[1]), h('td', pill(svc[s[0]] === '1')), h('td', statusText(svc[s[0] + '_status'])))))),
  };
  const show = name => { $$('button', tabs).forEach(b => b.classList.toggle('on', b.textContent === name)); body.innerHTML = ''; body.appendChild(pages[name]()); };
  Object.keys(pages).forEach(k => tabs.appendChild(h('button', { type: 'button', onclick: () => show(k) }, k)));
  show('General');
};

CP_PAGES.portal = (m, st) => {
  const p = st.portal;
  const hp = input(p.http_port, { type: 'number', min: 1, max: 65535 }), sp = input(p.https_port, { type: 'number', min: 1, max: 65535 });
  const red = sw(p.redirect == 1);
  const to = input(p.timeout, { type: 'number', min: 1, max: 1440 });
  const att = input(p.attempts, { type: 'number', min: 1, max: 100 }), pa = input(p.pause, { type: 'number', min: 1, max: 1440 });
  const hosts = input(p.hosts, { placeholder: 'server.home.lan, nas.example.org' });
  m.append(h('h2', 'Login Portal'), h('p.desc', 'How this web admin is reached, and how it protects the sign-in.'),
    section('Web admin',
      setrow('HTTP port', 'Plain HTTP (the setup wizard, then only a pointer to HTTPS).', hp),
      setrow('HTTPS port', 'Where Administrators sign in.', sp),
      setrow('Send HTTP visitors to HTTPS', 'Recommended: the password never goes over the network unencrypted.', red),
      setrow('More host names', 'Names (other than the address and name.local) the web admin answers to, comma separated. Other names are refused (DNS rebinding).', hosts)),
    section('Sign-in',
      setrow('End a sign-in after', 'minutes without activity', to),
      setrow('Failed sign-ins before a pause', 'from one address', att),
      setrow('Pause', 'minutes', pa),
      applyBar(async () => {
        const ok = await saveSection({ section: 'portal', http_port: hp.value, https_port: sp.value, redirect: swVal(red), timeout: to.value, attempts: att.value, pause: pa.value, hosts: hosts.value.trim() });
        if (ok && String(sp.value) !== String(p.https_port) && location.protocol === 'https:') {
          setTimeout(() => { location.href = `https://${location.hostname}:${sp.value}/`; }, 1500);
        }
      })));
};

CP_PAGES.regional = (m, st) => {
  const svc = st.services;
  const tzm = parseInt(svc.tz || '0', 10);
  const tzOpts = [];
  for (let q = -12 * 4; q <= 14 * 4; q++) {
    const min = q * 15;
    if (min % 30 !== 0 && ![345, 525, 765].includes(Math.abs(min))) continue;
    const a = Math.abs(min), s = (min < 0 ? '-' : '+') + String(Math.floor(a / 60)).padStart(2, '0') + ':' + String(a % 60).padStart(2, '0');
    tzOpts.push([s, 'UTC' + s]);
  }
  const cur = (tzm < 0 ? '-' : '+') + String(Math.floor(Math.abs(tzm) / 60)).padStart(2, '0') + ':' + String(Math.abs(tzm) % 60).padStart(2, '0');
  const tz = select(cur, tzOpts);
  const ntp = sw(svc.ntp === '1');
  const server = input(svc.ntp_server || 'pool.ntp.org');
  const dt = input('', { type: 'datetime-local', step: 1 });
  const t = String(st.time || '').replace(' ', 'T');
  dt.value = t;
  m.append(h('h2', 'Regional Options'), h('p.desc', 'The server\'s clock keeps local time. Time sync asks an NTP server and adds the time zone.'),
    section('Time', kvTable([['Current time', st.time], ['Time sync', statusText(st.ntp_status)]]),
      setrow('Time zone', null, tz),
      setrow('Synchronize with an NTP server', null, ntp),
      setrow('NTP server', 'e.g. pool.ntp.org or 192.168.1.1', server),
      applyBar(async () => { await saveSection({ section: 'time', tz: tz.value, ntp: swVal(ntp), ntp_server: server.value.trim() }); CP_reload(); })),
    section('Set the time by hand', setrow('Date and time', 'Only when time sync is off (it would change it again).', dt),
      applyBar(async () => { if (!dt.value) return; await saveSection({ section: 'time', date: dt.value.replace('T', ' ') }); CP_reload(); })));
};

// v5.6 Phase 5: the cores (the Terminal's `cpu` does the same)
const CORE_MODE = { kernel: 'Kernel', shared: 'Shared', reserved: 'Kept free for VMs' };
function processorSection(cpu) {
  const running = +cpu.running || 1, machine = +cpu.machine || running, usable = +cpu.usable || running;
  const rows = [];
  for (let k = 0; k < running; k++)
    rows.push(h('tr', h('td', 'Core ' + k), h('td', CORE_MODE[cpu['core' + k + '_mode']] || '-'), h('td', cpu['core' + k + '_roles'] || (cpu['core' + k + '_mode'] === 'shared' ? 'helps the busy cores' : ''))));
  const table = h('table.grid.cores', h('thead', h('tr', h('th', 'Core'), h('th', 'Mode'), h('th', 'What it does'))), h('tbody', rows));
  if (machine <= 1) return section('Processor', table, h('p.hint', 'This server has one core: it does everything, as SmolOS 5.5 did. Give the virtual machine more cores (Proxmox: Hardware > Processors) to use this page.'));
  const cores = select(cpu.cfg_cores || 'all', [['all', 'All (' + Math.min(machine, 8) + ')']].concat(
    Array.from({ length: Math.min(machine, 8) }, (_, i) => [String(i + 1), i === 0 ? '1 (one core, as SmolOS 5.5)' : String(i + 1)])), { id: 'cpu-cores' });
  const reserve = select(cpu.cfg_reserve || '0', Array.from({ length: Math.max(0, running - 2) + 1 }, (_, i) => [String(i), i ? String(i) + (i === 1 ? ' core' : ' cores') : 'None']), { id: 'cpu-reserve' });
  const net = sw(cpu.cfg_net !== '0', null, 'The network on its own core');
  const io = sw(cpu.cfg_ioapic !== 'off', null, 'Device interrupts through the I/O APIC');
  // the service homes: Automatic (by the table) or a core that runs programs
  const pinned = {};
  String(cpu.pins || '').split(',').filter(Boolean).forEach(p => { const [n, c] = p.split(':'); pinned[n] = c; });
  const targets = [];
  for (let k = 1; k < running; k++) if (cpu['core' + k + '_mode'] === 'shared' || (usable === 2 && k === 1)) targets.push(k);
  const svc = [['webadmind', 'Web admin'], ['httpsd', 'HTTPS hosting'], ['sshd', 'SSH'], ['smbd', 'File sharing']];
  const pins = {};
  const pinRows = svc.map(([name, label]) => {
    pins[name] = select(pinned[name] || '', [['', 'Automatic (core ' + (cpu['role_' + name] || 0) + ')']].concat(targets.map(k => [String(k), 'Core ' + k])), { id: 'cpu-pin-' + name });
    return setrow(label, null, pins[name]);
  });
  const warn = cpu.restart_needed === '1'
    ? h('p.hint.warn', 'Restart the server to use the new settings. ', h('button.btn.small', { type: 'button', onclick: () => power('restart') }, 'Restart now')) : null;
  return section('Processor', table, warn,
    setrow('Cores to use', 'From the next restart. One core makes the server work as SmolOS 5.5.', cores),
    setrow('Kept free for virtual machines', 'The last cores run nothing until VM Station uses them (from the next restart).', reserve),
    setrow('The network on its own core', 'Core 1 handles the network: its card, TCP/IP, and the programs\' network calls (from the next restart).', net),
    setrow('Device interrupts through the I/O APIC', 'Each device\'s interrupt goes to the core that handles it; off: all to core 0, as SmolOS 5.5 (from the next restart).', io),
    h('p.hint', 'Where the services run (at once):'), ...pinRows,
    applyBar(async () => {
      const f = { section: 'cpu', cores: cores.value, reserve: reserve.value, net: swVal(net) ? 'on' : 'off', ioapic: swVal(io) ? 'on' : 'off' };
      svc.forEach(([name]) => { f['pin_' + name] = pins[name].value; });
      if (await saveSection(f)) CP_reload();
    }));
}

CP_PAGES.power = (m, st) => {
  const desk = sw(st.services.desktop === '1');
  const qga = sw(st.services.qga !== '0');
  m.append(h('h2', 'Hardware & Power'), h('p.desc', 'The processor\'s cores, the server\'s own screen and turning it off.'),
    processorSection(st.cpu || {}),
    section('Screen', setrow('Show the desktop on the server\'s screen', 'Off: the screen shows the address of this web admin. On: the SmolOS desktop with its Welcome screen (starts at once; turning it off takes effect after a restart).', desk),
      applyBar(async () => { await saveSection({ section: 'desktop', on: swVal(desk) }); })),
    section('Power',
      setrow('Restart', 'Stops every service and program, then starts again.', h('button.btn', { type: 'button', onclick: () => power('restart') }, 'Restart')),
      setrow('Shut down', 'Stops every service and program, then turns the server off.', h('button.btn.danger', { type: 'button', onclick: () => power('shutdown') }, 'Shut down')),
      h('p.hint', 'The hypervisor\'s Shutdown button (ACPI) and the QEMU guest agent do the same.')),
    // v5.5: the QEMU guest agent (virtio-serial port org.qemu.guest_agent.0)
    section('Virtual machine',
      setrow('Answer the QEMU guest agent', 'With the agent on in Proxmox (Options > QEMU Guest Agent) Proxmox shows this server\'s address, shuts it down cleanly and freezes the disk for backups. The agent never runs programs or changes files.', qga),
      h('p.hint', statusText(st.services.qga_status || '')),
      applyBar(async () => { await saveSection({ section: 'services', qga: swVal(qga) }); CP_reload(); })));
};

CP_PAGES.update = (m, st) => {
  const file = h('input', { type: 'file', accept: '.txt,text/plain', style: 'display:none' });
  file.addEventListener('change', async () => {
    const f = file.files[0];
    file.value = '';
    if (!f) return;
    if (f.size > 60000) { toast('That file is too large for a settings file.', true); return; }
    const text = await f.text();
    if (!/\[server\]/.test(text)) { toast('That is not a SmolOS Server settings file.', true); return; }
    if (!(await confirmBox('Import these settings?', 'The server name, network, services and the programs\' settings are replaced by the ones in ' + f.name + '. Accounts do not change.', 'Import'))) return;
    try { const r = await api('import', { data: text }); toast(`Imported: ${r.applied} settings applied${r.skipped ? ', ' + r.skipped + ' skipped' : ''}.`); }
    catch (e) { toast(e.message, true); }
  });
  // v5.5: the manual update, as DSM's "Manual DSM Update": upload the file,
  // the server checks it, you confirm, it installs and restarts
  const sup = h('input', { type: 'file', accept: '.sup', style: 'display:none' });
  const bar = h('i'), pct = h('span.pct'), what = h('span');
  const prog = h('div.up.inline', { style: 'display:none' }, h('div.up-top', what, pct), h('div.track', bar));
  const upBtn = h('button.btn.primary', { type: 'button', onclick: () => sup.click() }, 'Manual update...');
  sup.addEventListener('change', () => {
    const f = sup.files[0];
    sup.value = '';
    if (!f) return;
    if (!/\.sup$/i.test(f.name)) { toast('Choose a SmolOS update file (.sup).', true); return; }
    if (f.size < 256 || f.size > 2718464) { toast('That file is not a SmolOS update file (its size is wrong).', true); return; }
    upBtn.disabled = true;
    prog.style.display = ''; prog.classList.remove('bad');
    what.textContent = 'Uploading ' + f.name; pct.textContent = '0 %'; bar.style.width = '0';
    const x = new XMLHttpRequest();
    x.open('POST', '/webapi/update');
    x.setRequestHeader('X-CSRF-Token', S.csrf);
    x.setRequestHeader('Content-Type', 'application/octet-stream');
    x.upload.onprogress = e => { if (e.lengthComputable) { const p = Math.floor(e.loaded * 100 / e.total); bar.style.width = p + '%'; pct.textContent = p + ' %'; } };
    x.upload.onload = () => { what.textContent = 'Checking ' + f.name + '...'; pct.textContent = ''; bar.style.width = '100%'; };
    x.onerror = () => { upBtn.disabled = false; prog.classList.add('bad'); pct.textContent = 'The connection broke.'; };
    x.onload = async () => {
      let j = {};
      try { j = JSON.parse(x.responseText); } catch (e) { /* not JSON */ }
      upBtn.disabled = false;
      if (x.status === 401) { sessionEnded(); return; }
      if (x.status !== 200 || !j.ok) { prog.classList.add('bad'); what.textContent = f.name; pct.textContent = j.error || ('Error ' + x.status); return; }
      prog.style.display = 'none';
      const again = j.version === j.installed;
      const body = h('div',
        kvTable([['Update file', f.name], ['Version', 'SmolOS Server ' + j.version]].concat(j.build ? [['Build', j.build]] : [],
          [['Installed now', 'SmolOS Server ' + j.installed], ['Size', fmtBytes(j.size)]])),
        again ? h('p.hint', 'This is the version installed now: installing it again rewrites the system files (a repair).') : '',
        h('p.hint.warn', 'The server restarts when the update is installed; everyone connected is disconnected for about a minute.'),
        h('p.hint', 'Take a snapshot of this virtual machine first (Proxmox: Snapshots > Take Snapshot). If the power fails while the update is being written, the server may not start.'));
      const go = await dialog('Update SmolOS Server?', body, [{ label: 'Cancel', value: false }, { label: 'Update now', value: true, primary: true }]);
      if (!go) { try { await api('update/discard', {}); } catch (e) { /* it stays in C:\system */ } return; }
      const ov = h('div.overlay', h('div.dialog.busy', h('div.db', h('div.spin'), h('div', 'Installing the update. Do not turn off the server...'))));
      document.body.appendChild(ov);
      try {
        const r = await api('update/apply', {});
        ov.remove();
        waitForRestart('Restarting ' + S.state.name + ' with SmolOS Server ' + r.version + '...');
      } catch (e) { ov.remove(); toast(e.message, true); }
    };
    x.send(f);
  });
  m.append(h('h2', 'Update & Restore'), h('p.desc', 'Updates and a copy of the settings.'),
    section('SmolOS Server update', kvTable([['Installed version', 'SmolOS Server ' + S.state.version]]),
      h('p.hint', 'Updates come as a file (smolos-<version>-server.sup) that you upload here; the server checks it, asks you, installs it and restarts. The server never downloads software by itself.'),
      h('div.bar-actions', sup, upBtn), prog),
    section('Configuration backup',
      h('p.hint', 'One text file with the server name, network, services, SSH, file sharing, web site and web admin settings. Accounts and passwords are not in it.'),
      h('div.bar-actions', file, h('button.btn', { type: 'button', onclick: () => file.click() }, 'Import...'), h('a.btn.primary', { href: '/webapi/export', download: '' }, 'Export'))));
};

CP_PAGES.web = (m, st) => {
  const svc = st.services, web = st.web;
  const http = sw(svc.http === '1'), https = sw(svc.https === '1');
  const name = input(web.name, { maxlength: 60 });
  const port = input(web.port || '80', { type: 'number', min: 1, max: 65535 }), hport = input(web.https_port || '443', { type: 'number', min: 1, max: 65535 });
  const home = input(web.home || 'index.html'), nf = input(web.not_found);
  const listing = sw(web.listing === '1'), log = sw(web.log !== '0');
  const ip = (S.info && S.info.net && S.info.net.ip) || location.hostname;
  m.append(h('h2', 'Web Station'), h('p.desc', 'Host a web site: the files of C:\\www (edit them with File Station).'),
    section('Web servers',
      setrow('HTTP', statusText(svc.http_status), http),
      setrow('HTTPS', statusText(svc.https_status), https),
      h('div.bar-actions', h('a.btn', { href: `http://${ip}:${port.value}/`, target: '_blank', rel: 'noopener' }, 'Open the site'),
        h('button.btn', { type: 'button', onclick: () => APPS_go('files', '/www') }, 'Edit the files'))),
    section('Site',
      setrow('Site name', 'Shown on the built-in error page and folder lists.', name),
      setrow('HTTP port', null, port), setrow('HTTPS port', null, hport),
      setrow('Home page', 'File sent for "/" and every folder.', home),
      setrow('Not-found page', 'Empty: a built-in page.', nf),
      setrow('List folders without a home page', null, listing),
      setrow('Request log', 'C:\\system\\web.log', log),
      applyBar(async () => {
        const ok = await saveSection({ section: 'web', name: name.value, port: port.value, https_port: hport.value, home: home.value.trim(), not_found: nf.value.trim(), listing: swVal(listing), log: swVal(log) });
        if (ok) await saveSection({ section: 'services', http: swVal(http), https: swVal(https) });
        CP_reload();
      })));
};

function CP_reload() { const w = WM.wins.find(x => x.app === 'controlpanel'); if (w) { const on = $('.side button.on', w.el); if (on) w.go(on.dataset.id); } }
function APPS_go(app, arg) { openApp(app, arg); }

// ------------------------------------------------------------ File Station
APPS.files = {
  title: 'File Station', icon: 'files', w: 1000, h: 620, help: true, keywords: 'files upload download',
  open(w, start) {
    let cwd = start || '/', entries = [], sel = new Set(), clip = null;
    const tree = h('div.side.fs-tree');
    const crumbs = h('div.crumbs');
    const filter = h('input.input.small', { type: 'search', placeholder: 'Filter', 'aria-label': 'Filter' });
    const upBtn = h('button.btn.small', { type: 'button', title: 'Up one folder', onclick: () => { if (cwd !== '/') go(cwd.replace(/\/[^/]*$/, '') || '/'); } }, svg(line('up')));
    const file = h('input', { type: 'file', multiple: true, style: 'display:none' });
    const tb = h('div.toolbar',
      upBtn,
      h('button.btn.small.primary', { type: 'button', onclick: () => file.click() }, 'Upload'),
      h('button.btn.small', { type: 'button', onclick: () => newFolder() }, 'Create folder'),
      h('button.btn.small', { type: 'button', onclick: e => actions(e) }, 'Action ▾'),
      h('button.btn.small', { type: 'button', title: 'Refresh', onclick: () => go(cwd) }, svg(line('refresh'))),
      h('div.spacer'), filter, file);
    const tbl = h('table.grid.fs');
    const listBox = h('div.fs-list', tbl, h('div.drop-hint', 'Drop files to upload them here'));
    const status = h('div.statusbar');
    const prog = h('div.uploads');
    w.body.append(tree, h('div.fs-main', tb, h('div.fs-path', crumbs), listBox, prog, status));
    // the left tree: the top folders
    const loadTree = async () => {
      try {
        const r = await api('files?path=' + encodeURIComponent('/'));
        tree.innerHTML = '';
        tree.appendChild(h('div.grp', 'Volume C:'));
        tree.appendChild(h('button', { type: 'button', 'data-p': '/', onclick: () => go('/') }, svg(icon('storage', 'icon')), 'C:'));
        r.entries.filter(e => e[1]).forEach(e => tree.appendChild(h('button', { type: 'button', 'data-p': '/' + e[0], onclick: () => go('/' + e[0]) }, svg(icon('folder', 'icon')), e[0])));
        tree.appendChild(h('div.grp', 'Your folder'));
        tree.appendChild(h('button', { type: 'button', 'data-p': '/Users/' + S.user, onclick: () => go('/Users/' + S.user) }, svg(icon('folder', 'icon')), S.user));
        markTree();
      } catch (e) { tree.innerHTML = ''; tree.appendChild(h('div.error', e.message)); }
    };
    const markTree = () => $$('button', tree).forEach(b => b.classList.toggle('on', b.dataset.p === cwd));
    const full = n => (cwd === '/' ? '' : cwd) + '/' + n;
    async function go(p) {
      try {
        const r = await api('files?path=' + encodeURIComponent(p));
        cwd = r.path; entries = r.entries; sel.clear();
        w.setTitle('File Station - C:' + cwd.replace(/\//g, '\\'));
        draw();
        status.textContent = `${entries.length} item${entries.length === 1 ? '' : 's'}${r.more ? ' (more not shown)' : ''}  ·  ${fmtBytes(r.free)} free of ${fmtBytes(r.total)}`;
        markTree();
      } catch (e) { toast(e.message, true); }
    }
    function draw() {
      crumbs.innerHTML = '';
      const parts = cwd.split('/').filter(Boolean);
      crumbs.appendChild(h('button', { type: 'button', onclick: () => go('/') }, 'C:'));
      parts.forEach((p, i) => { crumbs.appendChild(h('span.sep', '›')); crumbs.appendChild(h('button', { type: 'button', onclick: () => go('/' + parts.slice(0, i + 1).join('/')) }, p)); });
      const q = filter.value.trim().toLowerCase();
      tbl.innerHTML = '';
      tbl.appendChild(h('thead', h('tr', h('th', 'Name'), h('th.num', 'Size'), h('th', 'Type'), h('th', 'Modified'))));
      const body = h('tbody');
      entries.filter(e => !q || e[0].toLowerCase().includes(q)).forEach(e => {
        const [name, dir, size, mtime] = e;
        const ext = dir ? 'Folder' : (name.includes('.') ? name.split('.').pop().toUpperCase() + ' file' : 'File');
        const tr = h('tr' + (sel.has(name) ? '.sel' : ''), { tabindex: 0, 'data-n': name },
          h('td', h('div.fs-name', svg(icon(dir ? 'folder' : 'file', 'icon')), h('span', name))),
          h('td.num', dir ? '' : fmtBytes(size)), h('td', ext), h('td', fmtDate(mtime)));
        tr.addEventListener('click', ev => {
          if (!(ev.ctrlKey || ev.metaKey)) sel.clear();
          if (sel.has(name) && (ev.ctrlKey || ev.metaKey)) sel.delete(name); else sel.add(name);
          $$('tr', body).forEach(r => r.classList.toggle('sel', sel.has(r.dataset.n)));
        });
        tr.addEventListener('dblclick', () => { if (dir) go(full(name)); else download(name); });
        tr.addEventListener('keydown', ev => { if (ev.key === 'Enter') { if (dir) go(full(name)); else download(name); } if (ev.key === 'Delete') { sel.clear(); sel.add(name); del(); } });
        tr.addEventListener('contextmenu', ev => { ev.preventDefault(); if (!sel.has(name)) { sel.clear(); sel.add(name); $$('tr', body).forEach(r => r.classList.toggle('sel', sel.has(r.dataset.n))); } actions(ev); });
        body.appendChild(tr);
      });
      if (!body.children.length) body.appendChild(h('tr', h('td.empty', { colspan: 4 }, q ? 'Nothing matches the filter.' : 'This folder is empty. Drop files here to upload them.')));
      tbl.appendChild(body);
    }
    filter.addEventListener('input', draw);
    const selected = () => Array.from(sel);
    function download(name) {
      const a = h('a', { href: '/webapi/download?path=' + encodeURIComponent(full(name)), download: name });
      document.body.appendChild(a); a.click(); a.remove();
    }
    async function newFolder() {
      const v = await formDialog('Create folder', [{ name: 'name', label: 'Name', value: 'New folder' }], 'Create');
      if (!v) return;
      try { await api('files', { op: 'mkdir', path: cwd, name: v.name.trim() }); go(cwd); } catch (e) { toast(e.message, true); }
    }
    async function rename() {
      const s = selected();
      if (s.length !== 1) { toast('Choose one item to rename.', true); return; }
      const v = await formDialog('Rename', [{ name: 'name', label: 'New name', value: s[0] }], 'Rename');
      if (!v || v.name === s[0]) return;
      try { await api('files', { op: 'rename', path: full(s[0]), name: v.name.trim() }); go(cwd); } catch (e) { toast(e.message, true); }
    }
    async function del() {
      const s = selected();
      if (!s.length) { toast('Choose what to delete.', true); return; }
      const ok = await confirmBox(`Delete ${s.length === 1 ? s[0] : s.length + ' items'}?`, 'Folders are deleted with everything in them. This cannot be undone.', 'Delete', true);
      if (!ok) return;
      try { await api('files', { op: 'delete', paths: s.map(full).join('\n') }); toast('Deleted.'); } catch (e) { toast(e.message, true); }
      go(cwd);
    }
    async function pasteTo(target) {
      if (!clip) return;
      try {
        await api('files', { op: clip.op, paths: clip.paths.join('\n'), to: target });
        toast(clip.op === 'move' ? 'Moved.' : 'Copied.');
        if (clip.op === 'move') clip = null;
      } catch (e) { toast(e.message, true); }
      go(cwd);
    }
    function actions(ev) {
      const s = selected();
      const one = s.length === 1 ? entries.find(e => e[0] === s[0]) : null;
      popupMenu(ev.clientX, ev.clientY, [
        { label: 'Open', disabled: !one || !one[1], run: () => go(full(one[0])) },
        { label: 'Download', disabled: !one || one[1], run: () => download(one[0]) },
        null,
        { label: 'Copy', disabled: !s.length, run: () => { clip = { op: 'copy', paths: s.map(full) }; toast(`${s.length} item${s.length === 1 ? '' : 's'} to copy: open the target folder, then Paste.`); } },
        { label: 'Cut', disabled: !s.length, run: () => { clip = { op: 'move', paths: s.map(full) }; toast(`${s.length} item${s.length === 1 ? '' : 's'} to move: open the target folder, then Paste.`); } },
        { label: 'Paste' + (clip ? ` (${clip.paths.length})` : ''), disabled: !clip, run: () => pasteTo(cwd) },
        null,
        { label: 'Rename', disabled: s.length !== 1, run: rename },
        { label: 'Delete', disabled: !s.length, run: del },
        null,
        { label: 'Create folder', run: newFolder },
        { label: 'Upload', run: () => file.click() },
      ]);
    }
    // uploads: one after the other, each with its own progress bar
    const queue = [];
    let busy = false;
    function upload(files) {
      Array.from(files).forEach(f => queue.push({ f, dir: cwd }));
      if (!busy) next();
    }
    function next() {
      const job = queue.shift();
      if (!job) { busy = false; go(cwd); return; }
      busy = true;
      const bar = h('i'), label = h('span', job.f.name), pct = h('span.pct', '0 %');
      const row = h('div.up', h('div.up-top', label, pct), h('div.track', bar));
      prog.appendChild(row);
      const send = overwrite => {
        const x = new XMLHttpRequest();
        x.open('POST', `/webapi/upload?dir=${encodeURIComponent(job.dir)}&name=${encodeURIComponent(job.f.name)}&overwrite=${overwrite ? 1 : 0}`);
        x.setRequestHeader('X-CSRF-Token', S.csrf);
        x.setRequestHeader('Content-Type', 'application/octet-stream');
        x.upload.onprogress = e => { if (e.lengthComputable) { const p = Math.floor(e.loaded * 100 / e.total); bar.style.width = p + '%'; pct.textContent = p + ' %'; } };
        x.onload = async () => {
          let j = {};
          try { j = JSON.parse(x.responseText); } catch (e) { /* not JSON */ }
          if (x.status === 409 && /file with that name/.test(j.error || '') && !overwrite) {
            if (await confirmBox('Replace ' + job.f.name + '?', 'A file with that name is already in this folder.', 'Replace')) { send(true); return; }
            row.remove(); next(); return;
          }
          if (x.status === 401) { sessionEnded(); return; }
          if (x.status >= 200 && x.status < 300) { pct.textContent = 'Done'; bar.style.width = '100%'; setTimeout(() => row.remove(), 1500); }
          else { row.classList.add('bad'); pct.textContent = j.error || ('Error ' + x.status); setTimeout(() => row.remove(), 8000); }
          next();
        };
        x.onerror = () => { row.classList.add('bad'); pct.textContent = 'The connection broke.'; setTimeout(() => row.remove(), 8000); next(); };
        x.send(job.f);
      };
      send(false);
    }
    file.addEventListener('change', () => { upload(file.files); file.value = ''; });
    listBox.addEventListener('dragover', e => { e.preventDefault(); listBox.classList.add('dragging'); });
    listBox.addEventListener('dragleave', e => { if (e.target === listBox) listBox.classList.remove('dragging'); });
    listBox.addEventListener('drop', e => { e.preventDefault(); listBox.classList.remove('dragging'); if (e.dataTransfer.files.length) upload(e.dataTransfer.files); });
    listBox.addEventListener('contextmenu', e => { if (!e.target.closest('tr')) { e.preventDefault(); sel.clear(); draw(); actions(e); } });
    w.onArg = p => go(p);
    loadTree();
    go(cwd);
  },
};

// ------------------------------------------------------------ Terminal
APPS.terminal = {
  title: 'Terminal', icon: 'terminal', w: 860, h: 520, single: false, keywords: 'shell command console ssh',
  open(w) {
    const out = h('div.out', { role: 'log', 'aria-live': 'polite' });
    const prompt = h('span');
    const inp = h('input', { type: 'text', spellcheck: 'false', autocomplete: 'off', 'aria-label': 'Command' });
    const term = h('div.term', out, h('div.in', prompt, inp));
    w.body.appendChild(term);
    let cwd = '/Users/' + S.user;
    const hist = [];
    let hi = 0;
    const setPrompt = () => { prompt.textContent = `${S.user}@${S.state.name} C:${cwd.replace(/\//g, '\\') || '\\'}>`; };
    const print = (text, cls) => { out.appendChild(h('div' + (cls ? '.' + cls : ''), text)); out.scrollTop = out.scrollHeight; };
    print(`SmolOS Server ${S.state.version} — the Terminal's commands, as ${S.user}. Type help for the list.`, 'dim');
    setPrompt();
    term.addEventListener('mousedown', e => { if (!e.target.closest('.out') || !getSelection().toString()) setTimeout(() => inp.focus(), 0); });
    inp.addEventListener('keydown', async e => {
      if (e.key === 'ArrowUp') { if (hi > 0) { hi--; inp.value = hist[hi]; } e.preventDefault(); return; }
      if (e.key === 'ArrowDown') { if (hi < hist.length) { hi++; inp.value = hist[hi] || ''; } e.preventDefault(); return; }
      if (e.key === 'l' && e.ctrlKey) { out.innerHTML = ''; e.preventDefault(); return; }
      if (e.key !== 'Enter') return;
      const line = inp.value;
      inp.value = '';
      print(prompt.textContent + ' ' + line, 'cmd');
      if (!line.trim()) return;
      hist.push(line); hi = hist.length;
      inp.disabled = true;
      try {
        const r = await api('shell', { line, cwd });
        // only cls / clear wipe the window: a file's text (type) cannot, and
        // other control characters are dropped, not shown
        if (/^\s*(cls|clear)\s*$/i.test(line)) out.innerHTML = '';
        const text = (r.out || '').replace(/\x1b\[[0-9;?]*[ -\/]*[@-~]/g, '').replace(/[\x00-\x08\x0b-\x1f\x7f]/g, '');
        if (text.trim()) print(text.replace(/\n$/, ''));
        cwd = r.cwd || cwd;
        setPrompt();
      } catch (x) { print(x.message, 'err'); }
      inp.disabled = false;
      inp.focus();
    });
    setTimeout(() => inp.focus(), 50);
  },
};

// ------------------------------------------------------------ Resource Monitor
function drawGraph(cv, series, opts) {
  const dpr = window.devicePixelRatio || 1;
  const W = cv.clientWidth, H = cv.clientHeight;
  if (!W || !H) return;
  if (cv.width !== Math.round(W * dpr)) { cv.width = Math.round(W * dpr); cv.height = Math.round(H * dpr); }
  const g = cv.getContext('2d');
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.clearRect(0, 0, W, H);
  const n = opts.points || 150;
  let max = opts.max || 1;
  if (!opts.max) series.forEach(s => s.data.forEach(v => { if (v > max) max = v; }));
  if (!opts.max) { const p = Math.pow(10, Math.floor(Math.log10(max))); max = Math.ceil(max / p) * p; }
  g.strokeStyle = '#e6ebf1'; g.lineWidth = 1;
  for (let i = 1; i < 4; i++) { const y = Math.round(H * i / 4) + 0.5; g.beginPath(); g.moveTo(0, y); g.lineTo(W, y); g.stroke(); }
  series.forEach(s => {
    const d = s.data.slice(-n);
    if (!d.length) return;
    const x = i => W - (d.length - 1 - i) * (W / (n - 1));
    const y = v => H - 2 - (Math.min(v, max) / max) * (H - 6);
    g.beginPath();
    d.forEach((v, i) => { if (i) g.lineTo(x(i), y(v)); else g.moveTo(x(i), y(v)); });
    g.strokeStyle = s.color; g.lineWidth = 2; g.stroke();
    g.lineTo(x(d.length - 1), H); g.lineTo(x(0), H); g.closePath();
    g.fillStyle = s.fill; g.fill();
  });
  g.fillStyle = '#8a97a6'; g.font = '11px system-ui, sans-serif';
  g.fillText(opts.fmt ? opts.fmt(max) : String(max), 4, 12);
}
APPS.resmon = {
  title: 'Resource Monitor', icon: 'resmon', w: 960, h: 620, help: true, keywords: 'cpu memory network disk performance',
  open(w) {
    const hist = { cpu: [], mem: [], rx: [], tx: [], dr: [], dw: [] }, coreHist = [];
    let since = 0, memTotal = 0, tab = 'Performance';
    const side = h('div.side');
    const main = h('div.main');
    w.body.append(side, main);
    const tabs = ['Performance', 'Cores', 'Processes', 'Connections'];
    tabs.forEach(t => side.appendChild(h('button', { type: 'button', onclick: () => { tab = t; show(); } }, svg(icon(t === 'Performance' || t === 'Cores' ? 'resmon' : t === 'Processes' ? 'terminal' : 'network', 'icon')), t)));
    const cards = {};
    const mk = (k, title, fmt) => {
      const val = h('span'), sub = h('div.hint');
      const cv = h('canvas', { 'aria-label': title + ' graph' });
      cards[k] = { val, sub, cv, fmt };
      return h('div.graph', h('div.gh', h('b', title), val), cv, sub);
    };
    // v5.6 Phase 5: a graph per core (with 2 or more)
    const coreBox = h('div.graphs.cores'), coreHead = h('h3', 'Cores');
    coreHead.style.display = 'none';
    const coreCards = [];
    const perf = h('div', h('h2', 'Performance'), h('p.desc', 'The last ten minutes, every two seconds.'),
      h('div.graphs', mk('cpu', 'CPU'), mk('mem', 'Memory'), mk('net', 'Network'), mk('disk', 'Disk')), coreHead, coreBox);
    async function pull() {
      try {
        const r = await api('stats?since=' + since);
        r.samples.forEach(s => {
          since = s[0];
          hist.cpu.push(s[2]); memTotal = s[4]; hist.mem.push(s[3]);
          hist.rx.push(s[5]); hist.tx.push(s[6]); hist.dr.push(s[7]); hist.dw.push(s[8]);
          if (Array.isArray(s[10])) s[10].forEach((v, k) => { (coreHist[k] = coreHist[k] || []).push(v); });
        });
        Object.keys(hist).forEach(k => { if (hist[k].length > 300) hist[k] = hist[k].slice(-300); });
        coreHist.forEach((a, k) => { if (a.length > 300) coreHist[k] = a.slice(-300); });
        if (tab === 'Performance') paint();
      } catch (e) { /* next time */ }
    }
    function last(a) { return a.length ? a[a.length - 1] : 0; }
    function paint() {
      const c = cards;
      c.cpu.val.textContent = last(hist.cpu) + ' %';
      c.cpu.sub.textContent = (S.info && S.info.cpu) || '';
      drawGraph(c.cpu.cv, [{ data: hist.cpu, color: '#0a6ed1', fill: 'rgba(10,110,209,.12)' }], { max: 100, points: 300, fmt: v => v + ' %' });
      c.mem.val.textContent = memTotal ? Math.round(last(hist.mem) * 100 / memTotal) + ' %' : '-';
      c.mem.sub.textContent = `${fmtBytes(last(hist.mem))} of ${fmtBytes(memTotal)} used`;
      drawGraph(c.mem.cv, [{ data: hist.mem, color: '#8b5cf6', fill: 'rgba(139,92,246,.12)' }], { max: memTotal || 1, points: 300, fmt: fmtBytes });
      c.net.val.textContent = fmtRate(last(hist.rx) + last(hist.tx));
      c.net.sub.textContent = `Received ${fmtRate(last(hist.rx))}  ·  Sent ${fmtRate(last(hist.tx))}`;
      drawGraph(c.net.cv, [{ data: hist.rx, color: '#16a34a', fill: 'rgba(22,163,74,.10)' }, { data: hist.tx, color: '#f08c1a', fill: 'rgba(240,140,26,.08)' }], { points: 300, fmt: fmtRate });
      c.disk.val.textContent = fmtRate(last(hist.dr) + last(hist.dw));
      c.disk.sub.textContent = `Read ${fmtRate(last(hist.dr))}  ·  Written ${fmtRate(last(hist.dw))}`;
      drawGraph(c.disk.cv, [{ data: hist.dr, color: '#0891b2', fill: 'rgba(8,145,178,.10)' }, { data: hist.dw, color: '#db2777', fill: 'rgba(219,39,119,.08)' }], { points: 300, fmt: fmtRate });
      if (coreHist.length >= 2) {
        const cfg = (S.info && S.info.cores_cfg) || {};
        coreHead.style.display = '';
        while (coreCards.length < coreHist.length) {
          const k = coreCards.length, val = h('span'), sub = h('div.hint'), cv = h('canvas', { 'aria-label': 'Core ' + k + ' graph' });
          coreCards.push({ val, sub, cv });
          coreBox.appendChild(h('div.graph', h('div.gh', h('b', 'Core ' + k), val), cv, sub));
        }
        coreCards.forEach((cc, k) => {
          cc.val.textContent = last(coreHist[k] || []) + ' %';
          cc.sub.textContent = (CORE_MODE[cfg['core' + k + '_mode']] ? CORE_MODE[cfg['core' + k + '_mode']] + ': ' : '') + (cfg['core' + k + '_roles'] || '');
          drawGraph(cc.cv, [{ data: coreHist[k] || [], color: '#0a6ed1', fill: 'rgba(10,110,209,.12)' }], { max: 100, points: 300, fmt: v => v + ' %' });
        });
      }
    }
    async function textPage(title, desc, cmd) {
      main.innerHTML = '';
      const pre = h('pre.log.box', 'Loading...');
      main.append(h('h2', title), h('p.desc', desc), h('div.bar-actions.left', h('button.btn.small', { type: 'button', onclick: () => textPage(title, desc, cmd) }, svg(line('refresh')), 'Refresh')), pre);
      try { const r = await api('shell', { line: cmd, cwd: '/' }); pre.textContent = r.out; } catch (e) { pre.textContent = e.message; }
    }
    function show() {
      $$('button', side).forEach(b => b.classList.toggle('on', b.textContent === tab));
      if (tab === 'Performance') { main.innerHTML = ''; main.appendChild(perf); paint(); }
      else if (tab === 'Cores') textPage('Cores', 'What each core does, how busy it has been since the start, and what it runs now.', 'cpu');
      else if (tab === 'Processes') textPage('Processes', 'Programs (with the account that started them) and the kernel\'s own tasks.', 'ps');
      else textPage('Connections', 'Listening ports and open TCP connections.', 'netstat');
    }
    w.onResize = () => { if (tab === 'Performance') paint(); };
    show();
    pull();
    winEvery(w, 2000, pull);
  },
};

// ------------------------------------------------------------ Log Center
APPS.logs = {
  title: 'Log Center', icon: 'logs', w: 1000, h: 600, help: true, keywords: 'log events history',
  open(w) {
    const src = select('', [['', 'All sources'], ['kernel', 'kernel'], ['webadmin', 'Web admin'], ['sshd', 'SSH'], ['smbd', 'File sharing'], ['httpsd', 'Web (HTTPS)'],
      ['http', 'Web (HTTP)'], ['users', 'Accounts'], ['auth', 'Sign-ins'], ['net', 'Network'], ['netcfg', 'Network settings'], ['mdns', 'mDNS'],
      ['services', 'Services'], ['ntp', 'Time'], ['setup', 'Setup'], ['power', 'Power'], ['proc', 'Programs'], ['cpu', 'Processor'], ['smp', 'Cores']]);
    const q = h('input.input.small', { type: 'search', placeholder: 'Search', 'aria-label': 'Search the log' });
    const follow = h('input', { type: 'checkbox', checked: true });
    const tbl = h('table.grid.logt');
    const box = h('div.logbox', tbl);
    const count = h('span.hint');
    w.body.appendChild(h('div.fs-main',
      h('div.toolbar', src, q, h('label.check', follow, 'Follow new entries'), h('div.spacer'), count,
        h('a.btn.small', { href: '/webapi/download?path=' + encodeURIComponent('/system/logs/system.log'), download: 'system.log' }, 'Download the log file')),
      box));
    let rows = [], since = 0;
    const draw = () => {
      tbl.innerHTML = '';
      tbl.appendChild(h('thead', h('tr', h('th', 'Time'), h('th', 'Source'), h('th', 'Event'))));
      const tb = h('tbody');
      rows.slice(-1500).forEach(e => {
        const bad = /fail|error|refused|denied|cannot|damaged|WARN|conflict|paused/i.test(e[3]);
        tb.appendChild(h('tr' + (bad ? '.warnrow' : ''), h('td.nowrap', e[1]), h('td', h('span.pill', e[2])), h('td', e[3])));
      });
      tbl.appendChild(tb);
      count.textContent = rows.length + ' entries';
      if (follow.checked) box.scrollTop = box.scrollHeight;
    };
    const reload = async () => {
      since = 0; rows = [];
      await pull();
    };
    const pull = async () => {
      try {
        const qs = `log?since=${since}&limit=2000` + (src.value ? '&src=' + encodeURIComponent(src.value) : '') + (q.value.trim() ? '&q=' + encodeURIComponent(q.value.trim()) : '');
        const r = await api(qs);
        if (r.entries.length || !since) { rows = rows.concat(r.entries); draw(); }
        since = r.seq;
      } catch (e) { /* next time */ }
    };
    src.addEventListener('change', reload);
    let t = null;
    q.addEventListener('input', () => { clearTimeout(t); t = setTimeout(reload, 300); });
    reload();
    winEvery(w, 4000, pull);
  },
};

// ------------------------------------------------------------ Package Center
const PACKAGES = [
  { id: 'webadmin', icon: 'logo', title: 'Web admin', text: 'This desktop in the browser: the setup wizard and the management of the whole server.', fixed: true, page: 'portal' },
  { id: 'ssh', icon: 'ssh', title: 'Terminal & SSH', text: 'Secure shell, sftp and scp for every account with a password.', page: 'terminal' },
  { id: 'smb', icon: 'smb', title: 'File Services (SMB)', text: 'Share the disk with Windows, macOS and Linux computers.', page: 'fileservices' },
  { id: 'http', icon: 'web', title: 'Web Station', text: 'Host a web site from C:\\www over HTTP.', page: 'web' },
  { id: 'https', icon: 'security', title: 'Web Station (HTTPS)', text: 'The same web site over HTTPS, with this server\'s certificate or yours.', page: 'web' },
  { id: 'ntp', icon: 'time', title: 'Time Sync (NTP)', text: 'Keeps the server\'s clock right.', page: 'regional' },
];
APPS.packages = {
  title: 'Package Center', icon: 'packages', w: 900, h: 600, help: true, keywords: 'apps services install',
  open(w) {
    const main = h('div.main');
    w.body.appendChild(main);
    const draw = i => {
      const svc = i.services || {};
      main.innerHTML = '';
      main.append(h('h2', 'Package Center'), h('p.desc', 'The services built into SmolOS Server. Run starts one (and every time the server starts), Stop ends it.'),
        h('div.pkg-list', PACKAGES.map(p => {
          const on = svc[p.id] === '1', avail = svc[p.id + '_available'] !== '0';
          const btn = p.fixed ? h('span.pill.green', 'Running') : h('button.btn' + (on ? '' : '.primary'), { type: 'button', disabled: !avail }, on ? 'Stop' : 'Run');
          if (!p.fixed) btn.addEventListener('click', async () => {
            btn.disabled = true;
            const f = { section: 'services' }; f[p.id] = on ? 0 : 1;
            if (await saveSection(f, on ? p.title + ' stopped.' : p.title + ' started.')) { refreshInfo(); }
            btn.disabled = false;
          });
          return h('div.pkg', svg(icon(p.icon, 'icon')), h('div.txt', h('b', p.title), h('p', p.text),
            h('div.hint', avail ? (on || p.fixed ? statusText(svc[p.id + '_status']) || 'running' : 'Stopped') : 'Not included in this build')),
            h('div.pkg-btns', p.page ? h('button.btn', { type: 'button', onclick: () => openApp('controlpanel', p.page) }, 'Settings') : null, btn));
        })),
        h('h3', { style: 'margin-top:22px' }, 'Virtualization'),
        h('div.pkg-list', h('div.pkg', svg(icon('vm', 'icon')), h('div.txt', h('b', 'VM Station'),
            h('p', 'Virtual machines: 64-bit Linux on a core kept free for them, with a serial console, disks on C: and a bridged network card.'),
            h('div.hint', 'Nothing runs until you create and start a virtual machine.')),
          h('div.pkg-btns', h('button.btn.primary', { type: 'button', onclick: () => openApp('vmstation') }, 'Open'))),
          h('div.pkg', svg(icon('containers', 'icon')), h('div.txt', h('b', 'Container Manager'),
            h('p', 'Docker containers, in a virtual machine of VM Station that runs Alpine Linux: pull images, run, stop and remove containers, read their logs.'),
            h('div.hint', 'Install downloads Alpine Linux and makes the VM; nothing is installed before.')),
          h('div.pkg-btns', h('button.btn.primary', { type: 'button', onclick: () => openApp('containers') }, 'Open')))),
        h('div.section.muted', h('h3', 'Your own programs'), h('p.hint', 'Installing your own programs as packages comes in a later version.')));
    };
    w.onInfo = draw;
    if (S.info) draw(S.info); else main.appendChild(loading());
  },
};

// ------------------------------------------------------------ VM Station
// Everything goes through the Terminal's `vm` command (Administrators):
// its answers are "key=value" lines.
const vmKV = out => { const o = {}; String(out || '').split('\n').forEach(l => { const i = l.indexOf('='); if (i > 0) o[l.slice(0, i)] = l.slice(i + 1); }); return o; };
// the text of `vm console` / `vm agent`: its text= lines joined, \n and \\ undone
const vmText = out => String(out || '').split('\n').filter(l => l.startsWith('text=')).map(l => l.slice(5)).join('')
  .replace(/\\(n|\\)/g, (m, c) => c === 'n' ? '\n' : '\\');
// key=value as one word of the command: its words are split at spaces and
// "..." groups them, with no way to put a " inside: a value may hold a
// space or a ", not both (refused rather than changed)
function vmArg(k, v) {
  const t = k + '=' + String(v == null ? '' : v);
  if (/[\x00-\x1f\x7f-\x9f]/.test(t)) throw new Error(`${k}: no control characters (a tab, a line break).`);
  if (!/\s/.test(t)) return t;
  if (t.includes('"')) throw new Error(`${k}: a value with a space cannot also hold a double quote (").`);
  return '"' + t + '"';
}
async function vmsh(line) {
  if (new TextEncoder().encode(line).length > 500) throw new Error('That is too long for one command (500 characters): use shorter paths or text.');
  return (await api('shell', { line, cwd: '/' })).out || '';
}
const sleep = ms => new Promise(r => setTimeout(r, ms));
const vmName = s => /^[a-z0-9][a-z0-9-]{0,23}$/.test(s) && s !== 'tiny' && s !== 'containers';
function vmList(kv) {
  const list = [];
  for (let i = 0; i < (+kv.vms || 0); i++) {
    const o = {}, p = 'vm' + i + '_';
    for (const k in kv) if (k.startsWith(p)) o[k.slice(p.length)] = kv[k];
    if (o.name !== 'tiny') list.push(o);
  }
  return list;
}
// an answer as a toast: fine only when `ok` (what the server says when it
// did it) matches; anything else is an error in the server's own words
function vmSay(out, ok) {
  const good = ok.test(out), last = String(out || '').trim().split('\n').pop() || 'No answer.';
  toast(last.charAt(0).toUpperCase() + last.slice(1), !good);
  return good;
}
const VM_STATE = { running: ['.green', 'Running'], starting: ['.orange', 'Starting'], stopped: ['', 'Stopped'], 'making-disk': ['.orange', 'Making its disk'] };
function vmPath(p) { return String(p || '').trim(); }

APPS.vmstation = {
  title: 'VM Station', icon: 'vm', w: 980, h: 640, help: true, hidden: true, keywords: 'virtual machine linux vm',
  open(w) {
    const main = h('div.main');
    w.body.appendChild(main);
    let kv = null, busy = false;
    const load = async () => {
      if (busy) return;
      busy = true;
      try { kv = vmKV(await vmsh('vm list')); } catch (e) { kv = { error: e.message }; }
      busy = false;
      draw();
    };
    const run = async (line, ok) => { let good = false; try { good = vmSay(await vmsh(line), ok); } catch (e) { toast(e.message, true); } load(); return good; };
    const create = async () => {
      const v = await formDialog('New virtual machine', [
        { name: 'name', label: 'Name', hint: '1 to 24 of a-z, 0-9 and -' },
        { name: 'mem', label: 'Memory (MiB)', type: 'number', value: '512', hint: '64 to 3072. It is taken from the server while the VM runs.' },
        { name: 'disk', label: 'Disk (MiB)', type: 'number', value: '1024', hint: '0: none. Made in C:\\system\\vms\\NAME\\ and written with zeros first (that takes a while).' },
        { name: 'kernel', label: 'Linux kernel', value: '', hint: 'A 64-bit bzImage on C:, e.g. C:\\Users\\Public\\vmlinuz-virt (upload it with File Station).' },
        { name: 'initrd', label: 'Initrd (optional)', value: '' },
        { name: 'cmdline', label: 'Kernel command line', value: 'console=ttyS0' },
        { name: 'net', label: 'Network: bridged to the server\'s network card', type: 'checkbox', value: true },
      ], 'Create', 'A virtual machine runs a 64-bit Linux kernel on a core kept free for it. It has a serial console, up to three disks and a network card.');
      if (!v) return;
      const name = v.name.trim().toLowerCase(), disk = Math.max(0, +v.disk || 0);
      if (!vmName(name)) {
        toast(/^(tiny|containers)$/.test(name) ? `"${name}" is VM Station's own name: choose another.` : 'The name: 1 to 24 of a-z, 0-9 and - (not first).', true);
        return;
      }
      // one command: the server checks every setting before it makes anything, and makes the disk last
      let out = '';
      try {
        out = await vmsh([`vm create ${name}`, vmArg('mem', +v.mem || 512), `net=${v.net === '1' ? 'on' : 'off'}`]
          .concat(['kernel', 'initrd', 'cmdline'].filter(k => vmPath(v[k])).map(k => vmArg(k, vmPath(v[k]))), disk ? [`disk=${disk}`] : []).join(' '));
      } catch (e) { toast(e.message, true); return; }
      if (/^created '/m.test(out) && (!disk || /^making disk 1 /m.test(out))) toast(`${name} was created.${disk ? ' Its disk is written with zeros first: it can start when that is done.' : ''}`);
      else vmSay(out, /(?!)/);             // (what went wrong, in red)
      load();
    };
    const settings = async vm => {
      const v = await formDialog(`Settings of ${vm.name}`, [
        { name: 'mem', label: 'Memory (MiB)', type: 'number', value: vm.mem },
        { name: 'kernel', label: 'Linux kernel', value: vm.kernel },
        { name: 'initrd', label: 'Initrd', value: vm.initrd },
        { name: 'initrd2', label: 'Second initrd (appended)', value: vm.initrd2 },
        { name: 'cmdline', label: 'Kernel command line', value: vm.cmdline },
        { name: 'net', label: 'Network: bridged to the server\'s network card', type: 'checkbox', value: vm.net === '1' },
        { name: 'autostart', label: 'Start it when the server starts', type: 'checkbox', value: vm.autostart === '1' },
      ], 'Save');
      if (!v) return;
      const args = [];                     // (one vm set: all saved, or none)
      try {
        for (const k of ['mem', 'kernel', 'initrd', 'initrd2', 'cmdline']) if (String(v[k]) !== String(vm[k] || '')) args.push(vmArg(k, vmPath(v[k])));
      } catch (e) { toast(e.message, true); return; }
      for (const k of ['net', 'autostart']) if (v[k] !== vm[k]) args.push(`${k}=${v[k] === '1' ? 'on' : 'off'}`);
      if (args.length) await run(`vm set ${vm.name} ${args.join(' ')}`, /^saved$/m);
    };
    const disks = async vm => {
      const rows = [1, 2, 3].map(k => vm['disk' + k] ? h('tr', h('td', 'Disk ' + k), h('td', vm['disk' + k]),
        h('td', (+vm['disk' + k + '_mib'] || 0) + ' MiB' + (vm['disk' + k + '_ro'] === '1' ? ', read-only' : '')),
        h('td', h('button.btn', { type: 'button', onclick: async () => {
          if (await confirmBox(`Remove disk ${k} of ${vm.name}?`, 'A disk file in the VM\'s own folder is deleted with everything on it. A file elsewhere stays.', 'Remove', true)) await run(`vm disk ${vm.name} remove ${k}`, /^disk removed/m);
        } }, 'Remove'))) : null).filter(Boolean);
      const size = input('1024', { type: 'number', style: 'width:110px' });
      const r = await dialog(`Disks of ${vm.name}`, h('div', rows.length ? h('table.grid', h('tbody', rows)) : h('p', 'It has no disk.'),
        h('div.field', h('label', 'Add a disk (MiB)'), size, h('div.hint', '16 to 4095 (to 65536 when C: is exFAT). Written with zeros first.'))),
        [{ label: 'Close', value: false }, { label: 'Add disk', value: true, primary: true }]);
      if (r) await run(`vm disk ${vm.name} add ${+size.value || 0}`, /^making disk \d/m);
    };
    const del = async vm => {
      if (await confirmBox(`Delete ${vm.name}?`, `Its folder C:\\system\\vms\\${vm.name}\\ is deleted with its disks and everything on them.`, 'Delete', true)) await run(`vm delete ${vm.name}`, /^deleted '/m);
    };
    const draw = () => {
      main.innerHTML = '';
      main.append(h('h2', 'VM Station'), h('p.desc', 'Virtual machines: 64-bit Linux on a core of their own, with a serial console, disks on C: and a network card bridged to the server\'s.'));
      if (!kv) { main.appendChild(loading()); return; }
      if (kv.error) { main.appendChild(h('p.error', kv.error)); return; }
      const can = kv.svm === 'yes', cores = +kv.reserved_cores || 0;
      if (!can) main.appendChild(h('div.notice', h('b', 'Virtual machines cannot run on this server'), h('div.hint', kv.svm_text || ''),
        h('div.hint', 'In Proxmox: CPU type "host" and nested virtualization on (kvm_amd nested=1 on AMD, kvm_intel nested=1 on Intel).')));
      else if (!cores) main.appendChild(h('div.notice', h('b', 'No core is kept free for virtual machines'),
        h('div.hint', 'A VM runs on a core of its own. Keep one or more free (Control Panel > Hardware & Power > Processor), then restart the server.'),
        h('div.bar-actions', h('button.btn', { type: 'button', onclick: () => openApp('controlpanel', 'power') }, 'Processor settings'))));
      const list = vmList(kv);
      const bar = h('div.bar-actions', { style: 'justify-content:flex-start;margin:6px 0 12px' },
        h('button.btn.primary', { type: 'button', disabled: list.length >= (+kv.max || 4), onclick: create }, 'Create...'),
        h('button.btn', { type: 'button', onclick: load }, 'Refresh'),
        h('span.hint', { style: 'margin-left:8px' }, `${cores} core${cores === 1 ? '' : 's'} kept free${kv.free_core >= 0 && cores ? ', one available' : cores ? ', all in use' : ''} · ${fmtBytes((+kv.free_mib || 0) * 1048576)} memory available`));
      main.appendChild(bar);
      if (!list.length) { main.appendChild(h('div.empty', 'No virtual machine yet.')); return; }
      main.appendChild(h('table.grid', h('thead', h('tr', ['Name', 'State', 'Memory', 'Core', 'Disks', 'Network', 'Up', ''].map(t => h('th', t)))),
        h('tbody', list.map(vm => {
          const st = VM_STATE[vm.state] || ['', vm.state], on = vm.state === 'running' || vm.state === 'starting';
          const dsum = [1, 2, 3].filter(k => vm['disk' + k]).map(k => (+vm['disk' + k + '_mib'] || 0) + ' MiB').join(', ') || '-';
          // (a running VM, or one whose disk is being made, is not changed)
          const when = fn => () => on ? toast('Stop it first.', true) : vm.state === 'making-disk' ? toast('Wait until its disk is made.', true) : fn(vm);
          const btns = h('div.pkg-btns',
            on ? h('button.btn', { type: 'button', onclick: async () => {
              if (await confirmBox(`Stop ${vm.name}?`, 'It is turned off at once, like pulling the plug: shut it down from its console first when you can.', 'Stop', true)) await run(`vm stop ${vm.name}`, /^stopp(ed|ing)$/m);
            } }, 'Stop') : h('button.btn.primary', { type: 'button', disabled: !can || vm.state === 'making-disk', onclick: () => run(`vm start ${vm.name}`, /^starting '/m) }, 'Start'),
            h('button.btn', { type: 'button', onclick: () => openApp('vmconsole', vm.name) }, 'Console'),
            h('button.btn', { type: 'button', onclick: e => popupMenu(e.clientX, e.clientY, [
              { label: 'Settings...', run: when(settings) }, { label: 'Disks...', run: when(disks) }, { label: 'Delete...', run: when(del) },
            ]) }, 'More'));
          const why = vm.state === 'stopped' && vm.why ? h('div.hint', vm.why) : vm.state === 'making-disk' ? h('div.hint', `disk ${vm.disk_made_pct || 0} % written`) : null;
          return h('tr', h('td', h('b', vm.name), why), h('td', h('span.pill' + st[0], st[1])), h('td', vm.mem + ' MiB'),
            h('td', on ? vm.core : '-'), h('td', dsum), h('td', vm.net === '1' ? vm.mac : 'none'), h('td', on ? fmtUptime(+vm.uptime) : '-'), h('td', btns));
        }))));
    };
    draw();
    load();
    winEvery(w, 3000, load);
  },
};

// a VM's serial console (COM1): what it wrote, and a line to type into it
APPS.vmconsole = {
  title: 'VM console', icon: 'terminal', w: 860, h: 560, single: false, hidden: true,
  open(w, name) {
    name = String(name || '');
    w.setTitle(`Console: ${name}`);
    const pre = h('pre.term-out', { style: 'flex:1;margin:0;overflow:auto;white-space:pre-wrap;word-break:break-all' });
    const line = h('input.input', { type: 'text', spellcheck: 'false', autocomplete: 'off', placeholder: 'Type a line and press Enter', style: 'flex:1' });
    // 200 bytes a command (as hex: the command stays under 500 characters);
    // bytes, not characters, so none is cut in two; what did not fit in the
    // VM's input yet goes again
    const type = async s => {
      const b = new TextEncoder().encode(s);
      for (let i = 0, stuck = 0; i < b.length; ) {
        let out;
        try { out = await vmsh(`vm type ${name} ${Array.from(b.slice(i, i + 200), x => x.toString(16).padStart(2, '0')).join('')}`); }
        catch (e) { toast(e.message, true); return; }
        const m = /^typed=(\d+)/m.exec(out);
        if (!m) { vmSay(out, /(?!)/); return; }
        if (+m[1]) { i += +m[1]; stuck = 0; } else if (++stuck > 20) { toast('The VM does not read what is typed.', true); return; } else await sleep(250);
      }
      setTimeout(poll, 150);
    };
    line.addEventListener('keydown', e => { if (e.key === 'Enter') { type(line.value + '\r'); line.value = ''; e.preventDefault(); } });
    const keyBtn = (label, s) => h('button.btn', { type: 'button', onclick: () => { type(s); line.focus(); } }, label);
    w.body.appendChild(h('div', { style: 'display:flex;flex-direction:column;height:100%;padding:10px;box-sizing:border-box;gap:8px' }, pre,
      h('div', { style: 'display:flex;gap:6px' }, line, keyBtn('Tab', '\t'), keyBtn('Ctrl+C', '\x03'), keyBtn('Ctrl+D', '\x04'))));
    let pos = 0, busy = false, text = '';
    const poll = async () => {
      if (busy) return;
      busy = true;
      try {
        const out = await vmsh(`vm console ${name} ${pos}`), kv = vmKV(out);
        if (kv.pos !== undefined) {
          pos = +kv.pos;
          const add = (+kv.lost ? `\n[... ${kv.lost} bytes the server did not keep ...]\n` : '') + vmText(out);
          if (add) {
            const end = pre.scrollTop + pre.clientHeight >= pre.scrollHeight - 30;
            text = (text + add).slice(-200000);
            pre.textContent = text;
            if (end) pre.scrollTop = pre.scrollHeight;
          }
        }
      } catch (e) { /* the next poll tries again */ }
      busy = false;
    };
    poll();
    winEvery(w, 1000, poll);
    setTimeout(() => line.focus(), 50);
  },
};

// ------------------------------------------------------------ Container Manager
// Docker in a VM of VM Station called "containers" (Alpine Linux). The
// server downloads Alpine's netboot kernel and initramfs (pinned by SHA-256
// in the kernel: `vm containers`); the VM gets Docker itself. Requests go to
// the agent on the VM's second serial port: "ID COMMAND ARG..." (each ARG
// base64), answered "ID OUT <base64>" and "ID END <code>".
const b64e = s => btoa(unescape(encodeURIComponent(String(s))));
// (null: not base64; bytes that are not UTF-8 show as U+FFFD)
const b64d = s => { try { return new TextDecoder().decode(Uint8Array.from(atob(s), c => c.charCodeAt(0))); } catch (e) { return null; } };
const hexOf = s => Array.from(new TextEncoder().encode(s)).map(b => b.toString(16).padStart(2, '0')).join('');
const CT = { pos: -1, part: '', cut: false, waits: {}, seq: 0, ready: '', start: '', reading: false, installing: false };
// the agent's channel read from its start again (the VM started again or
// stopped): what waits for an answer gets none
function ctReset(why) {
  for (const id in CT.waits) CT.waits[id].done({ rc: -1, out: why });
  Object.assign(CT, { waits: {}, pos: -1, part: '', cut: false, ready: '', start: '' });
}
async function ctRead() {
  if (CT.reading) return;
  CT.reading = true;
  try {
    const out = await vmsh(`vm agent containers ${CT.pos < 0 ? 0 : CT.pos}`), kv = vmKV(out);
    if (kv.pos !== undefined && CT.pos >= 0 && kv.start !== CT.start) ctReset('The containers VM started again.');
    else if (kv.pos !== undefined) {
      let text = vmText(out);
      const first = CT.pos < 0;
      CT.pos = +kv.pos; CT.start = kv.start;
      // bytes the server did not keep: the line they were in is not whole
      // (without this its two ends made one line: a corrupted answer)
      if (+kv.lost) { CT.part = ''; CT.cut = true; }
      if (CT.cut) { const i = text.indexOf('\n'); text = i < 0 ? '' : text.slice(i + 1); CT.cut = i < 0; }
      const lines = (CT.part + text).split('\n');
      CT.part = lines.pop();
      if (CT.part.length > 1 << 20) { CT.part = ''; CT.cut = true; }   // (a line without end: not kept)
      for (const l of lines) {
        const m = /^(\d+) (READY|OUT|END) ?(.*)$/.exec(l.trim());
        if (!m) continue;
        if (m[2] === 'READY') { CT.ready = m[3] || '?'; continue; }
        if (first) continue;                             // answers to requests of an earlier page
        const w = CT.waits[m[1]];
        if (!w) continue;
        if (m[2] === 'OUT') w.out = b64d(m[3]);
        else { delete CT.waits[m[1]]; w.done(typeof w.out === 'string' ? { rc: +m[3], out: w.out } : { rc: -1, out: 'The answer was lost on the way (too long?): try again.' }); }
      }
    }
  } catch (e) { /* the next read tries again */ }
  CT.reading = false;
}
// a request as the agent's line: "ID COMMAND ARG..." (each ARG base64, '-'
// an empty one) and the command that types it (500 characters at most)
function ctLine(id, cmd, args) {
  return `vm agenttype containers ${hexOf([id, cmd].concat((args || []).map(a => a === '' ? '-' : b64e(a))).join(' ') + '\n')}`;
}
const CT_LONG = 'Too long for the VM\'s agent: the name, image, ports and variable together must be shorter (about 150 characters).';
// one request to the agent; {rc, out} (rc -1: no answer in time, or it could not be sent)
async function ctAsk(cmd, args, timeoutMs) {
  const id = String(Date.now() % 100000000 * 10 + (++CT.seq % 10)), line = ctLine(id, cmd, args);
  if (line.length > 500) return { rc: -1, out: CT_LONG };
  const p = new Promise(done => { CT.waits[id] = { done, out: null }; });
  let out;
  try { out = await vmsh(line); } catch (e) { delete CT.waits[id]; return { rc: -1, out: e.message }; }
  if (!/^typed=/m.test(out)) { delete CT.waits[id]; return { rc: -1, out: out.trim() }; }
  const end = Date.now() + (timeoutMs || 60000);
  let res = null;
  p.then(r => { res = r; });
  while (!res && Date.now() < end) { await ctRead(); if (!res) await sleep(600); }
  if (!res) { delete CT.waits[id]; return { rc: -1, out: 'no answer from the containers VM in time' }; }
  return res;
}

APPS.containers = {
  title: 'Container Manager', icon: 'containers', w: 1000, h: 660, help: true, hidden: true, keywords: 'docker container image',
  open(w) {
    const main = h('div.main');
    w.body.appendChild(main);
    let st = null, vm = {}, tab = 'containers', rows = [], images = [], info = {}, busy = '';
    const say = (msg, bad) => { busy = msg || ''; draw(); if (msg && bad !== undefined) toast(msg, bad); };
    const status = async () => {
      try {
        st = vmKV(await vmsh('vm containers'));
        vm = st.vm === 'yes' ? vmKV(await vmsh('vm show containers')) : {};
        if (vm.state === 'running') { await ctRead(); if (CT.ready && !info.docker) await refresh(); }
        else { ctReset('The containers VM is not running.'); info = {}; }   // (a start from anywhere is then read from its first line)
      } catch (e) { st = { error: e.message }; }
      draw();
    };
    // a `vm` command of a button: its answer as a toast
    const vmDo = async (line, ok) => { try { vmSay(await vmsh(line), ok); } catch (e) { toast(e.message, true); } };
    const refresh = async () => {
      const i = await ctAsk('info', [], 30000);
      if (i.rc === 0) info = vmKV(i.out);
      const p = await ctAsk('ps', [], 30000);
      rows = p.rc === 0 ? p.out.split('\n').filter(Boolean).map(l => l.split('|')) : [];
      const im = await ctAsk('images', [], 30000);
      images = im.rc === 0 ? im.out.split('\n').filter(Boolean).map(l => l.split('|')) : [];
      draw();
    };
    const waitProgram = async (pid, ms) => {       // a program `run` started: until it is gone from ps (false: still there after ms)
      for (const end = Date.now() + ms; Date.now() < end; await sleep(2000)) if (!new RegExp('^\\s*' + pid + '\\s', 'm').test(await vmsh('ps'))) return true;
      return false;
    };
    // Alpine's two files with the server's fetch, one at a time (two would
    // write the same file: one another page started is waited for), each
    // stopped after 20 minutes; fetch refuses an answer that is not 2xx or
    // bigger than the file SmolOS knows, and puts the file in place only whole
    const download = async () => {
      for (const k of ['kernel', 'initrd']) {
        const file = st[k + '_url'].split('/').pop();
        for (let mine = false; st[k] !== 'ok'; ) {
          if (mine) throw new Error(`${file} is not the file expected (${st[k]}): check the server's internet access (Log Center shows what fetch said).`);
          let pid = (/^\s*(\d+)\s+fetch\s/m.exec(await vmsh('ps')) || [])[1];
          if (pid) say('Waiting for a download that runs already...');
          else {
            say(`Downloading ${file} from the Alpine mirror...`);
            const out = await vmsh(`run fetch ${st[k + '_url']} ${st[k + '_path']} max=${st[k + '_size']}`);
            if (!(pid = (/pid (\d+)/.exec(out) || [])[1])) throw new Error('Could not start the download: ' + out.trim());
            mine = true;
          }
          if (!(await waitProgram(pid, 20 * 60000))) {
            await vmsh(`kill ${pid}`);
            throw new Error(`The download of ${file} took more than 20 minutes and was stopped: check the server's internet access.`);
          }
          st = vmKV(await vmsh('vm containers'));
        }
      }
    };
    // Install (mem and disk), or only the files again (none)
    const install = async (mem, disk) => {
      if (CT.installing) return;
      CT.installing = true;
      try {
        await download();
        if (mem) {
          say('Creating the virtual machine and its data disk...');
          if (!vmSay(await vmsh(`vm containers create mem=${mem} disk=${disk}`), /^created 'containers'/m)) return;
          for (let i = 0; i < 3600; i++) {
            vm = vmKV(await vmsh('vm show containers'));
            if (vm.state !== 'making-disk') break;
            say(`Writing the data disk: ${vm.disk_made_pct || 0} %...`);
            await sleep(2000);
          }
          say('Starting it...');
          vmSay(await vmsh('vm start containers'), /^starting '/m);
        } else toast('Alpine\'s files are downloaded and checked.');
      } catch (e) { toast(e.message, true); }
      finally { CT.installing = false; busy = ''; status(); }
    };
    const act = async (label, cmd, args, timeout) => {
      say(label + '...');
      let r;
      try { r = await ctAsk(cmd, args, timeout); } catch (e) { r = { rc: -1, out: e.message }; }
      busy = '';
      if (r.rc !== 0) toast((r.out || 'failed').split('\n').slice(-2).join(' ').slice(0, 300) || label + ' failed', true);
      else toast(label + ': done.');
      await refresh();
      return r;
    };
    const logs = async name => {
      const r = await ctAsk('logs', [name], 60000);
      dialog(`Logs of ${name}`, h('pre.term-out', { style: 'max-height:60vh;overflow:auto;white-space:pre-wrap;margin:0' }, r.out || '(nothing)'), [{ label: 'Close', value: true, primary: true }]);
    };
    const runDlg = async () => {
      const v = await formDialog('Run a container', [
        { name: 'image', label: 'Image', value: 'nginx:alpine', hint: 'From Docker Hub unless it names another registry. It is pulled first when not here.' },
        { name: 'name', label: 'Name', value: 'web' },
        { name: 'hport', label: 'Port on the VM (optional)', value: '8080' },
        { name: 'cport', label: 'Port in the container', value: '80' },
        { name: 'env', label: 'Variable (optional)', value: '', hint: 'NAME=value' },
      ], 'Run', 'The container starts again with the VM, until you stop it.');
      if (!v) return;
      const ports = v.hport && v.cport ? `${v.hport.trim()}:${v.cport.trim()}` : '';
      if (ctLine('0000000000', 'run', [v.name.trim(), v.image.trim(), ports, v.env.trim()]).length > 500) { toast(CT_LONG, true); return; }   // (before a pull)
      if (!images.some(i => i[0] === v.image.trim() || i[0] === v.image.trim() + ':latest')) {
        const p = await act(`Pulling ${v.image}`, 'pull', [v.image.trim()], 1800000);
        if (p.rc !== 0) return;
      }
      await act(`Starting ${v.name}`, 'run', [v.name.trim(), v.image.trim(), ports, v.env.trim()], 300000);
    };
    const pullDlg = async () => {
      const v = await formDialog('Pull an image', [{ name: 'image', label: 'Image', value: 'alpine:latest' }], 'Pull');
      if (v && v.image.trim()) await act(`Pulling ${v.image}`, 'pull', [v.image.trim()], 1800000);
    };
    const draw = () => {
      main.innerHTML = '';
      main.append(h('h2', 'Container Manager'), h('p.desc', 'Docker containers, in a virtual machine of VM Station that runs Alpine Linux.'));
      if (!st) { main.appendChild(loading()); return; }
      if (st.error) { main.appendChild(h('p.error', st.error)); return; }
      if (busy) main.appendChild(h('div.notice', h('span.spin'), ' ', busy));
      if (st.vm !== 'yes') {
        const mem = input('1024', { type: 'number', style: 'width:110px' }), disk = input('4000', { type: 'number', style: 'width:110px' });
        main.append(section('Install',
          h('p', 'Container Manager runs Docker in a virtual machine of its own (VM Station): it needs a core kept free for virtual machines, a processor with AMD-V or Intel VT-x, and the internet.'),
          h('p.hint', 'Install downloads Alpine Linux 3.24.2\'s netboot kernel and initramfs (about 22 MB) and checks them against the SHA-256 SmolOS knows, then makes the VM and its data disk (written with zeros first: that takes a while). The VM downloads Alpine\'s kernel modules (about 22 MB) at every start, and Docker with what it needs (about 95 MB) at its first start; later starts take Docker from the data disk.'),
          setrow('Memory (MiB)', 'Docker and your containers share it.', mem),
          setrow('Data disk (MiB)', 'Images and containers live here. At most 4095 on a FAT32 C:, 65536 on exFAT.', disk),
          h('div.bar-actions', h('button.btn.primary', { type: 'button', disabled: !!busy || CT.installing, onclick: () => install(+mem.value || 1024, +disk.value || 4000) }, 'Install'))));
        return;
      }
      const s = VM_STATE[vm.state] || ['', vm.state];
      const head = h('div.bar-actions', { style: 'justify-content:flex-start;margin:0 0 12px;gap:8px;align-items:center' },
        h('span.pill' + s[0], s[1]),
        vm.state === 'running' ? (CT.ready === '?' && !info.docker
          ? h('span.hint.warn', 'Docker did not start. Open the Console to see why (its first start needs the internet).')
          : h('span.hint', CT.ready ? `Docker ${info.docker || CT.ready}${info.ip ? ' · ' + info.ip : ''}${info.free_kib ? ' · ' + fmtBytes(info.free_kib * 1024) + ' free on its disk' : ''}` : 'Starting Docker... the first start downloads it (a few minutes).')) : null,
        h('span', { style: 'flex:1' }),
        vm.state === 'stopped' ? h('button.btn.primary', { type: 'button', onclick: async () => { await vmDo('vm start containers', /^starting '/m); ctReset(''); status(); } }, 'Start') : null,
        h('button.btn', { type: 'button', onclick: () => openApp('vmconsole', 'containers') }, 'Console'),
        vm.state === 'running' ? h('button.btn', { type: 'button', onclick: refresh }, 'Refresh') : null,
        vm.state === 'running' ? h('button.btn', { type: 'button', onclick: async () => {
          if (await confirmBox('Shut down Container Manager?', 'Docker stops the containers and the VM turns itself off. The containers set to run start again with the VM.', 'Shut down')) {
            await vmDo('vm shutdown containers', /^shutting down/m); ctReset('Container Manager was shut down.'); info = {}; status();
          }
        } }, 'Shut down') : null);
      main.appendChild(head);
      if (st.kernel !== 'ok' || st.initrd !== 'ok') main.appendChild(h('div.notice', h('b', 'Alpine\'s files are missing or not the ones SmolOS knows: the VM cannot start.'),
        h('div.bar-actions', h('button.btn', { type: 'button', disabled: !!busy || CT.installing, onclick: () => install() }, 'Download again'))));
      if (!vm.disk1) main.appendChild(h('p.hint.warn', 'This VM has no data disk: Docker keeps images and containers in memory, and they are lost when it stops. Give it one in VM Station (More > Disks...).'));
      if (vm.state === 'stopped' && vm.why) main.appendChild(h('p.hint', 'Stopped: ' + vm.why));
      if (vm.state !== 'running' || !CT.ready) return;
      const tabs = h('div.tabs', ['containers', 'images'].map(t => h('button.tab' + (tab === t ? '.on' : ''), { type: 'button', onclick: () => { tab = t; draw(); } }, t === 'containers' ? 'Containers' : 'Images')));
      main.appendChild(tabs);
      if (tab === 'containers') {
        main.appendChild(h('div.bar-actions', { style: 'justify-content:flex-start;margin:10px 0' }, h('button.btn.primary', { type: 'button', onclick: runDlg }, 'Run a container...')));
        if (!rows.length) { main.appendChild(h('div.empty', 'No container yet.')); return; }
        main.appendChild(h('table.grid', h('thead', h('tr', ['Name', 'Image', 'State', 'Ports', ''].map(t => h('th', t)))),
          h('tbody', rows.map(r => {
            const [, name, image, state, status2, ports] = r, up = state === 'running';
            return h('tr', h('td', h('b', name)), h('td', image), h('td', h('span.pill' + (up ? '.green' : ''), status2 || state)), h('td', ports || '-'),
              h('td', h('div.pkg-btns',
                h('button.btn', { type: 'button', onclick: () => act(up ? `Stopping ${name}` : `Starting ${name}`, up ? 'stop' : 'start', [name], 120000) }, up ? 'Stop' : 'Start'),
                h('button.btn', { type: 'button', onclick: () => logs(name) }, 'Logs'),
                h('button.btn', { type: 'button', onclick: async () => { if (await confirmBox(`Remove ${name}?`, 'The container and what it wrote are deleted (the image stays).', 'Remove', true)) act(`Removing ${name}`, 'rm', [name], 120000); } }, 'Remove'))));
          }))));
      } else {
        main.appendChild(h('div.bar-actions', { style: 'justify-content:flex-start;margin:10px 0' }, h('button.btn.primary', { type: 'button', onclick: pullDlg }, 'Pull an image...')));
        if (!images.length) { main.appendChild(h('div.empty', 'No image yet.')); return; }
        main.appendChild(h('table.grid', h('thead', h('tr', ['Image', 'ID', 'Size', ''].map(t => h('th', t)))),
          h('tbody', images.map(i => h('tr', h('td', h('b', i[0])), h('td', (i[1] || '').replace('sha256:', '').slice(0, 12)), h('td', i[2] || ''),
            h('td', h('button.btn', { type: 'button', onclick: async () => { if (await confirmBox(`Remove the image ${i[0]}?`, 'Containers made from it must be removed first.', 'Remove', true)) act(`Removing ${i[0]}`, 'rmi', [i[0]], 120000); } }, 'Remove')))))));
      }
    };
    draw();
    status();
    winEvery(w, 5000, () => { if (!busy) status(); });
  },
};

// ------------------------------------------------------------ Storage Manager
APPS.storage = {
  title: 'Storage Manager', icon: 'storage', w: 860, h: 600, help: true, keywords: 'disk volume space exfat sata cache',
  open(w) {
    const main = h('div.main');
    w.body.appendChild(main);
    let st = null, busy = false;
    const load = async () => { try { st = await api('settings'); } catch (e) { st = {}; } if (S.info) draw(S.info); };
    // one change through the server (the settings page's volume/disk/cache sections); the page again after
    const act = async (fields, okMsg) => {
      if (busy) return;
      busy = true;
      try { const r = await api('settings', fields); toast(okMsg || (r && r.message) || 'Done.'); }
      catch (e) { toast(e.message, true); }
      busy = false;
      await load();
    };
    // v5.5: "Expand C:" after the virtual disk was made bigger (done at the next start)
    const expand = async d => {
      const ok = await confirmBox('Expand volume C:?', h('div',
        h('p', `At the next restart C: grows from ${fmtBytes(+d.c_bytes)} to ${fmtBytes(+d.grow_to)}: every file is copied to the end of the disk, C: is made again over the whole disk and the files are written back and compared.`),
        h('p.hint.warn', 'Take a snapshot of this virtual machine first (Proxmox: Snapshots > Take Snapshot). The restart takes a little longer: about a second for every 10 MB of files.'),
        h('p.hint', 'If the power fails meanwhile, the next start finishes the job from the copy.')), 'Expand at the next restart');
      if (ok) act({ section: 'disk', op: 'grow' }, 'C: grows at the next restart.');
    };
    // v5.7: "Convert C: to exFAT" (the same way: a copy at the end of the disk)
    const convert = async d => {
      const ok = await confirmBox('Convert volume C: to exFAT?', h('div',
        h('p', 'At the next restart every file on C: is copied to the end of the disk, C: is formatted again as exFAT (over the whole disk) and the files are written back and compared.'),
        h('p', 'exFAT holds files bigger than 4 GiB and is what new servers use. Windows, macOS and Linux read it too.'),
        h('p.hint.warn', 'Take a snapshot of this virtual machine first (Proxmox: Snapshots > Take Snapshot).'),
        h('p.hint', 'If the power fails meanwhile, the next start finishes the job from the copy.')), 'Convert at the next restart');
      if (ok) act({ section: 'disk', op: 'convert' }, 'C: becomes exFAT at the next restart.');
    };
    const makeVol = async disk => {
      const v = await formDialog(`New volume on ${disk.name}`, [
        { name: 'name', label: 'Name', value: 'Data', hint: '1 to 11 letters, digits, - or _. It appears as C:\\Volumes\\<name>.' },
        { name: 'fs', label: 'File system', type: 'select', value: 'exfat', options: [['exfat', 'exFAT (recommended: big files; Windows, macOS and Linux read it)'], ['fat32', 'FAT32 (older systems; files under 4 GiB)']] },
      ], 'Create', `Everything on ${disk.name} (${fmtBytes(+disk.bytes)}, ${disk.model || 'a disk'}) is erased: it gets one partition over the whole disk.`);
      if (!v) return;
      if (!/^[A-Za-z0-9_-]{1,11}$/.test(v.name)) { toast('A volume\'s name: 1 to 11 letters, digits, - or _.', true); return; }
      act({ section: 'volume', op: 'create', disk: disk.name, name: v.name, fs: v.fs });
    };
    const eject = async vol => {
      if (await confirmBox(`Eject ${vol.name}?`, `C:\\Volumes\\${vol.name} goes away until it is mounted again (or the server restarts). Its files stay on the disk; the disk can be taken off the virtual machine afterwards.`, 'Eject'))
        act({ section: 'volume', op: 'eject', name: vol.name });
    };
    const rename = async vol => {
      const v = await formDialog(`Rename ${vol.name}`, [{ name: 'new', label: 'New name', value: vol.name, hint: '1 to 11 letters, digits, - or _.' }], 'Rename');
      if (v && v.new !== vol.name) act({ section: 'volume', op: 'rename', name: vol.name, new: v.new });
    };
    const check = async vol => {
      let r;
      try { r = await api('settings', { section: 'volume', op: 'check', name: vol.name === 'C:' ? 'C:' : vol.name }); }
      catch (e) { toast(e.message, true); return; }
      const text = (r && r.message) || '';
      if (/^clean/.test(text)) { toast(`${vol.name}: no problems.`); return; }
      const fix = await dialog(`Check ${vol.name}`, h('div', h('pre.mono', text)), [{ label: 'Close', value: false }, { label: 'Repair', value: true, primary: true }]);
      if (fix) act({ section: 'volume', op: 'check', name: vol.name, repair: '1' });
    };
    const erase = async disk => {
      if (await confirmBox(`Erase ${disk.name}?`, `The partition table and the start of ${disk.name} are cleared: the volume on it (${disk.found}) and every file in it are lost for good.`, 'Erase', true))
        act({ section: 'volume', op: 'erase', disk: disk.name });
    };
    const btn = (label, fn, cls) => h('button.btn' + (cls || ''), { type: 'button', onclick: fn }, label);
    const draw = i => {
      const used = i.vol_total - i.vol_free, pct = i.vol_total ? Math.round(used * 100 / i.vol_total) : 0;
      const d = (st && st.disk) || {}, vols = ((st && st.vol) || {}).volumes || [], disks = ((st && st.vol) || {}).disks || [];
      const cache = (st && st.cache) || {};
      main.innerHTML = '';
      if (i.ramdisk) {             // no disk: C: is in memory
        main.append(h('h2', 'Storage Manager'), h('p.desc', 'The disks and volumes of this server.'),
          section('Volume C:', h('div.vol-big', svg(icon('storage', 'icon')), h('div', h('b', 'Volume C:  ·  in memory'),
              h('div.hint', h('span.pill.orange', 'Not kept'), '  Lost when the server restarts.'))),
            meter('Used', pct, `${fmtBytes(used)} of ${fmtBytes(i.vol_total)} (${pct} %)`), noDiskNotice()),
          section('Disks', h('p', 'No disk was found.'),
            h('p.hint', 'SmolOS Server uses IDE and SATA disks (the i440fx (pc) and q35 machines). Disks on SCSI or VirtIO Block controllers are not seen.')));
        return;
      }
      const fs = d.fs || (i.volc || {}).fs || 'FAT32';
      let growBox = '', convBox = '';
      if (d.grow_pending === '1') {
        growBox = h('div.notice', h('b', 'C: grows at the next restart'), h('div.hint', `It will use the whole disk (${fmtBytes(+d.grow_to)}).`),
          h('div.bar-actions', btn('Cancel', () => act({ section: 'disk', op: 'cancel' }, 'C: will not be grown.')), btn('Restart now', () => power('restart'), '.primary')));
      } else if (d.grow_possible === '1' && d.convert_pending !== '1') {
        growBox = h('div.notice', h('b', `${fmtBytes(+d.after_c)} of the disk is not used`), h('div.hint', 'The virtual disk was made bigger. C: can be expanded to use all of it.'),
          h('div.bar-actions', btn('Expand C:...', () => expand(d), '.primary')));
      }
      if (d.convert_pending === '1') {
        convBox = h('div.notice', h('b', 'C: becomes exFAT at the next restart'), h('div.hint', 'Its files are copied, C: is formatted as exFAT over the whole disk, and the files come back.'),
          h('div.bar-actions', btn('Cancel', () => act({ section: 'disk', op: 'unconvert' }, 'C: stays FAT32.')), btn('Restart now', () => power('restart'), '.primary')));
      } else if (fs === 'FAT32') {
        convBox = d.convert_possible === '1'
          ? h('div.notice', h('b', 'C: is FAT32'), h('div.hint', 'exFAT holds files bigger than 4 GiB and is what new servers use. C: can be converted at the next restart.'),
            h('div.bar-actions', btn('Convert to exFAT...', () => convert(d), '.primary')))
          : h('p.hint', 'C: is FAT32. To convert it to exFAT, make the virtual disk at least 64 MiB bigger first (Proxmox: Hardware > Hard Disk > Disk Action > Resize), restart, then convert here.');
      }
      const sysd = disks.find(x => x.system === '1') || {};
      main.append(h('h2', 'Storage Manager'), h('p.desc', 'The disks and volumes of this server.'),
        section('Volume C:', h('div.vol-big', svg(icon('storage', 'icon')), h('div', h('b', `Volume C:  ·  ${fs}`), h('div.hint', h('span.pill.green', 'Healthy'), `  The system and all files, on ${sysd.name || 'the disk'} (${d.bus || (i.volc || {}).bus || ''}).`))),
          meter('Used', pct, `${fmtBytes(used)} of ${fmtBytes(i.vol_total)} (${pct} %)`),
          kvTable([['Capacity', fmtBytes(i.vol_total)], ['Used', fmtBytes(used)], ['Free', fmtBytes(i.vol_free)], ['File system', fs]]), growBox, convBox,
          fs === 'exFAT' ? h('div.bar-actions', { style: 'justify-content:flex-start' }, btn('Check C:...', () => check({ name: 'C:' }))) : ''));
      // the other volumes
      const others = vols.filter(v => v.name !== 'C:');
      main.appendChild(section('Volumes', others.length
        ? h('table.grid', h('thead', h('tr', ['Name', 'File system', 'Disk', 'Size', 'Free', ''].map(t => h('th', t)))),
            h('tbody', others.map(v => h('tr', h('td', h('b', v.name), h('div.hint', v.path)), h('td', v.fs), h('td', v.disk + (v.part === '0' ? ' (whole disk)' : '')),
              h('td', fmtBytes(+v.total)), h('td', fmtBytes(+v.free)),
              h('td', h('div.pkg-btns', btn('Open', () => openApp('files', '/Volumes/' + v.name)), btn('Eject', () => eject(v)),
                v.fs === 'exFAT' ? btn('Rename', () => rename(v)) : '', v.fs === 'exFAT' ? btn('Check', () => check(v)) : ''))))))
        : h('p.hint', 'No other volume. Add a disk to the virtual machine (Proxmox: Hardware > Add > Hard Disk, bus SATA or IDE), restart the server, then create a volume on it below.')));
      // every disk
      main.appendChild(section('Disks', h('table.grid', h('thead', h('tr', ['Disk', 'Connected', 'Size', 'Model', 'Holds', ''].map(t => h('th', t)))),
        h('tbody', disks.map(x => {
          const holds = x.system === '1' ? 'SmolOS and volume C:' : x.volume !== '-' ? `Volume ${x.volume}` : x.found !== '-' ? `A ${x.found} volume (ejected)` : 'Nothing (empty)';
          const acts = x.system === '1' || x.volume !== '-' ? '' : x.found !== '-'
            ? h('div.pkg-btns', btn('Mount', () => act({ section: 'volume', op: 'mount', disk: x.name })), btn('Erase...', () => erase(x)))
            : h('div.pkg-btns', btn('Create volume...', () => makeVol(x), '.primary'));
          return h('tr', h('td', h('b', x.name)), h('td', `${x.bus} ${String(x.where || '').replace(/-/g, ' ')}`), h('td', fmtBytes(+x.bytes)), h('td', x.model || '-'), h('td', holds), h('td', acts));
        })))));
      // the memory cache
      const wOn = cache.write === 'on';
      main.appendChild(section('Memory cache',
        kvTable([['Disk cache', cache.on === '1' ? `${fmtBytes(+cache.bytes)} of files read recently (at most ${fmtBytes(+cache.max_bytes)}; given back when programs need memory)` : 'Off'],
          ['Read from the cache', `${cache.hit_percent || 0} %`],
          ['Write cache', wOn ? `On: exFAT volumes' writes wait in memory for at most 5 seconds (${fmtBytes(+cache.held_bytes || 0)} waiting now)` : 'Off: every write goes to the disk at once']]),
        h('div.bar-actions', { style: 'justify-content:flex-start' }, btn(wOn ? 'Turn the write cache off' : 'Turn the write cache on', () => act({ section: 'cache', write: wOn ? 'off' : 'on' }))),
        h('p.hint', 'With the write cache on, files are written in order (their data, then the file system) and everything waiting is written before a shutdown, a restart or a backup. A power cut can lose the last few seconds of writes, never the volume. FAT32 volumes are always written at once.')));
    };
    w.onInfo = draw;
    main.appendChild(loading());
    load();
  },
};

// ------------------------------------------------------------ Help
const HELP = {
  controlpanel: ['Control Panel', 'Every setting of the server: accounts (User & Group), file sharing (File Services), SSH (Terminal & SSH), the network, the web admin itself (Login Portal), the clock (Regional Options), the screen and power (Hardware & Power), updates and a copy of the settings (Update & Restore), the web site (Web Station). Info Center shows what the server is and how it is doing.'],
  files: ['File Station', 'Browse the whole disk, as the account you signed in with. Upload with the Upload button or by dropping files on the list (large files are streamed). Double-click a folder to open it, a file to download it. Action (or a right click) copies, moves, renames and deletes.'],
  terminal: ['Terminal', 'The SmolOS Terminal\'s commands, run on the server as you: ls, cd, cat, cp, mv, rm, mkdir, ps, kill, netstat, services, net, users, date, timezone, log, shutdown... Type help for the list. Up and Down go through what you typed.'],
  resmon: ['Resource Monitor', 'CPU, memory, network and disk use of the last ten minutes, the running programs and the network connections.'],
  logs: ['Log Center', 'Everything the server reports: sign-ins, services starting and stopping, network changes, errors. The log is kept on the disk (C:\\system\\logs\\system.log) and shown here from earlier starts too. Filter by source or search.'],
  packages: ['Package Center', 'The built-in services. Run starts a service now and at every start; Stop ends it. Settings opens its page in Control Panel. Nothing answers the network unless you run it. VM Station (under Virtualization) opens from here.'],
  containers: ['Container Manager', 'Docker containers in a virtual machine of VM Station called containers (Alpine Linux 3.24.2). Install downloads Alpine\'s netboot kernel and initramfs, checks their SHA-256, makes the VM with a data disk and starts it; the VM downloads Docker at its first start. Run pulls an image when needed and starts a container with a port on the VM\'s own address (shown at the top) and one variable. Containers start again with the VM. Console shows the VM\'s screen (sign in as root). Needs what VM Station needs, and the internet.'],
  vmstation: ['VM Station', 'Virtual machines that run a 64-bit Linux kernel (a bzImage and its initrd: no BIOS, no installer CD), each on a core kept free for virtual machines (Control Panel > Hardware & Power > Processor). Upload the kernel with File Station, then Create. Console shows the VM\'s serial port (COM1) and types into it. Stop turns it off at once: shut it down from its console first. The server needs a processor with AMD-V or Intel VT-x (in Proxmox: CPU type "host" and nested virtualization on). Each VM\'s files are in C:\\system\\vms\\NAME\\.'],
  storage: ['Storage Manager', 'The disks and volumes of the server. Volume C: holds SmolOS and all files; after the virtual disk was made bigger, Expand C: makes it use all of it, and Convert to exFAT turns a FAT32 C: into exFAT (both at the next restart; a new server does both by itself at its first start). Every other disk (IDE or SATA) can hold a volume, which appears as C:\\Volumes\\<name>: Create volume erases an empty disk and formats it exFAT (or FAT32); Eject takes a volume away so the disk can be removed; Mount brings it back; Check looks an exFAT volume over and repairs it. The memory cache keeps recently read files in memory, and with the write cache on, exFAT volumes\' writes wait there for a few seconds.'],
  security: ['Security', 'The web admin uses HTTPS with a certificate the server made for itself: your browser warns once. Compare the fingerprint (Control Panel > Security) with the one your browser shows. Only Administrators can sign in; after failed attempts the address waits.'],
};
APPS.help = {
  title: 'Help', icon: 'help', w: 760, h: 540, keywords: 'help manual',
  open(w, topic) {
    const side = h('div.side'), main = h('div.main.helptext');
    w.body.append(side, main);
    const show = id => {
      $$('button', side).forEach(b => b.classList.toggle('on', b.dataset.id === id));
      const t = HELP[id] || HELP.controlpanel;
      main.innerHTML = '';
      main.append(h('h2', t[0]), h('p', t[1]));
      if (id === 'controlpanel') main.append(h('h3', 'Getting started'), h('ol', h('li', 'Create accounts for the people who use the server (Control Panel > User & Group).'),
        h('li', 'Start the services they need (Package Center).'), h('li', 'Give each account a sharing password if it uses file sharing.'), h('li', 'Keep a copy of the settings (Control Panel > Update & Restore > Export).')));
    };
    Object.keys(HELP).forEach(id => side.appendChild(h('button', { type: 'button', 'data-id': id, onclick: () => show(id) }, svg(icon(APPS[id] ? APPS[id].icon : 'security', 'icon')), HELP[id][0])));
    w.onArg = id => show(id);
    show(topic || 'controlpanel');
  },
};
