/* Panda Status device UI, part 2: helpers, device API, live connection, strings, theme, and the LED preview engine. */

/* Returns the first element that matches a selector. */
const $ = (s, r = document) => r.querySelector(s);
/* Returns all elements that match a selector, as an array. */
const $$ = (s, r = document) => [...r.querySelectorAll(s)];
/* App event listeners, by event name. */
const bus = {};
/* Adds a listener for an app event. */
const on = (n, f) => (bus[n] ||= []).push(f);
/* Calls every listener of an app event. A failing listener is logged and does not stop the others. */
const emit = (n, d) => (bus[n] || []).forEach(f => { try { f(d); } catch (e) { console.error(e); } });
/* Browser storage for UI preferences only: theme, Advanced, selected state. Device settings live on the device. */
const store = {
  /* Reads one stored value, or the default when absent or blocked. */
  get(k, d) { try { const v = localStorage.getItem('ps-' + k); return v === null ? d : JSON.parse(v); } catch { return d; } },
  /* Writes one value. Captive portals may block storage, which is fine. */
  set(k, v) { try { localStorage.setItem('ps-' + k, JSON.stringify(v)); } catch { /* storage blocked */ } },
};

/* ---------- Strings ---------- */
/* Current UI language code, "en" or "zh". */
let LANG = 'en';
/* Returns the string for a key in the current language, with {0}, {1} replaced by the arguments. */
function t(k, ...a) {
  /* s: the template, English when the current language has no entry. */
  const s = (STR[LANG] && STR[LANG][k]) ?? STR.en[k] ?? k;
  return a.length ? s.replace(/\{(\d)\}/g, (_, i) => a[+i] ?? '') : s;
}
/* Fills every static text, placeholder, and label in the page from the string tables. */
function applyLang() {
  $$('[data-t]').forEach(e => { e.textContent = t(e.dataset.t); });
  $$('[data-tp]').forEach(e => { e.placeholder = t(e.dataset.tp); });
  $$('[data-ta]').forEach(e => { e.setAttribute('aria-label', t(e.dataset.ta)); if (e.tagName !== 'NAV' && !e.matches('[role=group],[role=list],pre,input,select')) e.title = t(e.dataset.ta); });
}
/* Switches the UI language. With save set, also stores it on the device. */
function setLang(l, save) {
  LANG = l === 'zh' ? 'zh' : 'en';
  document.documentElement.lang = LANG === 'zh' ? 'zh-CN' : 'en';
  store.set('lang', LANG);
  applyLang();
  $$('[data-lang]').forEach(b => b.setAttribute('aria-pressed', String(b.dataset.lang === LANG)));
  emit('lang');
  if (save && CFG && CFG.device.lang !== LANG) saveCfg({ device: { lang: LANG } }).catch(e => toast(e.message));
}

