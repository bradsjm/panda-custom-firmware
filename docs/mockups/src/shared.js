/* Mock layer for the Panda Status mockup. Inlined by build.py. Mock data only: no network.
   A firmware build keeps the LED engine, theme and helpers, and drops M, SCEN and the review controls. */
const $ = (s, r = document) => r.querySelector(s);
const $$ = (s, r = document) => [...r.querySelectorAll(s)];
const bus = {};
const on = (n, f) => (bus[n] ||= []).push(f);
const emit = (n, d) => (bus[n] || []).forEach(f => f(d));
const store = {
  get(k, d) { try { const v = localStorage.getItem('ps-' + k); return v === null ? d : JSON.parse(v); } catch { return d; } },
  set(k, v) { try { localStorage.setItem('ps-' + k, JSON.stringify(v)); } catch { /* captive portals may block storage */ } },
};

const M = {
  /* auto: "Find the printer address automatically" (SSDP address follow), default on. ip is the current address. */
  printer: { name: 'Workshop P1S', model: 'P1S', sn: '01P00A3B1234567', ip: store.get('pip', '192.168.1.42'), auto: store.get('pauto', true) },
  job: { pct: 47, layer: 112, layers: 240, left: 83, eta: '15:47', nozzle: 220, nozzleT: 220, bed: 60, bedT: 60, file: 'gridfinity_3x2.3mf' },
  wifi: { ssid: 'Workshop-2G', ip: '192.168.1.57', rssi: -52, mac: '34:85:18:A1:B2:C3', gw: '192.168.1.1' },
  nets: [
    { ssid: 'Workshop-2G', rssi: -48, lock: true },
    { ssid: 'HomeNet', rssi: -61, lock: true },
    { ssid: 'Garage_IoT', rssi: -70, lock: true },
    { ssid: 'Guest', rssi: -74, lock: false },
    { ssid: 'DIRECT-7F-Printer', rssi: -83, lock: true },
  ],
  ap: { ssid: 'Panda_Status_V1_A1B2C3', pass: '987654321', ip: '192.168.254.1' },
  host: 'pandastatus', fw: '1.0.0', fwDate: '2026-10-10', uptime: '3 d 4 h', heap: '142 KB',
  ha: { host: '192.168.1.10', port: 1883, user: 'panda', prefix: 'homeassistant' },
  leds: store.get('leds', 25), /* The V1 bar has 25 LEDs (owner count). Advanced setting, 1 to 100. */
};

