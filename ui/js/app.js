/* Panda Status device UI, part 3: router, the Beacon light bar, the print lifecycle diagram, and the Status page. */

/* Light profile names in lifecycle order. */
const STATES = ['idle', 'preparing', 'printing', 'paused', 'finished', 'error'];
/* Effect names from API.md. */
const FXS = ['static', 'breathing', 'strobe', 'wave', 'marquee', 'color_cycle', 'rainbow', 'progress'];
/* LED channel orders from API.md. */
const ORDERS = ['GRB', 'RGB', 'BRG', 'RBG', 'GBR', 'BGR'];
/* Returns the display name of an effect. */
const fxName = k => t('fx_' + k);
/* Returns true when the bar shows the manual light instead of printer states. */
const manualMode = () => !!CFG && (CFG.source === 'none' || CFG.light.mode === 'manual');
/* Returns true when a direct printer is bound. */
const bound = () => !!CFG && !!(CFG.printer.serial || CFG.printer.ip);

/* ---------- Router ---------- */
/* The screen that shows now. */
let screen = '';
/* Shows one screen by id. */
function go(id) {
  if (!$(`main [data-screen="${id}"]`)) id = 'status';
  if (screen === 'setup' && id !== 'setup') suLeave();
  screen = id; document.documentElement.dataset.screen = id;
  $$('main [data-screen]').forEach(x => { x.hidden = x.dataset.screen !== id; });
  $$('.tabs a').forEach(a => (a.hash === '#' + id ? a.setAttribute('aria-current', 'page') : a.removeAttribute('aria-current')));
  $('#suLeave').hidden = !(id === 'setup' && CFG && CFG.device.setup_done);
  if (id === 'setup') suShow();
  scrollTo(0, 0); emit('screen'); caption();
}
addEventListener('hashchange', () => go(location.hash.slice(1)));
document.addEventListener('click', e => {
  /* a: a link that opens setup at a given step. */
  const a = e.target.closest('[data-setup-step]');
  if (!a) return;
  SU.step = +a.dataset.setupStep;
  if (screen === 'setup') { e.preventDefault(); suGo(SU.step); }
});

/* ---------- Beacon: the drawn bar from state.light.frame, its glow, and the caption ---------- */
/* The strip element of the drawn bar. */
const live = $('#live');
/* Draws the current device frame and sets the page glow to its average color. */
function drawBar() {
  /* f: the frame colors; a: their average; m: the brightest channel of the average. */
  let f = parseFrame(ST && ST.light.frame);
  if (!f.length) f = Array.from({ length: (CFG && CFG.light.led_count) || 25 }, () => [0, 0, 0]);
  /* Lit LEDs look bright in a room, so the drawing lifts dim values the same way the mockup did. */
  paint(live, f.map(c => { const mx = Math.max(...c); return mx ? sc(c, (76 + 0.7 * mx) / mx) : c; }));
  const a = [0, 1, 2].map(k => f.reduce((s, c) => s + c[k], 0) / f.length);
  const m = Math.max(...a, 1);
  document.documentElement.style.setProperty('--glow', m < 6 ? 'transparent' : rgb(sc(a, Math.min(1, 255 / m))));
}
/* Running device preview: state name and the time it ends. */
const PV = { state: null, until: 0 };
/* Updates the caption under the bar and the preview pill. */
function caption() {
  if (!ST || !CFG) return;
  /* L: the light part of the state; a, b: the bold and the plain caption text. */
  const L = ST.light; let a, b;
  if (screen === 'setup') { a = t('cap_setup'); b = t('step_of', SU.step, 5); }
  else if (L.color_test) { a = t('cap_test'); b = t('cap_test_fx'); }
  else if (!L.power) { a = t('cap_off'); b = t('cap_off_fx'); }
  else if (L.standby) { a = t('cap_standby'); b = t('cap_standby_fx'); }
  else if (L.preview) { a = t('st_' + L.preview.state); b = fxName((CFG.light.states[L.preview.state] || {}).effect); }
  else if (manualMode()) { a = t('cap_manual'); b = fxName(CFG.light.manual.effect); }
  else {
    /* p: the profile of the shown state. */
    const p = CFG.light.states[L.state] || {};
    a = t('st_' + L.state); b = fxName(p.effect) + (p.fill && L.state === 'printing' ? t('cap_fill') : '') + (L.finish_hold ? t('cap_hold') : '');
  }
  $('#capState').textContent = a; $('#capFx').textContent = b;
  pinText();
}
/* Updates the preview pill with the seconds left. */
function pinText() {
  /* left: whole seconds until the preview ends. */
  const left = Math.max(0, Math.ceil((PV.until - Date.now()) / 1000));
  $('#pinPill').hidden = !PV.state || screen === 'setup';
  if (PV.state) $('#pinTxt').textContent = t('cap_preview', t('st_' + PV.state), left);
}
setInterval(() => { if (PV.state) pinText(); }, 500);
$('#pinStop').addEventListener('click', () => cmd('preview_stop').catch(e => toast(e.message)));
on('state', () => {
  /* p: the preview from the state, or null. */
  const p = ST.light.preview;
  PV.state = p ? p.state : null; PV.until = p ? Date.now() + p.left_s * 1000 : 0;
  drawBar(); caption();
  $$('.node').forEach(nd => nd.classList.toggle('pinned', nd.dataset.node === PV.state));
});
on('cfg', caption); on('lang', caption);
on('reach', () => { $('#connPill').hidden = LIVE.reach; });