/* ---------- Small helpers ---------- */
/* Escapes text for use inside HTML. */
const esc = v => String(v ?? '').replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
/* Returns the markup of one sprite icon. */
const ic = n => `<svg class="ic" aria-hidden="true"><use href="#i-${n}"/></svg>`;
/* Returns the markup of a turning loader icon. */
const spinIc = () => '<svg class="ic spin" aria-hidden="true"><use href="#i-loader-circle"/></svg>';
/* Sets the inner HTML of an element only when it changed, so focus and typed text stay. */
function setHTML(el, h) { if (el._h !== h) { el._h = h; el.innerHTML = h; } }
/* Waits for the given milliseconds. */
const wait = ms => new Promise(r => setTimeout(r, ms));
/* Matches a dotted IPv4 address. */
const IPV4 = /^((25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)\.){3}(25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)$/;
/* Formats minutes as "1 h 23 min" or "23 min". */
const fmtLeft = m => (m >= 60 ? t('h_min', Math.floor(m / 60), m % 60) : t('min', m));
/* Formats an age in seconds in plain words. */
function fmtAgo(s) {
  if (s === null || s === undefined) return t('age_none');
  if (s < 60) return t('age_s', s);
  if (s < 3600) return t('age_m', Math.round(s / 60));
  return t('age_h', Math.round(s / 3600));
}
/* Formats seconds since start as h:mm:ss for the log. */
const fmtClock = s => `${Math.floor(s / 3600)}:${String(Math.floor(s / 60) % 60).padStart(2, '0')}:${String(s % 60).padStart(2, '0')}`;
/* Formats an up time in days, hours, and minutes. */
function fmtUp(s) {
  /* d, h, m: whole days, hours, and minutes. */
  const d = Math.floor(s / 86400), h = Math.floor(s / 3600) % 24, m = Math.floor(s / 60) % 60;
  return d ? t('up_dh', d, h) : h ? t('up_hm', h, m) : t('min', m);
}
/* Returns 1 to 4 signal bars for an RSSI in dBm. */
const bars = r => (r > -55 ? 4 : r > -65 ? 3 : r > -75 ? 2 : 1);
/* Returns signal bar markup for an RSSI in dBm. */
function sigBars(r) {
  /* k: the number of lit bars. */
  const k = bars(r);
  return `<span class="sig" role="img" aria-label="${esc(t('signal', k))}">${[1, 2, 3, 4].map(i => `<i class="${i <= k ? 'on' : ''}"></i>`).join('')}</span>`;
}
/* Shows a short message at the bottom of the screen. */
function toast(msg) {
  /* el: the toast element. */
  const el = $('#toast');
  el.textContent = msg; el.hidden = false; clearTimeout(toast.h);
  toast.h = setTimeout(() => { el.hidden = true; }, 3200);
}
/* Shows or hides a field error message and marks the input. Returns true when there is an error. */
function fieldErr(input, errEl, msg) {
  if (msg) input.setAttribute('aria-invalid', 'true'); else input.removeAttribute('aria-invalid');
  if (errEl) errEl.textContent = msg || '';
  if (msg) input.focus();
  return !!msg;
}
/* Sets a status message element with an optional tone: "ok", "bad", or none. */
function msg(el, text, tone) { el.className = 'msg' + (tone ? ' ' + tone : ''); el.textContent = text || ''; }
/* Puts a button into a busy state with a loader and text, or restores it. */
function busy(btn, on, text) {
  if (on) { btn.dataset.html ??= btn.innerHTML; btn.disabled = true; btn.innerHTML = spinIc() + `<span>${esc(text)}</span>`; }
  else { btn.disabled = false; if (btn.dataset.html) btn.innerHTML = btn.dataset.html; delete btn.dataset.html; applyLang(); }
}
/* Adds show/hide behavior to the password eye buttons inside root. */
function bindEyes(root = document) {
  $$('[data-eye]', root).forEach(b => b.addEventListener('click', () => {
    /* inp: the password input; show: true when the text becomes visible. */
    const inp = document.getElementById(b.dataset.eye); const show = inp.type === 'password';
    inp.type = show ? 'text' : 'password'; b.setAttribute('aria-pressed', String(show));
    b.dataset.ta = show ? 'pw_hide' : 'pw_show'; b.setAttribute('aria-label', t(b.dataset.ta)); b.title = t(b.dataset.ta);
    b.querySelector('use').setAttribute('href', show ? '#i-eye-off' : '#i-eye');
  }));
}
/* Opens the confirm dialog. Resolves true when the user confirms. */
function ask(title, body, yes, danger) {
  /* d: the dialog; y: its confirm button. */
  const d = $('#dlg'); const y = $('#dlgYes');
  $('#dlgT').textContent = title;
  $('#dlgP').replaceChildren(...[].concat(body).map(x => { if (typeof x !== 'string') return x; const p = document.createElement('p'); p.textContent = x; return p; }));
  y.textContent = yes; y.className = danger ? 'btn danger' : 'btn primary';
  d.showModal();
  return new Promise(res => {
    /* done: closes the dialog and resolves with the answer. */
    const done = v => { y.onclick = null; $('#dlgNo').onclick = null; d.onclose = null; if (d.open) d.close(); res(v); };
    y.onclick = () => done(true); $('#dlgNo').onclick = () => done(false); d.onclose = () => done(false);
  });
}