const FX = { static: 'Solid', breathing: 'Breathing', strobing: 'Strobe', wave: 'Wave', marquee: 'Marquee', color_cycle: 'Color cycle', rainbow: 'Rainbow' };
const STATE_IDS = ['idle', 'preparing', 'printing', 'paused', 'finished', 'error'];
const STATE_LABEL = { idle: 'Idle', preparing: 'Preparing', printing: 'Printing', paused: 'Paused', finished: 'Finished', error: 'Error' };
const STATE_HINT = {
  idle: 'Printer is on and waiting.',
  preparing: 'Heating, leveling and loading filament.',
  printing: 'A print is running.',
  paused: 'The print is paused.',
  finished: 'The print is done. Shows until you take the part off or the standby timer ends.',
  error: 'The printer reports a problem.',
};
const s = (fx, color, bri, spd, extra) => ({ fx, color, bri, spd, ...extra });
const THEMES = {
  classic: { name: 'Classic', note: 'Green while printing, red on errors', states: {
    idle: s('breathing', '#e8f0ff', 25, 25), preparing: s('wave', '#2b8cff', 70, 55), printing: s('static', '#00c853', 80, 40, { fill: true, unlit: '#0a2a14' }),
    paused: s('breathing', '#ffb300', 70, 35), finished: s('rainbow', '#00c853', 80, 45), error: s('strobing', '#ff1f3d', 100, 60) } },
  calm: { name: 'Calm', note: 'Soft white, no flashing', states: {
    idle: s('static', '#fff1dc', 12, 20), preparing: s('breathing', '#fff1dc', 40, 25), printing: s('static', '#fff1dc', 45, 20, { fill: true, unlit: '#1c1710' }),
    paused: s('breathing', '#ffcf7a', 40, 20), finished: s('static', '#a8ffcb', 50, 20), error: s('breathing', '#ff8a3d', 60, 30) } },
  party: { name: 'Party', note: 'Rainbows and motion', states: {
    idle: s('color_cycle', '#ff00aa', 40, 30), preparing: s('marquee', '#00e5ff', 80, 70), printing: s('rainbow', '#ffffff', 80, 50, { fill: true, unlit: '#120018' }),
    paused: s('breathing', '#ff00aa', 70, 40), finished: s('rainbow', '#ffffff', 100, 80), error: s('strobing', '#ff1f3d', 100, 70) } },
  work: { name: 'Work light', note: 'Bright white, red on errors', states: {
    idle: s('static', '#ffffff', 90, 0), preparing: s('static', '#ffffff', 90, 0), printing: s('static', '#ffffff', 100, 0, { fill: false, unlit: '#202020' }),
    paused: s('static', '#ffd27a', 90, 0), finished: s('static', '#ffffff', 100, 0), error: s('breathing', '#ff1f3d', 100, 50) } },
};
const L = {
  on: store.get('on', true), theme: store.get('theme', 'classic'),
  states: store.get('states', null) || structuredClone(THEMES.classic.states),
  manual: store.get('manual', null) || s('breathing', '#ffb36b', 100, 30),
  bri: store.get('bri', 80), reverse: store.get('rev', false), standby: store.get('standby', 30),
};
const saveL = () => { ['on', 'theme', 'states', 'manual', 'bri', 'reverse', 'standby'].forEach(k => store.set(k === 'reverse' ? 'rev' : k, L[k])); };
/* Printer-data source (design approach C). One source at a time. HA bar controls work with every source. */
const SOURCES = {
  bambu: { name: 'Printer directly', tag: '(recommended)', note: 'The light bar talks to your Bambu Lab printer on your Wi-Fi. You need the access code.' },
  ha: { name: 'Home Assistant', tag: '', note: 'Home Assistant already watches your printer and passes its status on. Needs a small automation.' },
  none: { name: 'None (manual lights)', tag: '', note: 'The bar does not follow a printer. You pick one light.' },
};
const SRC = { kind: store.get('src', 'bambu') };
function setSource(k) { SRC.kind = k; store.set('src', k); const r = document.getElementById('rvS'); if (r) r.value = k; emit('source'); emit('scenario'); emit('lights'); }
const HA_TOPIC = 'pandastatus/printer/input';
function applyTheme(id) { L.theme = id; L.states = structuredClone(THEMES[id].states); saveL(); emit('lights'); }
function editState(id, patch) { Object.assign(L.states[id], patch); L.theme = 'custom'; saveL(); emit('lights'); }

/* Scenario: review aid that simulates printer and HA conditions. */
const SCEN = {
  printing: 'Printing (normal)', preparing: 'Preparing', paused: 'Paused', finished: 'Finished', idle: 'Idle',
  error: 'Printer error', offline: 'Printer offline', badcode: 'Wrong access code', nobind: 'No printer set up',
};
const SC = { p: 'printing', ha: 'connected' };
/* printerLink: online, offline, badcode (direct only), none (no printer set up) or manual (source None). */
function printerLink() {
  if (SRC.kind === 'none') return 'manual';
  const k = { offline: 'offline', badcode: 'badcode', nobind: 'none' }[SC.p] || 'online';
  return SRC.kind === 'ha' && k === 'badcode' ? 'offline' : k;
}
const printState = () => (printerLink() === 'online' ? SC.p : 'idle');
function setScenario(p, ha) {
  if (p) SC.p = p; if (ha) SC.ha = ha;
  const rp = document.getElementById('rvP'), rh = document.getElementById('rvH');
  if (rp) rp.value = SC.p; if (rh) rh.value = SC.ha;
  emit('scenario'); emit('lights');
}