/* ---------- Print lifecycle diagram: Status (read-only list) and Lights (state picker) ---------- */
/* Branch lines: a side branch on phones, a fork on wide panels. */
const FORK = '<svg class="fork narrow" viewBox="0 0 100 100" preserveAspectRatio="none" aria-hidden="true"><path d="M0 25H100M50 25V75H100"/></svg>'
  + '<svg class="fork wide" viewBox="0 0 100 100" preserveAspectRatio="none" aria-hidden="true"><path d="M50 0V50M25 50H75M25 50V100M75 50V100"/></svg>';
/* Returns the markup of one lifecycle node. o: {prof, now, pick, sel, pct, src}. */
function lifeNode(id, o) {
  /* c: the profile; now: true for the current state; tag and attrs: element type and its attributes. */
  const c = o.prof[id]; const now = o.now === id;
  const tag = o.pick ? 'button' : 'div';
  const attrs = o.pick ? ` type="button" aria-pressed="${o.sel === id}"` : ` role="listitem"${now ? ' aria-current="true"' : ''}`;
  const prog = id === 'printing' && o.pct >= 0 ? `<span class="prog" style="--p:${o.pct}%" aria-hidden="true"></span>` : '';
  const branch = id === 'paused' || id === 'error' ? `<span class="vh">${esc(t('life_branch'))}</span>` : '';
  return `<${tag} class="node${now ? ' now' : ''}${PV.state === id ? ' pinned' : ''}" data-node="${id}"${attrs}><span class="nh"><b>${esc(t('st_' + id))}</b>${branch}${now ? `<span class="nowtag">${esc(t('now'))}</span>` : ''}</span><span class="mini" data-mini-state="${id}" data-mini-src="${o.src}" aria-hidden="true"></span><small data-sum="${id}">${esc(fxName(c.effect))} · ${c.brightness}%</small>${prog}</${tag}>`;
}
/* Returns the markup of the whole diagram. */
const lifeHTML = o => FORK + STATES.map(id => lifeNode(id, o)).join('');
/* Paints the mini strips of theme cards and lifecycle nodes. */
painters.push(tm => {
  $$('[data-mini-theme]').forEach(el => { if (visible(el)) paint(el, fxFrame(THEMES[el.dataset.miniTheme].states.printing, tm, 20, 60)); });
  $$('[data-mini-state]').forEach(el => {
    if (!visible(el)) return;
    /* id: the state; p: its profile from the draft or the saved settings. */
    const id = el.dataset.miniState; const p = (el.dataset.miniSrc === 'draft' ? DRAFT : CFG.light).states[id];
    paint(el, fxFrame(p, tm, 20, id === 'printing' ? 60 : -1));
  });
  $$('[data-mini-manual]').forEach(el => { if (visible(el)) paint(el, fxFrame(DRAFT.manual, tm, 20, 60)); });
});

/* ---------- Status ---------- */
/* Text of the last "Printer moved" event that arrived while the page was open. */
let MOVED = '';
/* Returns the markup of a note box. */
const note = (tone, icon, title, body, extra = '', role = tone === 'bad' || tone === 'warn' ? 'alert' : 'status') =>
  `<div class="note ${tone}" role="${role}">${ic(icon)}<div><p><b>${esc(title)}</b></p>${body ? `<p>${esc(body)}</p>` : ''}${extra}</div></div>`;