/* ---------- Device API (docs/API.md) ---------- */
/* Calls one device endpoint and returns its JSON. Throws an Error with plain words on failure.
 * Every call ends within 8 s, body included, so a lost hotspot or a restarting device never leaves a spinner running. */
async function api(path, opt = {}) {
  /* ctl: aborts the request; timer: the 8 s deadline, cleared when the call ends; r: the HTTP response; j: its JSON body, or null. */
  const ctl = new AbortController();
  const timer = setTimeout(() => ctl.abort(), 8000);
  let r; let j = null;
  try {
    try { r = await fetch(path, { cache: 'no-store', signal: ctl.signal, ...opt }); } catch { throw new Error(t('err_net')); }
    try { j = await r.json(); } catch { if (ctl.signal.aborted) throw new Error(t('err_net')); /* else empty or not JSON */ }
    if (!r.ok || (j && j.ok === false)) throw new Error((j && j.error) || t('err_http', r.status));
    return j;
  } finally { clearTimeout(timer); }
}
/* Sends GET to a device endpoint. */
const get = p => api(p);
/* Sends a JSON POST to a device endpoint. */
const post = (p, b) => api(p, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(b) });
/* Sends one command to /api/command. */
const cmd = (c, x) => post('/api/command', { cmd: c, ...x });

/* Settings document from GET /api/settings, without credentials. */
let CFG = null;
/* Latest state document from the WebSocket or GET /api/state. */
let ST = null;
/* Firmware identity from GET /api/info. */
let INFO = null;
/* Event log copy: newest sequence number and the events, oldest first. */
const LOG = { seq: 0, ev: [] };
/* Loads the settings document and tells the pages. */
async function loadCfg() { CFG = await get('/api/settings'); emit('cfg'); return CFG; }
/* Saves a partial settings document, then reloads the settings. Returns the device answer. */
async function saveCfg(patch) {
  /* r: the device answer with the changed groups. */
  const r = await post('/api/settings', patch);
  await loadCfg().catch(() => { /* the next state update or reconnect reloads it */ });
  return r;
}
/* Loads the firmware identity. */
async function loadInfo() { INFO = await get('/api/info'); emit('info'); }
/* Loads the whole event log. */
async function loadLog() { const j = await get('/api/log'); LOG.seq = j.seq; LOG.ev = j.events || []; emit('log', null); }
/* Takes a new state document. */
function setState(s) {
  ST = s; emit('state');
  if (!LIVE.up && s.log_seq !== LOG.seq) loadLog().catch(() => { /* retried with the next poll */ });
}
/* Takes a WebSocket log message. The first one after connect holds the whole log. */
function takeLog(m) {
  /* add: the new events, or null when the message replaces the whole log. */
  const add = LIVE.fresh ? null : m.events || [];
  if (LIVE.fresh) { LOG.ev = m.events || []; LIVE.fresh = false; } else LOG.ev.push(...add);
  if (LOG.ev.length > 64) LOG.ev.splice(0, LOG.ev.length - 64);
  LOG.seq = m.seq; emit('log', add);
}