/* Preview pin: shows one state on the bar for a short time. */
const PIN = { state: null, until: 0, timer: 0 };
function pin(state, secs = 15) {
  PIN.state = state; PIN.until = Date.now() + secs * 1000; clearInterval(PIN.timer);
  PIN.timer = setInterval(() => { if (Date.now() >= PIN.until) unpin(); else emit('pin'); }, 250);
  emit('pin');
}
function unpin() { PIN.state = null; clearInterval(PIN.timer); emit('pin'); }
const pinLeft = () => Math.max(0, Math.ceil((PIN.until - Date.now()) / 1000));

/* LED engine: returns an array of [r,g,b] for one frame. */
const hex = h => [1, 3, 5].map(i => parseInt(h.slice(i, i + 2), 16));
const hsv = (h, sat = 1, v = 1) => { const f = n => { const k = (n + h * 6) % 6; return v - v * sat * Math.max(0, Math.min(k, 4 - k, 1)); }; return [f(5) * 255, f(3) * 255, f(1) * 255]; };
const sc = (c, k) => c.map(x => Math.round(x * k));
function fxFrame(cfg, t, n, pct = -1, rev = false) {
  const out = []; const base = hex(cfg.color || '#ffffff');
  const b = cfg.bri <= 0 ? 0 : 0.3 + 0.7 * cfg.bri / 100; const f = 0.15 + (cfg.spd || 0) / 100 * 0.9;
  const fill = cfg.fill && pct >= 0; const lit = Math.round(n * pct / 100);
  for (let j = 0; j < n; j++) {
    const i = rev ? n - 1 - j : j; let c;
    switch (cfg.fx) {
      case 'breathing': c = sc(base, 0.18 + 0.82 * (0.5 - 0.5 * Math.cos(2 * Math.PI * t * f))); break;
      case 'strobing': c = ((t * Math.min(3, f * 3)) % 1) < 0.5 ? base : [0, 0, 0]; break; /* capped at 3 flashes per second */
      case 'wave': c = sc(base, 0.15 + 0.85 * (0.5 + 0.5 * Math.sin(2 * Math.PI * (i / n * 1.6 - t * f)))); break;
      case 'marquee': c = Math.floor(i / 3 - t * f * 6) % 2 === 0 ? base : sc(base, 0.08); break;
      case 'color_cycle': c = hsv((t * f * 0.2) % 1); break;
      case 'rainbow': c = hsv(((i / n) + t * f * 0.25) % 1); break;
      default: c = base;
    }
    if (fill && j >= lit) c = sc(hex(cfg.unlit || '#101010'), 1);
    out.push(sc(c, b));
  }
  return out;
}
/* What the bar shows right now, after preview pin, power and source. L.bri is the master brightness. */
function liveCfg() {
  const m = k => ({ ...L.states[k], bri: L.states[k].bri * L.bri / 100, label: STATE_LABEL[k], state: k });
  if (PIN.state) return { ...m(PIN.state), pinned: true };
  if (!L.on) return { fx: 'static', color: '#000000', bri: 0, spd: 0, label: 'Off', state: 'off' };
  if (SRC.kind === 'none') return { ...L.manual, bri: L.manual.bri * L.bri / 100, label: 'Manual light', state: 'manual' };
  return m(printState());
}
const livePct = cfg => (cfg.state === 'printing' ? M.job.pct : -1);
const rgb = c => `rgb(${c[0]} ${c[1]} ${c[2]})`;
function mkStrip(el, n = M.leds) { el.replaceChildren(...Array.from({ length: n }, () => document.createElement('i'))); el.dataset.n = n; return el; }
function paint(el, frame) {
  const k = el.children; if (k.length !== frame.length) mkStrip(el, frame.length);
  for (let i = 0; i < frame.length; i++) { const c = frame[i]; k[i].style.setProperty('--c', rgb(c)); k[i].style.setProperty('--a', Math.max(c[0], c[1], c[2]) / 255); }
}
const RM = matchMedia('(prefers-reduced-motion: reduce)');
const painters = [];
function addPainter(fn) { painters.push(fn); }
let lastT = 0;
function loop(ts) {
  if (ts - lastT > 33) { lastT = ts; const t = RM.matches ? 1.2 : ts / 1000; painters.forEach(p => p(t)); }
  requestAnimationFrame(loop);
}
requestAnimationFrame(loop);
const visible = el => el.offsetParent !== null || el.getClientRects().length > 0;

