// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Shared script of the UI redesign mockups. Design exploration only: the firmware does not embed this file.
 * Owner: light.html, power.html, and heater.html. Contract: a page calls Mock.init(cfg) once. cfg names the family, the design
 * options, the scenarios (state patches), the first state, render(state), and an optional tick(state, seconds). The harness bar,
 * the screen tabs, the range fill, the toggletip fallback, and the confirm dialog are shared. The state is one flat object, which
 * stands in for the WebSocket state document; render() only writes attributes, text, and custom properties, like the Preact
 * screens would. */
'use strict';

/* Icon paths in the style of the lucide set that ui/src/icons.ts uses, keyed by sprite id. */
const ICONS = {
  power: '<path d="M12 2v10"/><path d="M18.4 6.6a9 9 0 1 1-12.77.04"/>',
  flame: '<path d="M8.5 14.5A2.5 2.5 0 0 0 11 12c0-1.38-.5-2-1-3-1.072-2.143-.224-4.054 2-6 .5 2.5 2 4.9 4 6.5 2 1.6 3 3.5 3 5.5a7 7 0 1 1-14 0c0-1.153.433-2.294 1-3a2.5 2.5 0 0 0 2.5 2.5z"/>',
  bulb: '<path d="M15 14c.2-1 .7-1.7 1.5-2.5 1-.9 1.5-2.2 1.5-3.5A6 6 0 0 0 6 8c0 1 .2 2.2 1.5 3.5.7.7 1.3 1.5 1.5 2.5"/><path d="M9 18h6"/><path d="M10 22h4"/>',
  activity: '<path d="M22 12h-2.48a2 2 0 0 0-1.93 1.46l-2.35 8.36a.25.25 0 0 1-.48 0L9.24 2.18a.25.25 0 0 0-.48 0l-2.35 8.36A2 2 0 0 1 4.49 12H2"/>',
  house: '<path d="M15 21v-8a1 1 0 0 0-1-1h-4a1 1 0 0 0-1 1v8"/><path d="M3 10a2 2 0 0 1 .709-1.528l7-5.999a2 2 0 0 1 2.582 0l7 5.999A2 2 0 0 1 21 10v9a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2z"/>',
  gear: '<path d="M12.22 2h-.44a2 2 0 0 0-2 2v.18a2 2 0 0 1-1 1.73l-.43.25a2 2 0 0 1-2 0l-.15-.08a2 2 0 0 0-2.73.73l-.22.38a2 2 0 0 0 .73 2.73l.15.1a2 2 0 0 1 1 1.72v.51a2 2 0 0 1-1 1.74l-.15.09a2 2 0 0 0-.73 2.73l.22.38a2 2 0 0 0 2.73.73l.15-.08a2 2 0 0 1 2 0l.43.25a2 2 0 0 1 1 1.73V20a2 2 0 0 0 2 2h.44a2 2 0 0 0 2-2v-.18a2 2 0 0 1 1-1.73l.43-.25a2 2 0 0 1 2 0l.15.08a2 2 0 0 0 2.73-.73l.22-.39a2 2 0 0 0-.73-2.73l-.15-.08a2 2 0 0 1-1-1.74v-.5a2 2 0 0 1 1-1.74l.15-.09a2 2 0 0 0 .73-2.73l-.22-.38a2 2 0 0 0-2.73-.73l-.15.08a2 2 0 0 1-2 0l-.43-.25a2 2 0 0 1-1-1.73V4a2 2 0 0 0-2-2z"/><circle cx="12" cy="12" r="3"/>',
  printer: '<path d="M6 18H4a2 2 0 0 1-2-2v-5a2 2 0 0 1 2-2h16a2 2 0 0 1 2 2v5a2 2 0 0 1-2 2h-2"/><path d="M6 9V3a1 1 0 0 1 1-1h10a1 1 0 0 1 1 1v6"/><rect x="6" y="14" width="12" height="8" rx="1"/>',
  timer: '<line x1="10" x2="14" y1="2" y2="2"/><line x1="12" x2="15" y1="14" y2="11"/><circle cx="12" cy="14" r="8"/>',
  zap: '<path d="M4 14a1 1 0 0 1-.78-1.63l9.9-10.2a.5.5 0 0 1 .86.46l-1.92 6.02A1 1 0 0 0 13 10h7a1 1 0 0 1 .78 1.63l-9.9 10.2a.5.5 0 0 1-.86-.46l1.92-6.02A1 1 0 0 0 11 14z"/>',
  fan: '<path d="M10.827 16.379a6.082 6.082 0 0 1-8.618-7.002l5.412 1.45a6.082 6.082 0 0 1 7.002-8.618l-1.45 5.412a6.082 6.082 0 0 1 8.618 7.002l-5.412-1.45a6.082 6.082 0 0 1-7.002 8.618l1.45-5.412Z"/><path d="M12 12v.01"/>',
  therm: '<path d="M14 4v10.54a4 4 0 1 1-4 0V4a2 2 0 0 1 4 0Z"/>',
  info: '<circle cx="12" cy="12" r="10"/><path d="M12 16v-4"/><path d="M12 8h.01"/>',
  alert: '<circle cx="12" cy="12" r="10"/><line x1="12" x2="12" y1="8" y2="12"/><line x1="12" x2="12.01" y1="16" y2="16"/>',
  tri: '<path d="m21.73 18-8-14a2 2 0 0 0-3.48 0l-8 14A2 2 0 0 0 4 21h16a2 2 0 0 0 1.73-3"/><path d="M12 9v4"/><path d="M12 17h.01"/>',
  pause: '<rect x="14" y="4" width="4" height="16" rx="1"/><rect x="6" y="4" width="4" height="16" rx="1"/>',
  play: '<polygon points="6 3 20 12 6 21 6 3"/>',
  x: '<path d="M18 6 6 18"/><path d="m6 6 12 12"/>',
  reset: '<path d="M3 12a9 9 0 1 0 9-9 9.75 9.75 0 0 0-6.74 2.74L3 8"/><path d="M3 3v5h5"/>',
  wifi: '<path d="M12 20h.01"/><path d="M2 8.82a15 15 0 0 1 20 0"/><path d="M5 12.859a10 10 0 0 1 14 0"/><path d="M8.5 16.429a5 5 0 0 1 7 0"/>',
  plug: '<path d="M12 22v-5"/><path d="M9 8V2"/><path d="M15 8V2"/><path d="M18 8v5a4 4 0 0 1-4 4h-4a4 4 0 0 1-4-4V8Z"/>',
  wind: '<path d="M12.8 19.6A2 2 0 1 0 14 16H2"/><path d="M17.5 8a2.5 2.5 0 1 1 2 4H2"/><path d="M9.8 4.4A2 2 0 1 1 11 8H2"/>',
  layers: '<path d="M12.83 2.18a2 2 0 0 0-1.66 0L2.6 6.08a1 1 0 0 0 0 1.83l8.58 3.91a2 2 0 0 0 1.66 0l8.58-3.9a1 1 0 0 0 0-1.83z"/><path d="M2 12a1 1 0 0 0 .58.91l8.6 3.91a2 2 0 0 0 1.65 0l8.58-3.9A1 1 0 0 0 22 12"/><path d="M2 17a1 1 0 0 0 .58.91l8.6 3.91a2 2 0 0 0 1.65 0l8.58-3.9A1 1 0 0 0 22 17"/>',
  clock: '<circle cx="12" cy="12" r="10"/><polyline points="12 6 12 12 16 14"/>',
  sun: '<circle cx="12" cy="12" r="4"/><path d="M12 2v2"/><path d="M12 20v2"/><path d="m4.93 4.93 1.41 1.41"/><path d="m17.66 17.66 1.41 1.41"/><path d="M2 12h2"/><path d="M20 12h2"/><path d="m6.34 17.66-1.41 1.41"/><path d="m19.07 4.93-1.41 1.41"/>',
  moon: '<path d="M12 3a6 6 0 0 0 9 9 9 9 0 1 1-9-9Z"/>',
  usb: '<circle cx="10" cy="7" r="1"/><circle cx="4" cy="20" r="1"/><path d="M4.7 19.3 19 5"/><path d="m21 3-3 1 2 2Z"/><path d="M9.26 7.68 5 12l2 5"/><path d="m10 14 5 2 3.5-3.5"/><path d="m18 12 1-1 1 1-1 1Z"/>',
  shield: '<path d="M20 13c0 5-3.5 7.5-7.66 8.95a1 1 0 0 1-.67-.01C7.5 20.5 4 18 4 13V6a1 1 0 0 1 1-1c2 0 4.5-1.2 6.24-2.72a1.17 1.17 0 0 1 1.52 0C14.51 3.81 17 5 19 5a1 1 0 0 1 1 1z"/>',
  tablet: '<rect width="16" height="20" x="4" y="2" rx="2" ry="2"/><line x1="12" x2="12.01" y1="18" y2="18"/>',
  check: '<path d="M20 6 9 17l-5-5"/>',
  music: '<path d="M9 18V5l12-2v13"/><circle cx="6" cy="18" r="3"/><circle cx="18" cy="16" r="3"/>',
  hourglass: '<path d="M5 22h14"/><path d="M5 2h14"/><path d="M17 22v-4.172a2 2 0 0 0-.586-1.414L12 12l-4.414 4.414A2 2 0 0 0 7 17.828V22"/><path d="M7 2v4.172a2 2 0 0 0 .586 1.414L12 12l4.414-4.414A2 2 0 0 0 17 6.172V2"/>',
  funnel: '<path d="M10 20a1 1 0 0 0 .553.895l2 1A1 1 0 0 0 14 21v-7a2 2 0 0 1 .517-1.341L21.74 4.67A1 1 0 0 0 21 3H3a1 1 0 0 0-.742 1.67l7.225 7.989A2 2 0 0 1 10 14z"/>',
  snow: '<line x1="2" x2="22" y1="12" y2="12"/><line x1="12" x2="12" y1="2" y2="22"/><path d="m20 16-4-4 4-4"/><path d="m4 8 4 4-4 4"/><path d="m16 4-4 4-4-4"/><path d="m8 20 4-4 4 4"/>',
  chev: '<path d="m9 18 6-6-6-6"/>',
  stop: '<path d="m15 9-6 6"/><path d="M2.586 16.726A2 2 0 0 1 2 15.312V8.688a2 2 0 0 1 .586-1.414l4.688-4.688A2 2 0 0 1 8.688 2h6.624a2 2 0 0 1 1.414.586l4.688 4.688A2 2 0 0 1 22 8.688v6.624a2 2 0 0 1-.586 1.414l-4.688 4.688a2 2 0 0 1-1.414.586H8.688a2 2 0 0 1-1.414-.586z"/><path d="m9 9 6 6"/>',
  router: '<rect width="20" height="8" x="2" y="14" rx="2"/><path d="M6.01 18H6"/><path d="M10.01 18H10"/><path d="M15 10v4"/><path d="M17.84 7.17a4 4 0 0 0-5.66 0"/><path d="M20.66 4.34a8 8 0 0 0-11.31 0"/>',
  cpu: '<rect width="16" height="16" x="4" y="4" rx="2"/><rect width="6" height="6" x="9" y="9" rx="1"/><path d="M15 2v2"/><path d="M15 20v2"/><path d="M2 15h2"/><path d="M2 9h2"/><path d="M20 15h2"/><path d="M20 9h2"/><path d="M9 2v2"/><path d="M9 20v2"/>',
  palette: '<circle cx="13.5" cy="6.5" r=".5" fill="currentColor"/><circle cx="17.5" cy="10.5" r=".5" fill="currentColor"/><circle cx="8.5" cy="7.5" r=".5" fill="currentColor"/><circle cx="6.5" cy="12.5" r=".5" fill="currentColor"/><path d="M12 2C6.5 2 2 6.5 2 12s4.5 10 10 10c.926 0 1.648-.746 1.648-1.688 0-.437-.18-.835-.437-1.125-.29-.289-.438-.652-.438-1.125a1.64 1.64 0 0 1 1.668-1.668h1.996c3.051 0 5.555-2.503 5.555-5.554C21.965 6.012 17.461 2 12 2z"/>',
  history: '<path d="M3 12a9 9 0 1 0 9-9 9.75 9.75 0 0 0-6.74 2.74L3 8"/><path d="M3 3v5h5"/><path d="M12 7v5l4 2"/>',
};