/* ---------- Live connection: WebSocket with backoff, polling while it is down ---------- */
/* Connection state: socket, open flag, retry count, poll timer, first-log flag, last message time, reachability. */
const LIVE = { ws: null, up: false, tries: 0, poll: 0, fresh: false, seen: 0, reach: true };
/* Opens the WebSocket. */
function wsOpen() {
  /* ws: the new socket. */
  let ws;
  try { ws = new WebSocket((location.protocol === 'https:' ? 'wss://' : 'ws://') + location.host + '/ws'); } catch { wsRetry(); return; }
  LIVE.ws = ws;
  ws.onopen = () => { LIVE.up = true; LIVE.tries = 0; LIVE.fresh = true; LIVE.seen = Date.now(); pollStop(); setReach(true); };
  ws.onmessage = e => {
    /* m: the parsed message. */
    let m; LIVE.seen = Date.now();
    try { m = JSON.parse(e.data); } catch { return; }
    if (m.type === 'state') { delete m.type; setState(m); } else if (m.type === 'log') takeLog(m);
  };
  ws.onclose = () => { if (LIVE.ws !== ws) return; LIVE.ws = null; LIVE.up = false; pollStart(); wsRetry(); };
  ws.onerror = () => ws.close();
}
/* Schedules the next WebSocket attempt with backoff from 1 s to 30 s. */
function wsRetry() { setTimeout(wsOpen, Math.min(30000, 1000 * 2 ** LIVE.tries++) * (0.8 + Math.random() * 0.4)); }
/* Starts polling /api/state every 3 s. */
function pollStart() { if (!LIVE.poll) { LIVE.poll = setInterval(pollState, 3000); pollState(); } }
/* Stops polling. */
function pollStop() { clearInterval(LIVE.poll); LIVE.poll = 0; }
/* Reads the state once while the WebSocket is down. */
async function pollState() { try { setState(await get('/api/state')); setReach(true); } catch { setReach(false); } }
/* Records whether the device answers. After an outage, reloads settings and identity, because it may have restarted. */
function setReach(v) {
  if (LIVE.reach === v) return;
  LIVE.reach = v; emit('reach');
  if (v) { loadCfg().catch(() => {}); loadInfo().catch(() => {}); }
}
/* Closes a silent WebSocket. The server sends state at least every 5 s. */
setInterval(() => { if (LIVE.up && Date.now() - LIVE.seen > 12000) LIVE.ws.close(); }, 4000);

/* ---------- Theme: system by default, override in browser storage ---------- */
/* The color-scheme meta element that the head script also sets. */
const themeMeta = $('meta[name="color-scheme"]');
/* Media query for a dark system theme. */
const sysDark = matchMedia('(prefers-color-scheme: dark)');
/* Returns the chosen theme: "system", "light", or "dark". */
const themeMode = () => { const v = store.get('scheme', null); return v === 'light' || v === 'dark' ? v : 'system'; };
/* Returns true when the page shows the dark theme. */
const isDark = () => (themeMode() === 'system' ? sysDark.matches : themeMode() === 'dark');
/* Sets the theme mode. */
function setScheme(v) {
  if (v === 'system') { try { localStorage.removeItem('ps-scheme'); } catch { /* storage blocked */ } } else store.set('scheme', v);
  themeMeta.content = v === 'system' ? 'light dark' : v; emit('scheme');
}
/* Switches to the opposite of the theme that shows now. */
function toggleScheme() { const d = isDark() ? 'light' : 'dark'; setScheme((d === 'dark') === sysDark.matches ? 'system' : d); }
/* Updates the theme buttons and labels. */
function syncScheme() {
  $$('[data-scheme]').forEach(b => b.setAttribute('aria-pressed', String(b.dataset.scheme === themeMode())));
  $$('[data-scheme-toggle]').forEach(b => { b.dataset.ta = isDark() ? 'to_light' : 'to_dark'; b.setAttribute('aria-label', t(b.dataset.ta)); b.title = t(b.dataset.ta); b.querySelector('use').setAttribute('href', isDark() ? '#i-sun' : '#i-moon'); });
  $$('[data-sys-now]').forEach(e => { e.textContent = t(sysDark.matches ? 'scheme_dark' : 'scheme_light'); });
}
/* Connects the theme controls. */
function bindScheme() {
  $$('[data-scheme-toggle]').forEach(b => b.addEventListener('click', toggleScheme));
  $$('[data-scheme]').forEach(b => b.addEventListener('click', () => setScheme(b.dataset.scheme)));
  sysDark.addEventListener('change', () => emit('scheme'));
  on('scheme', syncScheme); on('lang', syncScheme); syncScheme();
}

/* ---------- Advanced switch: html[data-adv] shows [data-adv-only] blocks ---------- */
/* Turns Advanced on or off. */
function setAdvanced(v) { document.documentElement.dataset.adv = v ? 'on' : 'off'; store.set('adv', v); $$('[data-adv-toggle]').forEach(x => { x.checked = v; }); emit('adv', v); }
/* Connects the Advanced switch. */
function bindAdvanced() { $$('[data-adv-toggle]').forEach(x => x.addEventListener('change', () => setAdvanced(x.checked))); setAdvanced(store.get('adv', false)); }

