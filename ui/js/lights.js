/* Panda Status device UI, part 4: the Lights page with power, brightness, mode, themes, the state editor, and bar settings. */

/* Returns one complete light profile. */
const prof = (effect, color, brightness, speed, fill = false, rest = '#000000') => ({ effect, color, brightness, speed, fill, rest });
/* Theme presets. Each one writes all six state profiles. Classic equals the firmware defaults. */
const THEMES = {
  classic: { states: {
    idle: prof('breathing', '#ffffff', 25, 30), preparing: prof('wave', '#ffb000', 70, 50), printing: prof('static', '#ffffff', 80, 50, true, '#101010'),
    paused: prof('breathing', '#ffb000', 70, 40), finished: prof('static', '#00c853', 80, 50), error: prof('breathing', '#ff1a1a', 100, 35) } },
  calm: { states: {
    idle: prof('static', '#fff1dc', 12, 20), preparing: prof('breathing', '#fff1dc', 40, 25), printing: prof('static', '#fff1dc', 45, 20, true, '#1c1710'),
    paused: prof('breathing', '#ffcf7a', 40, 20), finished: prof('static', '#a8ffcb', 50, 20), error: prof('breathing', '#ff8a3d', 60, 30) } },
  party: { states: {
    idle: prof('color_cycle', '#ff00aa', 40, 30), preparing: prof('marquee', '#00e5ff', 80, 70), printing: prof('rainbow', '#ffffff', 80, 50, true, '#120018'),
    paused: prof('breathing', '#ff00aa', 70, 40), finished: prof('rainbow', '#ffffff', 100, 80), error: prof('strobe', '#ff1f3d', 100, 70) } },
  work: { states: {
    idle: prof('static', '#ffffff', 90, 1), preparing: prof('static', '#ffffff', 90, 1), printing: prof('static', '#ffffff', 100, 1),
    paused: prof('static', '#ffd27a', 90, 1), finished: prof('static', '#ffffff', 100, 1), error: prof('breathing', '#ff1f3d', 100, 50) } },
};
/* Light settings that the Save button writes. Power, brightness, and mode save at once. */
const DKEYS = ['states', 'manual', 'reverse', 'standby_min', 'finish_hold_min', 'led_count', 'color_order', 'current_ma'];
/* Standby choices in minutes. 0 is off. */
const STANDBY = [0, 5, 15, 30, 60, 120, 240];
/* Finished-hold choices in minutes. */
const HOLDS = [0, 5, 15, 30, 60, 120, 240];
/* Unsaved copy of the light settings that the editors change. */
let DRAFT = null;
/* The saved light settings that the draft started from. */
let BASE = null;
/* The state that the editor shows. */
let sel = store.get('sel', 'printing');
/* Deep copy through JSON, which also works in older web views. */
const clone = o => JSON.parse(JSON.stringify(o));
/* Returns the saved-by-Save part of a light settings object as JSON text. */
const pickJ = o => JSON.stringify(DKEYS.map(k => o[k]));
/* Returns true when the draft has unsaved changes. */
const lDirty = () => !!DRAFT && pickJ(DRAFT) !== pickJ(BASE);
/* Returns the theme id that matches the given states, or "" for custom states. */
function themeOf(states) {
  /* j: the states as JSON in a fixed field order. */
  const j = s => JSON.stringify(STATES.map(id => ['effect', 'color', 'brightness', 'speed', 'fill', 'rest'].map(k => s[id][k])));
  return Object.keys(THEMES).find(id => j(THEMES[id].states) === j(states)) || '';
}
/* Starts a fresh draft from the saved settings and redraws the page. */
function resetDraft() { BASE = clone(CFG.light); DRAFT = clone(CFG.light); renderLights(); }
on('cfg', () => { if (!DRAFT || !lDirty() || pickJ(DRAFT) === pickJ(CFG.light)) resetDraft(); else renderTop(); });

/* Fills a select with values and labels and selects the current value. Adds the current value when it is not a choice. */
function fillSelect(el, values, cur, label) {
  /* vs: the choices plus the current value. */
  const vs = values.includes(cur) ? values : [...values, cur].sort((a, b) => a - b);
  el.innerHTML = vs.map(v => `<option value="${v}"${v === cur ? ' selected' : ''}>${esc(label(v))}</option>`).join('');
}
/* Returns the label of a minutes choice. */
const minLabel = (zeroKey, prefix) => v => (v === 0 ? t(zeroKey) : t(prefix, v >= 60 && v % 60 === 0 ? t(v === 60 ? 'hour1' : 'hours', v / 60) : t('min', v)));

