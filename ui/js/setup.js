/* Panda Status device UI, part 7: the first-use setup flow. Steps: language, Wi-Fi, printer source, light test, done. */

/* Setup progress: step, saved flags, the printer search results, the picked printer, and the color test. */
const SU = { step: 1, wifiSaved: false, src: '', found: null, picked: null, bound: false, haSaved: false, scanning: false, testing: false, built: false };
/* Number of setup steps. */
const SU_STEPS = 5;
/* Goes to a setup step and moves the focus to its title. */
function suGo(n) {
  SU.step = Math.max(1, Math.min(SU_STEPS, n));
  suShow();
  /* h: the step title. */
  const h = $(`[data-step="${SU.step}"] h1`); if (h) h.focus();
  scrollTo(0, 0);
}
/* Shows the current step and starts its work. */
function suShow() {
  if (!CFG || !ST) return;
  $$('[data-step]').forEach(d => { d.hidden = +d.dataset.step !== SU.step; });
  $$('[data-stepno]').forEach(e => { e.textContent = t('step_of', SU.step, SU_STEPS); });
  if (!SU.built) {
    SU.built = true;
    wifiPicker('su', $('#suWifi'), () => { SU.wifiSaved = true; suNav(); });
    $('#bAddr').innerHTML = addrHTML('b'); setAddrMode('b', true);
    $('#bAuto').addEventListener('change', e => setAddrMode('b', e.target.checked));
  }
  if (SU.step === 2) suWifiNow();
  if (SU.step === 3) {
    if (!SU.src) SU.src = CFG.source;
    srcSet($('#suSrc'), SU.src); suPanes();
    fillSuHa();
  }
  if (SU.step === 4) { suOrders(); if (!SU.testing) suTest(); }
  if (SU.step === 5) suSummary();
  suNav(); caption();
}
/* Leaves setup: stops a running color test. */
function suLeave() {
  if (SU.testing || (ST && ST.light.color_test)) cmd('preview_stop').catch(() => { /* the test ends by itself after 15 s */ });
  SU.testing = false;
}
/* Updates the Back and Next buttons. */
function suNav() {
  /* nx: the Next button; ok3: step 3 is complete. */
  const nx = $('#suNext');
  $('#suBack').style.visibility = SU.step === 1 ? 'hidden' : '';
  const ok3 = SU.src === 'none' || (SU.src === 'bambu' && (SU.bound || (CFG.source === 'bambu' && bound()))) || (SU.src === 'ha' && (SU.haSaved || (CFG.source === 'ha' && CFG.ha.enabled)));
  nx.hidden = SU.step === 1 || (SU.step === 3 && !ok3);
  $('span', nx).textContent = t(SU.step === SU_STEPS ? 'finish' : SU.step === 2 && !ST.wifi.configured && !SU.wifiSaved ? 'skip' : 'next');
}
$('#suBack').addEventListener('click', () => suGo(SU.step - 1));
$('#suNext').addEventListener('click', async e => {
  /* b: the Next button. */
  const b = e.currentTarget;
  if (SU.step === 3 && SU.src === 'none' && CFG.source !== 'none') {
    try { await saveCfg({ source: 'none' }); } catch (err) { toast(err.message); return; }
  }
  if (SU.step === 4) suLeave();
  if (SU.step === SU_STEPS) {
    busy(b, true, t('saving'));
    try { await saveCfg({ device: { setup_done: true } }); busy(b, false); location.hash = '#status'; }
    catch (err) { busy(b, false); $('#finishMsg').textContent = err.message; }
    return;
  }
  suGo(SU.step + 1);
});
$$('[data-su-lang]').forEach(b => b.addEventListener('click', () => setTimeout(() => suGo(2), 250)));