/* Theme: system by default, override stored in localStorage. */
const themeMeta = document.querySelector('meta[name="color-scheme"]');
const sysDark = matchMedia('(prefers-color-scheme: dark)');
const themeMode = () => { const v = store.get('scheme', null); return v === 'light' || v === 'dark' ? v : 'system'; };
const isDark = () => (themeMode() === 'system' ? sysDark.matches : themeMode() === 'dark');
function setScheme(v) { if (v === 'system') { try { localStorage.removeItem('ps-scheme'); } catch { /* ignore */ } } else store.set('scheme', v); themeMeta.content = v === 'system' ? 'light dark' : v; emit('scheme'); }
function toggleScheme() { const target = isDark() ? 'light' : 'dark'; setScheme((target === 'dark') === sysDark.matches ? 'system' : target); }
sysDark.addEventListener('change', () => emit('scheme'));
function bindScheme() {
  $$('[data-scheme-toggle]').forEach(b => b.addEventListener('click', toggleScheme));
  $$('[data-scheme]').forEach(b => b.addEventListener('click', () => setScheme(b.dataset.scheme)));
  const sync = () => {
    $$('[data-scheme]').forEach(b => b.setAttribute('aria-pressed', String(b.dataset.scheme === themeMode())));
    $$('[data-scheme-toggle]').forEach(b => { b.setAttribute('aria-label', isDark() ? 'Switch to light theme' : 'Switch to dark theme'); b.title = b.getAttribute('aria-label'); const u = b.querySelector('use'); if (u) u.setAttribute('href', isDark() ? '#i-sun' : '#i-moon'); const tx = b.querySelector('[data-scheme-text]'); if (tx) tx.textContent = b.getAttribute('aria-label'); });
    $$('[data-sys-now]').forEach(e => { e.textContent = sysDark.matches ? 'dark' : 'light'; });
  };
  on('scheme', sync); sync();
}

/* Advanced switch: html[data-adv] shows [data-adv-only] blocks. */
function setAdvanced(v) { document.documentElement.dataset.adv = v ? 'on' : 'off'; store.set('adv', v); $$('[data-adv-toggle]').forEach(x => { x.checked = v; }); emit('adv', v); }
function bindAdvanced() { $$('[data-adv-toggle]').forEach(x => x.addEventListener('change', () => setAdvanced(x.checked))); setAdvanced(store.get('adv', false)); }

/* Minimal language switch: shows that the UI is bilingual. */
const I18N = {
  zh: { status: '状态', lights: '灯光', ha: 'Home Assistant', device: '设备', setup: '设置向导', advanced: '高级', printing: '打印中', preview: '预览', save: '保存', next: '下一步', back: '返回', language: '语言', brightness: '亮度', theme: '主题' },
};
function setLang(l) {
  store.set('lang', l); document.documentElement.lang = l === 'zh' ? 'zh-CN' : 'en';
  $$('[data-i18n]').forEach(e => { e.dataset.en ??= e.textContent; e.textContent = l === 'zh' ? (I18N.zh[e.dataset.i18n] || e.dataset.en) : e.dataset.en; });
  $$('[data-lang]').forEach(b => b.setAttribute('aria-pressed', String(b.dataset.lang === l)));
  $$('select[data-lang-select]').forEach(x => { x.value = l; });
}
function bindLang() {
  $$('[data-lang]').forEach(b => b.addEventListener('click', () => setLang(b.dataset.lang)));
  $$('select[data-lang-select]').forEach(x => x.addEventListener('change', () => setLang(x.value)));
  setLang(store.get('lang', 'en'));
}