/* Updates the controls that save at once, and the parts that depend on the source and mode. */
function renderTop() {
  if (!CFG || !DRAFT) return;
  /* m: true when the bar shows the manual light. */
  const m = manualMode();
  if (ST) $$('[data-power]').forEach(x => { x.checked = ST.light.power; });
  $('#modeRow').hidden = CFG.source === 'none';
  $$('[data-mode]').forEach(b => b.setAttribute('aria-pressed', String(b.dataset.mode === CFG.light.mode)));
  if (document.activeElement !== $('#bri')) { $('#bri').value = CFG.light.brightness; $('#briOut').textContent = CFG.light.brightness + '%'; }
  $('#manualGroup').hidden = !m;
  $('#manualHelp').textContent = t(CFG.source === 'none' ? 'manual_help_none' : 'manual_help_mode');
  $('#themeGroup').hidden = CFG.source === 'none';
  $('#statesGroup').hidden = CFG.source === 'none';
  syncSaveBar();
}
/* Redraws the whole Lights page from the draft. */
function renderLights() {
  if (!CFG || !DRAFT) return;
  $('#themes').innerHTML = Object.keys(THEMES).map(id => `<button type="button" class="theme" data-theme="${id}"><span class="mini" data-mini-theme="${id}" aria-hidden="true"></span><b>${esc(t('th_' + id))}</b><small>${esc(t('th_' + id + '_n'))}</small></button>`).join('');
  renderLifeL(); renderEditor(); renderManual();
  $('#rev').checked = DRAFT.reverse;
  fillSelect($('#standby'), STANDBY, DRAFT.standby_min, minLabel('never', 'after'));
  fillSelect($('#hold'), HOLDS, DRAFT.finish_hold_min, minLabel('hold_0', 'for'));
  $('#order').innerHTML = ORDERS.map(o => `<option${o === DRAFT.color_order ? ' selected' : ''}>${o}</option>`).join('');
  $('#cur').value = DRAFT.current_ma; $('#curOut').textContent = DRAFT.current_ma + ' mA';
  renderTop();
}
/* Updates the theme buttons, the custom hint, the LED counters, and the save bar. */
function syncSaveBar() {
  /* th: the theme that matches the draft. */
  const th = themeOf(DRAFT.states);
  $$('[data-theme]').forEach(b => b.setAttribute('aria-pressed', String(b.dataset.theme === th)));
  $('#customHint').hidden = !!th;
  $$('[data-stepper=lt] [data-led-out]').forEach(o => { o.textContent = DRAFT.led_count; });
  $('#saveBar').hidden = !lDirty();
}
/* Draws the lifecycle diagram as a state picker. */
function renderLifeL() {
  /* now: the state the bar follows now. */
  const now = ST && ST.printer.link === 'live' && !manualMode() ? ST.light.state : '';
  setHTML($('#lifeL'), lifeHTML({ prof: DRAFT.states, now, pick: true, sel, pct: -1, src: 'draft' }));
}
$('#lifeL').addEventListener('click', e => {
  /* b: the picked node. */
  const b = e.target.closest('button.node'); if (!b) return;
  sel = b.dataset.node; store.set('sel', sel);
  $$('#lifeL button.node').forEach(x => x.setAttribute('aria-pressed', String(x === b)));
  $('#lifeL')._h = ''; renderEditor();
});
on('state', () => { if (DRAFT && screen === 'lights') renderLifeL(); });