/* Step 2: shows the current Wi-Fi connection above the picker. */
function suWifiNow() {
  /* W: the Wi-Fi state. */
  const W = ST.wifi;
  setHTML($('#suWifiNow'), W.connected && !WP.su?.joining ? `<div class="note ok" role="status">${ic('circle-check')}<div><p><b>${esc(t('wifi_now', W.ssid))}</b></p><p>${esc(t('wifi_now_p', W.ip))}</p></div></div>` : '');
}
on('state', () => { if (screen === 'setup' && SU.step === 2) { suWifiNow(); suNav(); } });

/* Step 3: printer-data source. */
srcPicker($('#suSrc'), 'src-setup', v => { SU.src = v; suPanes(); suNav(); });
/* Shows the pane of the picked source and starts the printer search. */
function suPanes() {
  $$('[data-src-pane]').forEach(x => { x.hidden = x.dataset.srcPane !== SU.src; });
  if (SU.src === 'bambu' && !SU.found && !SU.scanning) findPrinters();
}
/* Searches for printers with SSDP and lists them. */
async function findPrinters() {
  /* box: the list; j: the search answer. */
  const box = $('#found'); let j = null;
  SU.scanning = true;
  box.innerHTML = `<div class="row">${spinIc()}<span class="grow">${esc(t('pr_scanning'))}<small>${esc(t('pr_scanning_h'))}</small></span></div>`;
  try {
    await cmd('printer_scan');
    for (let i = 0; i < 15; i++) { await wait(1000); j = await get('/api/printers'); if (!j.busy) break; }
  } catch (e) { toast(e.message); }
  SU.scanning = false; SU.found = (j && j.printers) || [];
  box.innerHTML = (SU.found.length ? '' : `<div class="row">${ic('search')}<span class="grow">${esc(t('pr_none_found'))}<small>${esc(t('pr_none_found_h'))}</small></span></div>`)
    + SU.found.map((p, i) => `<button type="button" class="choice" data-pr="${i}" aria-pressed="false">${ic('printer')}<span class="grow"><b>${esc(p.name || p.serial)}</b><small class="mono">${esc([p.model, p.ip, p.serial].filter(Boolean).join(' · '))}</small></span></button>`).join('')
    + `<button type="button" class="choice" data-manual aria-pressed="false">${ic('pencil')}<span class="grow">${esc(t('pr_manual'))}</span></button><button type="button" class="choice" data-rescan>${ic('refresh-cw')}<span class="grow">${esc(t('scan_again'))}</span></button>`;
}
$('#found').addEventListener('click', e => {
  /* b: the clicked choice. */
  const b = e.target.closest('button'); if (!b) return;
  if (b.dataset.rescan !== undefined) { findPrinters(); return; }
  $$('#found [aria-pressed]').forEach(x => x.setAttribute('aria-pressed', String(x === b)));
  SU.picked = b.dataset.pr !== undefined ? SU.found[+b.dataset.pr] : null;
  $('#bindForm').hidden = false; $('#manual').hidden = !!SU.picked; $('#bPicked').hidden = !SU.picked;
  msg($('#bindMsg'), ''); fieldErr($('#bCode'), $('#codeErr'), '');
  if (SU.picked) {
    $('#bPicked').innerHTML = `${ic('printer')}<div class="grow"><b>${esc(SU.picked.name || SU.picked.serial)}</b><small class="mono">${esc([SU.picked.model, SU.picked.ip].filter(Boolean).join(' · '))}</small></div>`;
    $('#bCode').focus();
  } else {
    /* pr: the saved printer, used to prefill the fields. */
    const pr = CFG.printer;
    $('#bName').value = pr.name; $('#bSn').value = pr.serial; setAddrMode('b', pr.auto_address); $('#bIp').value = pr.auto_address ? '' : pr.ip;
    $('#bName').focus();
  }
  $('#bCode').placeholder = CFG.printer.access_code_set ? t('pw_keep') : t('code_ph');
});
$('#bindForm').addEventListener('submit', async e => {
  e.preventDefault();
  /* manual: the details are typed; code: the access code; p: the printer settings to save; b: the Connect button. */
  const manual = !SU.picked; const code = $('#bCode').value.trim(); const b = $('#bindGo');
  let p;
  if (manual) {
    /* sn: the serial number. */
    const sn = $('#bSn').value.trim().toUpperCase();
    if (fieldErr($('#bSn'), $('#bSnE'), /^[A-Z0-9]{6,20}$/.test(sn) ? '' : t('sn_bad'))) return;
    if (ipError('b')) return;
    p = { name: $('#bName').value.trim() || sn, serial: sn, ip: $('#bAuto').checked ? '' : $('#bIp').value.trim(), model: sn === CFG.printer.serial ? CFG.printer.model : '', auto_address: $('#bAuto').checked };
  } else p = { name: SU.picked.name || SU.picked.serial, serial: SU.picked.serial, ip: SU.picked.ip, model: SU.picked.model || '', auto_address: true };
  /* keep: the stored code stays for the same printer. */
  const keep = !code && CFG.printer.access_code_set && p.serial === CFG.printer.serial;
  if (!keep && fieldErr($('#bCode'), $('#codeErr'), code.length === 8 ? '' : t('code_len'))) return;
  fieldErr($('#bCode'), $('#codeErr'), '');
  if (code) p.access_code = code;
  busy(b, true, t('connecting'));
  try { await saveCfg({ source: 'bambu', printer: p }); }
  catch (err) { busy(b, false); msg($('#bindMsg'), err.message, 'bad'); return; }
  msg($('#bindMsg'), t('pr_connecting', p.name));
  /* r: the result of waiting: "live", "auth", or "" after the timeout. */
  let r = '';
  for (let i = 0; i < 20 && !r; i++) {
    await wait(1000);
    if (ST.printer.link === 'auth_failed') r = 'auth';
    else if (ST.printer.link === 'live' && (!ST.printer.serial || ST.printer.serial === p.serial)) r = 'live';
  }
  busy(b, false);
  if (r === 'auth') { fieldErr($('#bCode'), $('#codeErr'), t('code_refused')); msg($('#bindMsg'), ''); return; }
  SU.bound = true;
  msg($('#bindMsg'), r === 'live' ? t('pr_ok', p.name) : t('pr_wait'), r === 'live' ? 'ok' : '');
  suNav();
});
/* Fills the setup broker fields from the settings. */
function fillSuHa() {
  if ($('#suHaForm').dataset.dirty) return;
  $('#suHaHost').value = CFG.ha.host; $('#suHaPort').value = CFG.ha.port; $('#suHaUser').value = CFG.ha.user;
  $('#suHaPass').placeholder = CFG.ha.password_set ? t('pw_keep') : '';
}
$('#suHaForm').addEventListener('input', () => { $('#suHaForm').dataset.dirty = '1'; });
$('#suHaForm').addEventListener('submit', async e => {
  e.preventDefault();
  /* m: the status line; b: the Connect button; o: the broker settings. */
  const m = $('#suHaMsg'); const b = $('#suHaGo');
  const o = haFields($('#suHaHost'), $('#suHaPort'), $('#suHaUser'), $('#suHaPass'), null);
  if (!o) { msg(m, t('ha_host_need'), 'bad'); return; }
  busy(b, true, t('connecting')); msg(m, '');
  try { await saveCfg({ source: 'ha', ha: o }); } catch (err) { busy(b, false); msg(m, err.message, 'bad'); return; }
  SU.haSaved = true; suNav();
  msg(m, t('ha_connecting'));
  /* ok: the broker connection is up. */
  let ok = false;
  for (let i = 0; i < 15 && !ok; i++) { await wait(1000); ok = ST.ha.connected; }
  if (!ok) { busy(b, false); msg(m, ST.ha.error || t('ha_cant'), 'bad'); return; }
  msg(m, t('ha_wait_status')); renderAutomation();
  for (let i = 0; i < 20 && ST.printer.link !== 'live'; i++) await wait(1000);
  busy(b, false);
  msg(m, ST.printer.link === 'live' ? t('ha_got', t('ph_' + ST.printer.phase).toLowerCase()) : t('ha_nostat'), ST.printer.link === 'live' ? 'ok' : '');
});