/* ---------- LED preview engine for theme cards and lifecycle nodes ---------- */
/* Converts "#rrggbb" to [r, g, b]. */
const hex = h => [1, 3, 5].map(i => parseInt(String(h).slice(i, i + 2), 16) || 0);
/* Converts hue, saturation, and value (0 to 1) to [r, g, b]. */
const hsv = (h, s = 1, v = 1) => { const f = n => { const k = (n + h * 6) % 6; return v - v * s * Math.max(0, Math.min(k, 4 - k, 1)); }; return [f(5) * 255, f(3) * 255, f(1) * 255]; };
/* Scales a color by a factor. */
const sc = (c, k) => c.map(x => Math.round(x * k));
/* Returns a CSS rgb() color. */
const rgb = c => `rgb(${c[0]} ${c[1]} ${c[2]})`;
/* Renders one approximate frame of a profile: n colors at time t, with progress pct (or -1). */
function fxFrame(p, t, n, pct = -1) {
  /* out: the frame; base: the main color; b: brightness factor; f: speed factor; fill: progress fill on; lit: lit LED count. */
  const out = []; const base = hex(p.color || '#ffffff');
  const b = p.brightness <= 0 ? 0 : 0.3 + 0.7 * p.brightness / 100; const f = 0.15 + (p.speed || 1) / 100 * 0.9;
  const fill = (p.fill || p.effect === 'progress') && pct >= 0; const lit = Math.round(n * pct / 100);
  for (let i = 0; i < n; i++) {
    /* c: the color of LED i. */
    let c;
    switch (p.effect) {
      case 'breathing': c = sc(base, 0.18 + 0.82 * (0.5 - 0.5 * Math.cos(2 * Math.PI * t * f))); break;
      case 'strobe': c = ((t * Math.min(3, f * 3)) % 1) < 0.5 ? base : [0, 0, 0]; break;
      case 'wave': c = sc(base, 0.15 + 0.85 * (0.5 + 0.5 * Math.sin(2 * Math.PI * (i / n * 1.6 - t * f)))); break;
      case 'marquee': c = Math.floor(i / 3 - t * f * 6) % 2 === 0 ? base : sc(base, 0.08); break;
      case 'color_cycle': c = hsv((t * f * 0.2) % 1); break;
      case 'rainbow': c = hsv(((i / n) + t * f * 0.25) % 1); break;
      default: c = base;
    }
    if (fill && i >= lit) c = hex(p.rest || '#000000');
    out.push(sc(c, b));
  }
  return out;
}
/* Converts the state frame (hex rrggbb per LED) to colors. */
function parseFrame(s) { const out = []; for (let i = 0; i + 6 <= (s || '').length; i += 6) out.push(hex('#' + s.slice(i, i + 6))); return out; }
/* Fills a strip element with n LED elements. */
function mkStrip(el, n) { el.replaceChildren(...Array.from({ length: n }, () => document.createElement('i'))); return el; }
/* Paints one frame onto a strip element. */
function paint(el, frame) {
  /* k: the LED elements. */
  const k = el.children; if (k.length !== frame.length) mkStrip(el, frame.length);
  for (let i = 0; i < frame.length; i++) { const c = frame[i]; k[i].style.setProperty('--c', rgb(c)); }
}
/* Media query for reduced motion. With it, previews show one still frame. */
const RM = matchMedia('(prefers-reduced-motion: reduce)');
/* Functions that paint preview strips on each animation tick. */
const painters = [];
/* Time of the last painted tick. */
let lastT = 0;
/* Paints all preview strips at about 30 frames per second. */
function loop(ts) {
  if (ts - lastT > 33) { lastT = ts; const tm = RM.matches ? 1.2 : ts / 1000; painters.forEach(p => p(tm)); }
  requestAnimationFrame(loop);
}
requestAnimationFrame(loop);
/* Returns true when an element is on screen in the layout. */
const visible = el => el.offsetParent !== null;
