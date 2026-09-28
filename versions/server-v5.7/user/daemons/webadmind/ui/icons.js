// SmolOS Server — app icons: a coloured rounded square with a white glyph,
// all drawn here (SVG), nothing copied from anywhere.
'use strict';
const ICON_BG = {
  logo: ['#1a8cff', '#0a5fc2'], controlpanel: ['#5b7fa6', '#3d5f86'], packages: ['#ff9f2e', '#e8741a'],
  files: ['#2e9bff', '#1466d6'], terminal: ['#3a4756', '#1d2733'], resmon: ['#2fbf71', '#16955a'],
  logs: ['#16b3c2', '#0b8794'], storage: ['#8b6cf0', '#6546d6'], help: ['#3f8cff', '#2563eb'],
  info: ['#4b8fe0', '#2f6fc0'], users: ['#3b82f6', '#1d5fd6'], network: ['#12a8a0', '#0a7f79'],
  ssh: ['#445466', '#27313d'], web: ['#6a5cf0', '#4a3bd4'], smb: ['#f5a524', '#dd7f0e'],
  time: ['#18a2d6', '#0b7fb0'], power: ['#ef5350', '#c62828'], update: ['#22b573', '#138a55'],
  login: ['#2f80ed', '#1c5fc0'], security: ['#1f9d6b', '#12764f'], folder: ['#ffc53d', '#f0a500'],
  file: ['#ffffff', '#e8edf3'], notify: ['#7c8ea4', '#5a6b80'], vm: ['#4f6bed', '#3346c4'], containers: ['#1d91e0', '#0c6fb8'],
};
const GLYPH = {
  logo: '<path d="M31 16.5c-1.6-1.6-4-2.5-7-2.5-4.8 0-8 2.4-8 6 0 3.9 3.4 5 7.2 5.9 3.2.8 4.4 1.3 4.4 2.8 0 1.5-1.6 2.4-4 2.4-2.6 0-4.6-1-6-2.6l-2.9 3c1.9 2.2 5 3.5 8.8 3.5 5.2 0 8.5-2.5 8.5-6.3 0-4.1-3.6-5.2-7.6-6.1-2.9-.7-4-1.2-4-2.6 0-1.3 1.3-2.1 3.4-2.1 2 0 3.6.7 4.8 1.9z" fill="#fff"/>',
  controlpanel: '<circle cx="24" cy="24" r="5.5" fill="none" stroke="#fff" stroke-width="3"/><path d="M24 11v5M24 32v5M11 24h5M32 24h5M14.8 14.8l3.5 3.5M29.7 29.7l3.5 3.5M14.8 33.2l3.5-3.5M29.7 18.3l3.5-3.5" stroke="#fff" stroke-width="3" stroke-linecap="round"/>',
  packages: '<path d="M24 11l12 6v14l-12 6-12-6V17z" fill="none" stroke="#fff" stroke-width="2.6" stroke-linejoin="round"/><path d="M12 17l12 6 12-6M24 23v14" fill="none" stroke="#fff" stroke-width="2.6" stroke-linejoin="round"/><path d="M18 14l12 6" stroke="#fff" stroke-width="2" opacity=".7"/>',
  files: '<path d="M11 16a2 2 0 012-2h7l3 3h12a2 2 0 012 2v14a2 2 0 01-2 2H13a2 2 0 01-2-2z" fill="#fff"/><path d="M11 21h26" stroke="#1466d6" stroke-width="1.6" opacity=".5"/>',
  terminal: '<rect x="10" y="13" width="28" height="22" rx="3" fill="none" stroke="#fff" stroke-width="2.4"/><path d="M15 20l5 4-5 4M23 29h9" stroke="#7ee2a8" stroke-width="2.6" stroke-linecap="round" stroke-linejoin="round" fill="none"/>',
  resmon: '<path d="M10 30h6l3-9 5 15 4-12 3 6h7" fill="none" stroke="#fff" stroke-width="2.8" stroke-linecap="round" stroke-linejoin="round"/>',
  logs: '<rect x="13" y="10" width="22" height="28" rx="3" fill="#fff"/><path d="M17 17h14M17 22h14M17 27h10M17 32h12" stroke="#0b8794" stroke-width="2" stroke-linecap="round"/>',
  storage: '<ellipse cx="24" cy="15" rx="11" ry="4" fill="#fff"/><path d="M13 15v18c0 2.2 4.9 4 11 4s11-1.8 11-4V15" fill="none" stroke="#fff" stroke-width="2.6"/><path d="M13 24c0 2.2 4.9 4 11 4s11-1.8 11-4" fill="none" stroke="#fff" stroke-width="2.6"/>',
  help: '<circle cx="24" cy="24" r="12" fill="none" stroke="#fff" stroke-width="2.6"/><path d="M20.5 20.5a3.6 3.6 0 017 1c0 2.5-3.5 3-3.5 5.5" fill="none" stroke="#fff" stroke-width="2.6" stroke-linecap="round"/><circle cx="24" cy="31" r="1.7" fill="#fff"/>',
  info: '<circle cx="24" cy="24" r="12" fill="none" stroke="#fff" stroke-width="2.6"/><path d="M24 22v9" stroke="#fff" stroke-width="3" stroke-linecap="round"/><circle cx="24" cy="17" r="1.9" fill="#fff"/>',
  users: '<circle cx="20" cy="19" r="5" fill="#fff"/><path d="M11 34c0-5 4-8 9-8s9 3 9 8z" fill="#fff"/><circle cx="31" cy="20" r="4" fill="#fff" opacity=".75"/><path d="M29 26.5c4 .3 8 2.6 8 7.5h-6" fill="#fff" opacity=".75"/>',
  network: '<circle cx="24" cy="24" r="12" fill="none" stroke="#fff" stroke-width="2.4"/><path d="M12 24h24M24 12c3.5 3.5 5 7.5 5 12s-1.5 8.5-5 12c-3.5-3.5-5-7.5-5-12s1.5-8.5 5-12z" fill="none" stroke="#fff" stroke-width="2.2"/>',
  ssh: '<circle cx="18" cy="28" r="6" fill="none" stroke="#fff" stroke-width="2.6"/><path d="M22.5 23.5L34 12M29 17l4 4M32 14l3 3" stroke="#fff" stroke-width="2.6" stroke-linecap="round"/>',
  web: '<circle cx="24" cy="24" r="12" fill="none" stroke="#fff" stroke-width="2.4"/><path d="M13 20h22M13 28h22M24 12c-3 3.3-4.5 7.3-4.5 12s1.5 8.7 4.5 12M24 12c3 3.3 4.5 7.3 4.5 12s-1.5 8.7-4.5 12" fill="none" stroke="#fff" stroke-width="2"/>',
  smb: '<path d="M10 17a2 2 0 012-2h7l3 3h14a2 2 0 012 2v12a2 2 0 01-2 2H12a2 2 0 01-2-2z" fill="#fff"/><path d="M20 27h9M26 24l3 3-3 3" stroke="#dd7f0e" stroke-width="2.2" fill="none" stroke-linecap="round" stroke-linejoin="round"/>',
  time: '<circle cx="24" cy="24" r="12" fill="none" stroke="#fff" stroke-width="2.6"/><path d="M24 17v7l5 3" stroke="#fff" stroke-width="2.6" stroke-linecap="round" fill="none"/>',
  power: '<path d="M24 12v11" stroke="#fff" stroke-width="3" stroke-linecap="round"/><path d="M17.5 16.5a10 10 0 1013 0" fill="none" stroke="#fff" stroke-width="3" stroke-linecap="round"/>',
  update: '<path d="M33 20a10 10 0 00-17.5-4.5L13 18M15 28a10 10 0 0017.5 4.5L35 30" fill="none" stroke="#fff" stroke-width="2.8" stroke-linecap="round"/><path d="M12 12v6h6M36 36v-6h-6" fill="none" stroke="#fff" stroke-width="2.8" stroke-linecap="round" stroke-linejoin="round"/>',
  login: '<path d="M26 13h8a2 2 0 012 2v18a2 2 0 01-2 2h-8" fill="none" stroke="#fff" stroke-width="2.6"/><path d="M12 24h15M22 18l6 6-6 6" fill="none" stroke="#fff" stroke-width="2.8" stroke-linecap="round" stroke-linejoin="round"/>',
  security: '<path d="M24 11l11 4v8c0 7-4.7 12-11 14-6.3-2-11-7-11-14v-8z" fill="none" stroke="#fff" stroke-width="2.6" stroke-linejoin="round"/><path d="M19 24l4 4 7-8" fill="none" stroke="#fff" stroke-width="2.8" stroke-linecap="round" stroke-linejoin="round"/>',
  folder: '<path d="M9 15a2 2 0 012-2h9l3 3h14a2 2 0 012 2v16a2 2 0 01-2 2H11a2 2 0 01-2-2z" fill="#fff" opacity=".9"/>',
  file: '<path d="M16 11h11l7 7v19H16z" fill="#fff" stroke="#9aa9b8" stroke-width="1.6" stroke-linejoin="round"/><path d="M27 11v7h7" fill="none" stroke="#9aa9b8" stroke-width="1.6" stroke-linejoin="round"/>',
  notify: '<path d="M24 12a7 7 0 017 7v6l3 4H14l3-4v-6a7 7 0 017-7z" fill="#fff"/><circle cx="24" cy="33" r="3" fill="#fff"/>',
  containers: '<path d="M10 25h28c-1 6-6 11-14 11s-12-4-14-11z" fill="#fff"/><rect x="13" y="19" width="5" height="5" fill="#fff"/><rect x="19" y="19" width="5" height="5" fill="#fff"/><rect x="25" y="19" width="5" height="5" fill="#fff"/><rect x="19" y="13" width="5" height="5" fill="#fff"/><rect x="25" y="13" width="5" height="5" fill="#fff" opacity=".8"/>',
  vm: '<rect x="10" y="12" width="28" height="19" rx="2.5" fill="none" stroke="#fff" stroke-width="2.6"/><path d="M18 36h12M24 31v5" stroke="#fff" stroke-width="2.6" stroke-linecap="round"/><rect x="17" y="17" width="14" height="9" rx="1.5" fill="#fff" opacity=".85"/>',
};
let _iconSeq = 0;
function icon(name, cls) {
  const bg = ICON_BG[name] || ICON_BG.info;
  const id = 'ig' + (++_iconSeq);
  const plain = name === 'file';
  const box = plain ? '' :
    `<defs><linearGradient id="${id}" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="${bg[0]}"/><stop offset="1" stop-color="${bg[1]}"/></linearGradient></defs>` +
    `<rect x="2" y="2" width="44" height="44" rx="11" fill="url(#${id})"/><rect x="2" y="2" width="44" height="22" rx="11" fill="#fff" opacity=".08"/>`;
  return `<svg class="${cls || 'icon'}" viewBox="0 0 48 48" aria-hidden="true">${box}${GLYPH[name] || GLYPH.info}</svg>`;
}
// small line icons for bars and menus (currentColor)
const LINE = {
  grid: '<path d="M4 4h6v6H4zM14 4h6v6h-6zM4 14h6v6H4zM14 14h6v6h-6z" fill="currentColor"/>',
  bell: '<path d="M12 3a6 6 0 016 6v4l2 3H4l2-3V9a6 6 0 016-6zM10 19a2 2 0 004 0" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linejoin="round"/>',
  user: '<circle cx="12" cy="8" r="4" fill="none" stroke="currentColor" stroke-width="1.8"/><path d="M4 20c0-4 3.6-6 8-6s8 2 8 6" fill="none" stroke="currentColor" stroke-width="1.8"/>',
  widgets: '<rect x="4" y="4" width="16" height="7" rx="2" fill="none" stroke="currentColor" stroke-width="1.8"/><rect x="4" y="13" width="16" height="7" rx="2" fill="none" stroke="currentColor" stroke-width="1.8"/>',
  min: '<path d="M5 12h14" stroke="currentColor" stroke-width="2" stroke-linecap="round"/>',
  max: '<rect x="5" y="5" width="14" height="14" rx="2" fill="none" stroke="currentColor" stroke-width="2"/>',
  restore: '<rect x="4" y="8" width="12" height="12" rx="2" fill="none" stroke="currentColor" stroke-width="2"/><path d="M8 8V5a1 1 0 011-1h10a1 1 0 011 1v10a1 1 0 01-1 1h-3" fill="none" stroke="currentColor" stroke-width="2"/>',
  close: '<path d="M6 6l12 12M18 6L6 18" stroke="currentColor" stroke-width="2" stroke-linecap="round"/>',
  help: '<circle cx="12" cy="12" r="9" fill="none" stroke="currentColor" stroke-width="1.8"/><path d="M9.5 9.5a2.5 2.5 0 014.8 1c0 1.8-2.3 2.1-2.3 3.8" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round"/><circle cx="12" cy="17" r="1.1" fill="currentColor"/>',
  signout: '<path d="M14 4h4a2 2 0 012 2v12a2 2 0 01-2 2h-4M4 12h11M10 7l-5 5 5 5" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"/>',
  restart: '<path d="M19 12a7 7 0 11-2-5M19 4v4h-4" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"/>',
  power: '<path d="M12 3v8M7 6.5a7 7 0 1010 0" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round"/>',
  up: '<path d="M12 19V6M6 11l6-6 6 6" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"/>',
  refresh: '<path d="M19 12a7 7 0 11-2-5M19 4v4h-4" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"/>',
  check: '<path d="M5 12l5 5 9-10" fill="none" stroke="#1aa260" stroke-width="2.6" stroke-linecap="round" stroke-linejoin="round"/>',
  warn: '<path d="M12 4l9 16H3z" fill="none" stroke="#f08c1a" stroke-width="2" stroke-linejoin="round"/><path d="M12 10v4" stroke="#f08c1a" stroke-width="2" stroke-linecap="round"/><circle cx="12" cy="17" r="1.1" fill="#f08c1a"/>',
};
function line(name) { return `<svg viewBox="0 0 24 24" aria-hidden="true">${LINE[name] || ''}</svg>`; }