/* Returns the markup of the profile fields. */
function fields(p, label, extra = '') {
  return `<label><span class="lbl">${esc(t('effect'))}</span><select data-k="effect">${FXS.map(k => `<option value="${k}"${k === p.effect ? ' selected' : ''}>${esc(fxName(k))}</option>`).join('')}</select></label>
    <label><span class="lbl">${esc(t('color'))}</span><span class="color"><input type="color" data-k="color" value="${p.color}" aria-label="${esc(t('color_of', label))}"><span class="mono" data-hex>${p.color}</span></span></label>
    <label><span class="lbl">${esc(t('brightness'))} <output data-out="brightness">${p.brightness}%</output></span><input type="range" min="0" max="100" value="${p.brightness}" data-k="brightness"></label>
    <label><span class="lbl">${esc(t('speed'))} <output data-out="speed">${p.speed}</output></span><input type="range" min="1" max="100" value="${p.speed}" data-k="speed"></label>${extra}`;
}
/* Connects the profile fields in root to a profile object. */
function bindFields(root, p, after) {
  $$('[data-k]', root).forEach(x => x.addEventListener(x.type === 'checkbox' || x.tagName === 'SELECT' ? 'change' : 'input', () => {
    /* k: the field name; v: the new value. */
    const k = x.dataset.k; const v = x.type === 'checkbox' ? x.checked : x.type === 'range' ? +x.value : x.value;
    p[k] = v;
    if (k === 'color') $('[data-hex]', root).textContent = v;
    $$(`[data-out="${k}"]`, root).forEach(o => { o.textContent = v + (k === 'brightness' ? '%' : ''); });
    after();
  }));
}
/* Draws the editor for the selected state. */
function renderEditor() {
  /* id: the state; p: its draft profile; extra: the progress fill fields for printing. */
  const id = sel; const p = DRAFT.states[id];
  const extra = id === 'printing' ? `<div class="full inrow"><div class="grow"><b id="fillL">${esc(t('fill'))}</b><small class="hint">${esc(t('fill_hint'))}</small></div><input type="checkbox" role="switch" data-k="fill" aria-labelledby="fillL"${p.fill ? ' checked' : ''}></div>
    <label><span class="lbl">${esc(t('rest'))}</span><span class="color"><input type="color" data-k="rest" value="${p.rest}" aria-label="${esc(t('rest'))}"></span></label>` : '';
  const ed = $('#editor');
  ed.innerHTML = `<div class="edhead"><h3>${esc(t('st_' + id))}</h3><p class="hint">${esc(t('sth_' + id))}</p></div><div class="form2">${fields(p, t('st_' + id), extra)}
    <div class="full inrow" style="flex-wrap:wrap;gap:4px 12px"><button type="button" class="btn sm" data-preview>${ic('play')}${esc(t('preview'))}</button><span class="hint">${esc(t('preview_hint'))}</span></div></div>`;
  bindFields(ed, p, () => {
    $$(`#lifeL [data-sum="${id}"]`).forEach(x => { x.textContent = `${fxName(p.effect)} · ${p.brightness}%`; });
    syncSaveBar();
  });
  $('[data-preview]', ed).addEventListener('click', async e => {
    /* b: the preview button. */
    const b = e.currentTarget;
    busy(b, true, t('preview'));
    try { if (lDirty()) await saveLight(); await cmd('preview', { state: id, seconds: 15 }); } catch (err) { toast(err.message); }
    busy(b, false);
  });
}
/* Draws the manual light editor. */
function renderManual() {
  /* ed: the editor element. */
  const ed = $('#manualEd');
  ed.innerHTML = `<span class="mini" data-mini-manual aria-hidden="true" style="margin-bottom:12px"></span><div class="form2">${fields(DRAFT.manual, t('your_light'))}</div>`;
  bindFields(ed, DRAFT.manual, syncSaveBar);
}
/* Saves the draft light settings. */
async function saveLight() {
  /* patch: the light fields that Save writes. */
  const patch = {}; DKEYS.forEach(k => { patch[k] = DRAFT[k]; });
  await saveCfg({ light: patch });
}

$('#themes').addEventListener('click', async e => {
  /* b: the theme button. */
  const b = e.target.closest('[data-theme]'); if (!b) return;
  DRAFT.states = clone(THEMES[b.dataset.theme].states); syncSaveBar(); $('#lifeL')._h = ''; renderLifeL(); renderEditor();
  try { await saveLight(); toast(t('theme_on', t('th_' + b.dataset.theme))); } catch (err) { toast(err.message); }
});
$('#bri').addEventListener('input', e => { $('#briOut').textContent = e.target.value + '%'; });
$('#bri').addEventListener('change', async e => {
  try { await saveCfg({ light: { brightness: +e.target.value } }); } catch (err) { toast(err.message); }
});
$$('[data-mode]').forEach(b => b.addEventListener('click', async () => {
  try { await saveCfg({ light: { mode: b.dataset.mode } }); } catch (err) { toast(err.message); }
}));
$('#rev').addEventListener('change', e => { DRAFT.reverse = e.target.checked; syncSaveBar(); });
$('#standby').addEventListener('change', e => { DRAFT.standby_min = +e.target.value; syncSaveBar(); });
$('#hold').addEventListener('change', e => { DRAFT.finish_hold_min = +e.target.value; syncSaveBar(); });
$('#order').addEventListener('change', e => { DRAFT.color_order = e.target.value; syncSaveBar(); });
$('#cur').addEventListener('input', e => { DRAFT.current_ma = +e.target.value; $('#curOut').textContent = DRAFT.current_ma + ' mA'; syncSaveBar(); });
$$('[data-stepper=lt] [data-led]').forEach(b => b.addEventListener('click', () => { DRAFT.led_count = Math.max(1, Math.min(100, DRAFT.led_count + +b.dataset.led)); syncSaveBar(); }));
$('#lSave').addEventListener('click', async e => {
  /* b: the Save button. */
  const b = e.currentTarget;
  busy(b, true, t('saving'));
  try { await saveLight(); toast(t('saved')); } catch (err) { toast(err.message); }
  busy(b, false);
});
$('#lDiscard').addEventListener('click', () => { resetDraft(); toast(t('discarded')); });
on('lang', () => { if (DRAFT) renderLights(); });
on('state', () => { if (DRAFT) $$('[data-power]').forEach(x => { x.checked = ST.light.power; }); });