/* Helpers */
const fmtLeft = m => (m >= 60 ? `${Math.floor(m / 60)} h ${m % 60} min` : `${m} min`);
const bars = r => (r > -55 ? 4 : r > -65 ? 3 : r > -75 ? 2 : 1);
const wait = ms => new Promise(r => setTimeout(r, ms));
function toast(msg) { const t = $('#toast'); if (!t) return; t.textContent = msg; t.hidden = false; clearTimeout(toast.h); toast.h = setTimeout(() => { t.hidden = true; }, 2600); }
function bindPasswordEyes() {
  $$('[data-eye]').forEach(b => b.addEventListener('click', () => {
    const inp = document.getElementById(b.dataset.eye); const show = inp.type === 'password';
    inp.type = show ? 'text' : 'password'; b.setAttribute('aria-pressed', String(show)); b.setAttribute('aria-label', show ? 'Hide password' : 'Show password');
    b.querySelector('use').setAttribute('href', show ? '#i-eye-off' : '#i-eye');
  }));
}
const HA_ENTITIES = [
  ['light', 'light.panda_status', 'Light bar', 'on'],
  ['select', 'select.panda_status_light_mode', 'Light mode', 'Printer status'],
  ['select', 'select.panda_status_theme', 'Theme', 'Classic'],
  ['switch', 'switch.panda_status_reverse', 'Reverse direction', 'off'],
  ['sensor', 'sensor.panda_status_print_state', 'Print state', 'Printing'],
  ['sensor', 'sensor.panda_status_progress', 'Progress', '47 %'],
  ['sensor', 'sensor.panda_status_layer', 'Layer', '112 / 240'],
  ['sensor', 'sensor.panda_status_time_left', 'Time left', '83 min'],
  ['sensor', 'sensor.panda_status_nozzle_temp', 'Nozzle temperature', '220 °C'],
  ['sensor', 'sensor.panda_status_bed_temp', 'Bed temperature', '60 °C'],
  ['binary_sensor', 'binary_sensor.panda_status_printer_online', 'Printer connected', 'on'],
];
const HA_ADV = [
  ['select', 'select.panda_status_<state>_effect', 'Effect for each state (6)', ''],
  ['light', 'light.panda_status_<state>', 'Color and brightness for each state (6)', ''],
  ['number', 'number.panda_status_<state>_speed', 'Speed for each state (6)', ''],
  ['number', 'number.panda_status_standby_timeout', 'Standby timeout', '30 min'],
  ['button', 'button.panda_status_restart', 'Restart', ''],
];
const LOG = [
  ['00:00:01', 'I', 'wifi', 'Connected to Workshop-2G, IP 192.168.1.57, signal -52 dBm'],
  ['00:00:02', 'I', 'printer', 'Found Workshop P1S at 192.168.1.42 (SSDP)'],
  ['00:00:03', 'I', 'printer', 'Connected to printer, sent pushall'],
  ['00:00:03', 'I', 'ha', 'Connected to 192.168.1.10:1883, sent discovery for 11 entities'],
  ['00:12:40', 'I', 'printer', 'State PREPARE → RUNNING'],
  ['00:41:05', 'W', 'wifi', 'Weak signal (-78 dBm)'],
  ['00:41:09', 'I', 'wifi', 'Signal back to -55 dBm'],
  ['01:02:17', 'I', 'leds', 'Theme set to Classic'],
];
/* Adds a line to the device log with a mock up-time stamp after the last line. */
function logLine(src, msg, l = 'I') {
  const last = LOG.length ? LOG[LOG.length - 1][0].split(':').map(Number) : [1, 15, 0];
  const t = Math.max(last[0] * 3600 + last[1] * 60 + last[2] + 1, 4530);
  LOG.push([[t / 3600, t / 60 % 60, t % 60].map(x => String(Math.floor(x)).padStart(2, '0')).join(':'), l, src, msg]);
  emit('log');
}
/* Printer address: auto follow on or off, and the current address. Both places that show it listen to 'printer'. */
function setPrinter(patch) { Object.assign(M.printer, patch); store.set('pip', M.printer.ip); store.set('pauto', M.printer.auto); emit('printer'); }