/* Returns the markup of one sprite icon. */
const ic = (id, cls = '') => `<svg class="ic ${cls}" aria-hidden="true"><use href="#i-${id}"/></svg>`;

/* Formats a number with d decimals, or the unavailable word for null. */
const fmt = (v, d = 0) => (v === null || v === undefined || Number.isNaN(v) ? 'Unavailable' : Number(v).toFixed(d));

/* Formats seconds as h:mm:ss, or m:ss under one hour. */
function dur(s) {
  /* h, m, r: whole hours, minutes, and seconds. */
  const t = Math.max(0, Math.round(s));
  const h = Math.floor(t / 3600), m = Math.floor((t % 3600) / 60), r = t % 60;
  return h ? `${h}:${String(m).padStart(2, '0')}:${String(r).padStart(2, '0')}` : `${m}:${String(r).padStart(2, '0')}`;
}

/* Clamps v to the range lo..hi. */
const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, v));

/* The mockup runtime: the state, the page configuration, and the harness. */
const Mock = {
  /* The current state document stand-in. */
  state: {},
  /* The page configuration from Mock.init. */
  cfg: null,
  /* The app root element. */
  app: null,
  /* The first state of the page, before any scenario patch. */
  base: null,

  /* Returns true when decorative motion is off: the reduced-motion preference or the harness Motion switch. */
  still() {
    return matchMedia('(prefers-reduced-motion: reduce)').matches || document.documentElement.dataset.motion === 'off';
  },

  /* Merges a patch into the state and renders. */
  set(patch) {
    Object.assign(this.state, patch);
    this.render();
  },

  /* Renders the state through the page renderer. */
  render() {
    this.cfg.render(this.state, this);
  },

  /* Runs a DOM update inside a view transition where the browser supports it and motion is on. */
  transition(update) {
    if (!document.startViewTransition || this.still()) return update();
    document.startViewTransition(update).ready.catch(() => {});
  },

  /* Opens the confirm dialog and resolves true when the user confirms. */
  confirm({ title, body, ok, danger }) {
    /* dlg: the shared dialog element, created once. */
    let dlg = document.getElementById('mkConfirm');
    if (!dlg) {
      dlg = document.createElement('dialog');
      dlg.id = 'mkConfirm';
      dlg.className = 'confirm';
      dlg.setAttribute('closedby', 'any');
      dlg.setAttribute('aria-labelledby', 'mkConfirmT');
      dlg.innerHTML = '<form method="dialog"><h2 id="mkConfirmT"></h2><p></p><div class="btns"><button class="btn" value="no">Cancel</button><button class="btn" value="yes"></button></div></form>';
      document.body.append(dlg);
    }
    dlg.querySelector('h2').textContent = title;
    dlg.querySelector('p').textContent = body;
    /* okBtn: the confirm button, styled as a danger action when requested. */
    const okBtn = dlg.querySelector('[value=yes]');
    okBtn.textContent = ok;
    okBtn.className = `btn ${danger ? 'danger' : 'primary'}`;
    dlg.returnValue = '';
    dlg.showModal();
    return new Promise(res => dlg.addEventListener('close', () => res(dlg.returnValue === 'yes'), { once: true }));
  },

  /* Starts the mockup: sprite, harness, screen tabs, range fill, toggletips, the first render, and the simulation tick. */
  init(cfg) {
    this.cfg = cfg;
    this.app = document.querySelector('.app');
    document.body.insertAdjacentHTML('afterbegin', `<svg width="0" height="0" style="position:absolute" aria-hidden="true">${Object.entries(ICONS)
      .map(([k, v]) => `<symbol id="i-${k}" viewBox="0 0 24 24">${v}</symbol>`).join('')}</svg>`);
    /* Expands every [data-ic] placeholder into its icon. */
    document.querySelectorAll('[data-ic]').forEach(el => el.insertAdjacentHTML('afterbegin', ic(el.dataset.ic)));
    this.harness();
    this.screens();
    this.ranges(document);
    this.tips();
    /* scn: the scenario that the harness selected from the hash or by default. */
    const scn = document.getElementById('mkScn').value;
    this.state = Object.assign(structuredClone(this.base), structuredClone(cfg.scenarios[scn].patch || {}));
    this.render();
    if (cfg.tick) setInterval(() => cfg.tick(this.state, this), 1000);
  },

  /* Builds the harness bar: option tabs, scenario, width, theme, and motion. The address hash keeps the choices. */
  harness() {
    /* cfg: the page configuration; q: the hash parameters; bar: the harness bar element. */
    const cfg = this.cfg;
    this.base = structuredClone(cfg.state);
    const q = new URLSearchParams(location.hash.slice(1));
    const bar = document.querySelector('.mk-bar');
    /* opts: the option radio labels. */
    const opts = Object.entries(cfg.options).map(([k, o]) =>
      `<label><input type="radio" name="mkOpt" value="${k}"><span>${k.toUpperCase()} · ${o.title}</span></label>`).join('');
    bar.innerHTML = `<h1><a href="index.html">Mockups</a><span aria-hidden="true">/</span>${cfg.title}</h1>
      <fieldset class="seg" aria-label="Design option">${opts}</fieldset>
      <label class="mk-l">Scenario <select id="mkScn">${Object.entries(cfg.scenarios).map(([k, s]) => `<option value="${k}">${s.label}</option>`).join('')}</select></label>
      <label class="mk-l">Width <select id="mkW"><option value="390">Phone 390</option><option value="820">Tablet 820</option><option value="1280">Desktop 1280</option></select></label>
      <label class="mk-l">Theme <select id="mkT"><option value="light dark">System</option><option value="light">Light</option><option value="dark">Dark</option></select></label>
      <label class="mk-l">Motion <input type="checkbox" class="sw" role="switch" id="mkM" checked></label>`;
    /* frame: the frame element that sets the layout width. */
    const frame = document.querySelector('.mk-frame');
    /* save: writes the current choices to the hash without a history entry. */
    const save = () => {
      /* p: the hash parameters to write. */
      const p = new URLSearchParams({ o: this.app.dataset.option, s: document.getElementById('mkScn').value, w: document.getElementById('mkW').value,
        t: document.getElementById('mkT').value, m: document.documentElement.dataset.motion === 'off' ? 'off' : 'on' });
      history.replaceState(null, '', `#${p}`);
    };
    /* setOpt: shows one design option and its notes. */
    const setOpt = k => {
      this.transition(() => {
        this.app.dataset.option = k;
        document.querySelector('.mk-notes').innerHTML = cfg.options[k].notes;
        this.render();
      });
    };
    /* first: the option from the hash, or the first option. */
    const first = cfg.options[q.get('o')] ? q.get('o') : Object.keys(cfg.options)[0];
    bar.querySelector(`input[value="${first}"]`).checked = true;
    this.app.dataset.option = first;
    document.querySelector('.mk-notes').innerHTML = cfg.options[first].notes;
    bar.querySelectorAll('input[name=mkOpt]').forEach(r => r.addEventListener('change', () => { setOpt(r.value); save(); }));
    /* scn, w, t: the scenario, width, and theme selects. */
    const scn = document.getElementById('mkScn'), w = document.getElementById('mkW'), t = document.getElementById('mkT');
    if (cfg.scenarios[q.get('s')]) scn.value = q.get('s');
    if (q.get('w')) w.value = q.get('w');
    if (q.get('t')) t.value = q.get('t');
    /* applyScn: resets the state to the first state plus the scenario patch. */
    const applyScn = () => {
      this.state = Object.assign(structuredClone(this.base), structuredClone(cfg.scenarios[scn.value].patch || {}));
      this.render();
    };
    /* applyW: sets the frame width, and a phone height for the phone width. */
    const applyW = () => {
      frame.style.width = '';
      frame.style.setProperty('--mk-w', `${w.value}px`);
      frame.style.setProperty('--mk-h', w.value === '390' ? '844px' : '2000px');
    };
    /* applyT: sets the page color scheme, which every light-dark() token follows. */
    const applyT = () => {
      document.documentElement.style.colorScheme = t.value;
    };
    scn.addEventListener('change', () => { this.transition(applyScn); save(); });
    w.addEventListener('change', () => { applyW(); save(); });
    t.addEventListener('change', () => { applyT(); save(); });
    /* m: the Motion switch, which sets data-motion=off on the root. */
    const m = document.getElementById('mkM');
    m.checked = q.get('m') !== 'off';
    /* applyM: mirrors the Motion switch into the root attribute and renders, so script-driven motion follows too. */
    const applyM = () => {
      if (m.checked) delete document.documentElement.dataset.motion;
      else document.documentElement.dataset.motion = 'off';
      this.render();
    };
    m.addEventListener('change', () => { applyM(); save(); });
    applyW();
    applyT();
    if (!m.checked) document.documentElement.dataset.motion = 'off';
  },

  /* Shows one app screen and marks its tab. */
  show(name) {
    this.app.querySelectorAll('.tabs button[data-screen]').forEach(o => {
      if (o.dataset.screen === name) o.setAttribute('aria-current', 'page'); else o.removeAttribute('aria-current');
    });
    this.app.querySelectorAll('.screen').forEach(s => { s.hidden = s.dataset.screen !== name; });
    this.app.closest('.mk-frame').scrollTop = 0;
  },

  /* Opens a screen, then one of its details groups, scrolls the group into view, and moves the focus to its summary. A status row
   * on the main screen uses it to reach the settings that change that status. */
  goto(name, id) {
    /* d: the details group to open. */
    const d = document.getElementById(id);
    this.transition(() => {
      this.show(name);
      if (d) d.open = true;
    });
    setTimeout(() => {
      d?.scrollIntoView({ block: 'start' });
      d?.querySelector('summary')?.focus({ preventScroll: true });
    }, 60);
  },

  /* Makes a button act on the second press within 3 s. The first press arms it and announces the next step; a blur or the
   * timeout disarms it. Used for the persistent stop action, where a stray tap must do nothing and a deliberate one must be fast. */
  armable(btn, armedText, say, action) {
    /* label: the idle text; live: the announcement region; timer: the disarm timeout. */
    const label = btn.lastElementChild.textContent;
    const live = document.getElementById('mkLive');
    let timer = 0;
    /* reset: disarms the button. */
    const reset = () => {
      clearTimeout(timer);
      if (btn.dataset.armed === undefined) return;
      delete btn.dataset.armed;
      btn.lastElementChild.textContent = label;
    };
    btn.addEventListener('click', () => {
      if (btn.getAttribute('aria-disabled') === 'true') return;
      if (btn.dataset.armed !== undefined) { reset(); live.textContent = ''; action(); return; }
      btn.dataset.armed = '';
      btn.lastElementChild.textContent = armedText;
      live.textContent = say;
      timer = setTimeout(reset, 3000);
    });
    btn.addEventListener('blur', reset);
  },

  /* Wires the app tabs: each tab button shows the screen with the same data-screen value. */
  screens() {
    this.app.querySelectorAll('.tabs button[data-screen]').forEach(b => b.addEventListener('click', () => {
      this.transition(() => this.show(b.dataset.screen));
    }));
    this.app.insertAdjacentHTML('beforeend', '<p class="vh" id="mkLive" aria-live="assertive"></p>');
  },

  /* Keeps --p of every range input in step with its value, so the fill paints in every engine. */
  ranges(root) {
    root.querySelectorAll('input[type=range]').forEach(r => {
      /* paint: writes the fill percentage. */
      const paint = () => r.style.setProperty('--p', `${((r.value - r.min) * 100) / (r.max - r.min)}%`);
      r.addEventListener('input', paint);
      paint();
    });
  },

  /* Falls back from popover=hint to auto for toggletips in browsers that do not support hint, so a clicked tip still closes. */
  tips() {
    /* probe: a test element that reports the popover type the browser uses. */
    const probe = document.createElement('div');
    probe.popover = 'hint';
    if (probe.popover === 'hint') return;
    document.addEventListener('beforetoggle', ({ target, newState }) => {
      if (newState === 'open' && target.getAttribute('popover') === 'hint') target.popover = 'auto';
    }, true);
  },
};