/* Renders the Status page from the state and settings. */
function renderStatus() {
  if (!ST || !CFG) return;
  /* P: the printer state; src: the data source; link: the link word; name: the printer name; viaHA: HA source. */
  const P = ST.printer; const src = CFG.source; const link = P.link; const viaHA = src === 'ha';
  const name = P.name || CFG.printer.name || t('your_printer');
  /* n: the note markup. */
  let n = '';
  if (src === 'ha' && !CFG.ha.enabled) n = note('warn', 'circle-alert', t('n_ha_off_t'), t('n_ha_off_p'), `<div class="btns"><a class="btn sm" href="#ha">${esc(t('nav_ha'))}</a></div>`);
  else if (src !== 'none' && (src === 'ha' || bound())) {
    if (link === 'auth_failed') n = note('bad', 'lock', t('n_code_t'), t('n_code_p'), `<form class="btns" style="padding-left:0" data-fixcode novalidate><input type="text" class="mono" maxlength="8" autocomplete="off" placeholder="${esc(t('code_new'))}" aria-label="${esc(t('code_new'))}" style="max-width:200px"><button class="btn sm primary" type="submit">${esc(t('code_save'))}</button></form>`);
    else if (link === 'offline' || link === 'stale') n = viaHA
      ? note('warn', 'wifi-off', t('n_ha_nostat_t'), t('n_ha_nostat_p', fmtAgo(P.age_s)), `<div class="btns"><a class="btn sm" href="#ha">${esc(t('nav_ha'))}</a></div>`)
      : note('warn', 'wifi-off', t('n_off_t', name), t('n_off_p', fmtAgo(P.age_s)) + (CFG.printer.auto_address ? '' : ' ' + t('n_off_fixed')), `<div class="btns"><button class="btn sm" type="button" data-retry>${ic('refresh-cw')}${esc(t('retry'))}</button><a class="btn sm" href="#device">${esc(t('pr_settings'))}</a></div>`);
    else if (link === 'connecting') n = `<div class="note info" role="status">${spinIc()}<div><p><b>${esc(viaHA ? t('n_conn_ha') : t('n_conn', name))}</b></p></div></div>`;
  }
  setHTML($('#pNote'), n);
  setHTML($('#movedNote'), MOVED && src === 'bambu' ? `<div class="note ok" role="status">${ic('circle-check')}<div><p><b>${esc(MOVED)}</b></p><p>${esc(t('moved_p'))}</p></div><button class="iconbtn dismiss" type="button" data-dismiss aria-label="${esc(t('dismiss'))}" title="${esc(t('dismiss'))}">${ic('x')}</button></div>` : '');
  renderHero(P, src, link, name);
  /* tone and word: the printer dot class and the link word. */
  const tone = { live: 'ok', connecting: '', stale: 'warn', offline: 'warn', auth_failed: 'bad', off: '' }[link] ?? '';
  $('#prDot').className = 'dot ' + (src === 'none' ? '' : tone);
  $('#prLink').textContent = src === 'none' ? t('l_unused') : src === 'bambu' && !bound() ? t('l_none') : t((viaHA && link === 'offline' ? 'lh_' : 'l_') + link);
  $('#prName').textContent = src === 'none' || (src === 'bambu' && !bound()) ? t('no_printer') : name;
  $('#prMeta').textContent = src === 'none' ? t('pm_manual') : viaHA ? t('pm_ha') : !bound() ? t('pm_setup') : [P.model || CFG.printer.model, P.ip || CFG.printer.ip].filter(Boolean).join(' · ');
  $('#prIc use').setAttribute('href', viaHA ? '#i-house' : src === 'none' ? '#i-lightbulb' : '#i-printer');
  $('#srcMeta').textContent = src === 'none' ? t('src_none') : `${t('src_' + src)} · ${t('last_status', fmtAgo(P.age_s))}`;
  $$('[data-power]').forEach(x => { x.checked = ST.light.power; });
  /* now: the state the bar follows, when the data is live. */
  const now = link === 'live' && !manualMode() ? ST.light.state : '';
  setHTML($('#lifeS'), lifeHTML({ prof: CFG.light.states, now, pct: now && ['printing', 'paused'].includes(P.phase) && P.progress !== null ? P.progress : -1, src: 'cfg' }));
  $$('[data-needs-printer]').forEach(x => { x.hidden = CFG.source === 'none'; });
}
/* Renders the big status panel. */
function renderHero(P, src, link, name) {
  /* h: the hero element. */
  const h = $('#hero');
  if (src === 'none') {
    h.className = 'panel hero';
    setHTML(h, `<p class="file">${esc(t('h_manual_file'))}</p><div class="hero-row"><h2>${esc(t(ST.light.power ? 'h_manual_on' : 'h_manual_off'))}</h2></div><p style="color:var(--text-2)">${esc(t('h_manual_p'))}</p><div class="btns" style="padding:16px 0 0"><a class="btn primary" href="#lights">${ic('lightbulb')}${esc(t('h_change_light'))}</a><a class="btn" href="#setup" data-setup-step="3">${ic('printer')}${esc(t('h_connect'))}</a></div>`);
    return;
  }
  if (src === 'bambu' && !bound()) {
    h.className = 'panel empty';
    setHTML(h, `${ic('printer')}<h2>${esc(t('h_none_t'))}</h2><p>${esc(t('h_none_p'))}</p><a class="btn primary" href="#setup" data-setup-step="3">${ic('search')}${esc(t('h_none_go'))}</a>`);
    return;
  }
  h.className = 'panel hero';
  /* ph: the phase; job: the job file; known: true when a phase is known; showJob: progress applies; old: last-known prefix. */
  const ph = P.phase; const job = P.job || ''; const known = ph !== 'unknown';
  const showJob = ['printing', 'paused'].includes(ph);
  const old = link !== 'live' && known ? t('last_known') + ' · ' : '';
  const word = P.error ? t('ph_attention') : t('ph_' + ph);
  const sub = P.error ? (P.print_error ? t('sub_err_code', P.print_error.toString(16).toUpperCase().padStart(8, '0')) : t('sub_err'))
    : { printing: job, preparing: [P.stage_text || t('sub_prep'), job].filter(Boolean).join(' · '), paused: [P.layer !== null ? t('sub_paused_at', P.layer) : t('ph_paused'), job].filter(Boolean).join(' · '), finished: t('sub_finished'), idle: t('sub_idle'), failed: t('sub_failed'), unknown: link === 'live' ? t('sub_unknown') : t('sub_unknown_off') }[ph];
  const pct = P.progress;
  /* facts: the fact blocks markup. */
  let facts = '';
  if (showJob && P.layer !== null) facts += `<div><dt>${ic('layers')}${esc(t('layer'))}</dt><dd>${P.layer}${P.total_layers ? `<span>${esc(t('of_n', P.total_layers))}</span>` : ''}</dd></div>`;
  if (showJob && P.remaining_min !== null) {
    /* end: the clock time when the print ends. */
    const end = new Date(Date.now() + P.remaining_min * 60000).toLocaleTimeString(LANG === 'zh' ? 'zh-CN' : [], { hour: '2-digit', minute: '2-digit' });
    facts += `<div><dt>${ic('clock')}${esc(t('time_left'))}</dt><dd>${esc(fmtLeft(P.remaining_min))}<span>${esc(t('done_at', end))}</span></dd></div>`;
  }
  /* temp: one temperature fact. */
  const temp = (icon, label, v, tg) => (v === null ? '' : `<div><dt>${ic(icon)}${esc(t(label))}</dt><dd>${Math.round(v)} °C${tg !== null ? `<span>${esc(t('target', Math.round(tg)))}</span>` : ''}</dd></div>`);
  facts += temp('flame', 'nozzle', P.nozzle, P.nozzle_target) + temp('thermometer', 'bed', P.bed, P.bed_target);
  setHTML(h, `<p class="file">${esc(old + (sub || ''))}</p><div class="hero-row"><h2>${esc(word)}</h2>${showJob && pct !== null ? `<p class="pct">${pct}<small>%</small></p>` : ph === 'finished' ? '<p class="pct">100<small>%</small></p>' : ''}</div>
    ${showJob && pct !== null ? `<div class="track" role="progressbar" aria-label="${esc(t('progress'))}" aria-valuemin="0" aria-valuemax="100" aria-valuenow="${pct}"><span style="--p:${pct}%"></span></div>` : ''}
    ${P.warning && !P.error ? `<p class="warnchip" style="margin-top:12px">${ic('triangle-alert')}${esc(t('warning'))}</p>` : ''}
    ${facts ? `<dl class="facts">${facts}</dl>` : ''}`);
}
/* Handles the buttons inside the Status notes. */
$('#pNote').addEventListener('click', async e => {
  /* r: the Try again button. */
  const r = e.target.closest('[data-retry]'); if (!r) return;
  busy(r, true, t('trying'));
  try { await cmd('refresh'); toast(t('retry_sent')); } catch (err) { toast(err.message); }
  busy(r, false);
});
$('#pNote').addEventListener('submit', async e => {
  e.preventDefault();
  /* inp: the code input; v: the code. */
  const inp = $('input', e.target); const v = inp.value.trim();
  if (v.length !== 8) { inp.setAttribute('aria-invalid', 'true'); toast(t('code_len')); inp.focus(); return; }
  try { await saveCfg({ printer: { access_code: v } }); toast(t('code_saved')); } catch (err) { toast(err.message); }
});
$('#movedNote').addEventListener('click', e => { if (e.target.closest('[data-dismiss]')) { MOVED = ''; renderStatus(); } });
on('log', add => {
  /* m: the newest "Printer moved" event in the new events. */
  const m = (add || []).filter(x => /^Printer moved to /.test(x.msg)).pop();
  if (!m) return;
  MOVED = m.msg; renderStatus();
  if (screen !== 'status') toast(m.msg);
});
$$('[data-power]').forEach(x => x.addEventListener('change', async () => {
  try { await cmd('power', { on: x.checked }); } catch (e) { x.checked = !x.checked; toast(e.message); }
}));
['state', 'cfg', 'lang', 'adv'].forEach(ev => on(ev, renderStatus));