/* Step 4: color test. Colors of the test thirds as seen on the bar. */
const SEEN = ['RGB', 'RBG', 'GRB', 'GBR', 'BRG', 'BGR'];
/* Swatch colors for red, green, and blue. */
const SW = { R: '#ff2a2a', G: '#22d34a', B: '#2f6bff' };
/* Returns the channel order to save when the bar shows the colors in order s while it uses order cur. */
const orderFor = (s, cur) => [...cur].map(c => s['RGB'.indexOf(c)]).join('');
/* Starts the color test on the bar. */
async function suTest() {
  SU.testing = true;
  try { await cmd('color_test'); } catch (e) { msg($('#orderMsg'), e.message, 'bad'); }
}
/* Draws the six answers: what the user sees, and the order that this answer saves. */
function suOrders() {
  /* cur: the order that the bar uses now. */
  const cur = CFG.light.color_order;
  $('#orders').innerHTML = SEEN.map(s => {
    /* o: the order this answer saves. */
    const o = orderFor(s, cur);
    return `<button type="button" class="order" data-order="${o}" aria-pressed="${o === cur}"><span class="tri" aria-hidden="true">${[...s].map(c => `<i style="background:${SW[c]}"></i>`).join('')}</span><small>${esc([...s].map(c => t('c_' + c)).join(', '))}</small><small class="mono">${o}</small></button>`;
  }).join('');
  $$('[data-stepper=su] [data-led-out]').forEach(x => { x.textContent = CFG.light.led_count; });
}
$('#orders').addEventListener('click', async e => {
  /* b: the picked answer; o: the order to save. */
  const b = e.target.closest('[data-order]'); if (!b) return;
  const o = b.dataset.order;
  if (o === CFG.light.color_order) { msg($('#orderMsg'), t('order_same'), 'ok'); return; }
  try { await saveCfg({ light: { color_order: o } }); suOrders(); await suTest(); msg($('#orderMsg'), t('order_saved', o), 'ok'); }
  catch (err) { msg($('#orderMsg'), err.message, 'bad'); }
});
$('#testAgain').addEventListener('click', () => { msg($('#orderMsg'), ''); suTest(); });
$$('[data-stepper=su] [data-led]').forEach(b => b.addEventListener('click', () => {
  /* n: the new LED count. */
  const n = Math.max(1, Math.min(100, CFG.light.led_count + +b.dataset.led));
  CFG.light.led_count = n; $$('[data-stepper=su] [data-led-out]').forEach(x => { x.textContent = n; });
  clearTimeout(SU.ledT);
  SU.ledT = setTimeout(async () => { try { await saveCfg({ light: { led_count: n } }); await suTest(); } catch (err) { toast(err.message); } }, 700);
}));

/* Step 5: summary. */
function suSummary() {
  /* name: the printer name. */
  const name = CFG.printer.name || t('your_printer');
  $('#sumWifi').textContent = ST.wifi.connected ? ST.wifi.ssid : CFG.wifi.ssid || t('wifi_none');
  $('#sumSrc').textContent = CFG.source === 'bambu' ? (bound() ? t('sum_bambu', name) : t('sum_nobind')) : t(CFG.source === 'ha' ? 'sum_ha' : 'sum_none');
  $('#sumOrder').textContent = CFG.light.color_order;
  $('#sumLead').textContent = CFG.source === 'none' ? t('sum_lead_none') : t('sum_lead', CFG.source === 'ha' ? t('src_ha') : name);
  hostLink();
}
on('lang', () => { srcPicker($('#suSrc'), 'src-setup', v => { SU.src = v; suPanes(); suNav(); }); if (screen === 'setup') suShow(); });
on('cfg', () => { if (screen === 'setup') { suNav(); if (SU.step === 4) suOrders(); if (SU.step === 5) suSummary(); } });
