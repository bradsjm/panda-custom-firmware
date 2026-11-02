/* Panda Status device UI, part 6: shared Wi-Fi and source pickers, and the Device page. */

/* ---------- Wi-Fi picker: scan list, manual name, password, and the join status (setup step 2 and Device) ---------- */
/* Picker instances by prefix: the network being joined and the done callback. */
const WP = {};
/* Builds a Wi-Fi picker with id prefix p inside root. done runs after the settings are saved. */
function wifiPicker(p, root, done) {
  WP[p] = { joining: '', done, net: null, scanning: false };
  root.innerHTML = `<div class="panel" id="${p}Nets"></div>
   <form class="panel" id="${p}Join" style="margin-top:12px" novalidate hidden>
    <label class="field" id="${p}SsidF"><span>${esc(t('wifi_name'))}</span><input type="text" id="${p}Ssid" autocomplete="off" maxlength="32" aria-describedby="${p}SsidE"><small class="msg bad" id="${p}SsidE" role="alert"></small></label>
    <label class="field" id="${p}PassF" style="border-top:1px solid var(--line)"><span>${esc(t('wifi_pass'))} <b id="${p}Name"></b></span><span class="pw"><input type="password" id="${p}Pass" autocomplete="current-password" aria-describedby="${p}PassE"><button type="button" class="iconbtn" data-eye="${p}Pass" aria-label="${esc(t('pw_show'))}" title="${esc(t('pw_show'))}" aria-pressed="false">${ic('eye')}</button></span><small class="msg bad" id="${p}PassE" role="alert"></small></label>
    <div class="btns" style="border-top:1px solid var(--line)"><button class="btn primary" type="submit" id="${p}Go">${ic('wifi')}<span>${esc(t('join'))}</span></button></div>
   </form>
   <div class="joinbox" id="${p}Box"></div>`;
  bindEyes(root);
  $(`#${p}Nets`).addEventListener('click', e => {
    /* b: the clicked choice. */
    const b = e.target.closest('button'); if (!b) return;
    if (b.dataset.rescan !== undefined) { scanNets(p); return; }
    $$(`#${p}Nets [aria-pressed]`).forEach(x => x.setAttribute('aria-pressed', String(x === b)));
    WP[p].net = b.dataset.other !== undefined ? { ssid: '', secure: true, other: true } : { ssid: b.dataset.net, secure: b.dataset.secure === '1' };
    pickNet(p);
  });
  $(`#${p}Join`).addEventListener('submit', e => { e.preventDefault(); joinNet(p); });
  scanNets(p);
}
/* Shows the join form for the picked network. */
function pickNet(p) {
  /* n: the picked network. */
  const n = WP[p].net;
  $(`#${p}Join`).hidden = false; $(`#${p}SsidF`).hidden = !n.other; $(`#${p}PassF`).hidden = !n.secure;
  $(`#${p}Name`).textContent = n.ssid; $(`#${p}Ssid`).value = ''; $(`#${p}Pass`).value = '';
  $(`#${p}Pass`).placeholder = n.other ? t('wifi_pass_open') : CFG && CFG.wifi.password_set && n.ssid === CFG.wifi.ssid ? t('pw_keep') : '';
  fieldErr($(`#${p}Pass`), $(`#${p}PassE`), ''); fieldErr($(`#${p}Ssid`), $(`#${p}SsidE`), '');
  (n.other ? $(`#${p}Ssid`) : n.secure ? $(`#${p}Pass`) : $(`#${p}Go`)).focus();
}
/* Starts a Wi-Fi scan and shows the results when it ends. */
async function scanNets(p) {
  /* box: the list element; j: the scan answer; over: true once the 15 s scan deadline passed. */
  const box = $(`#${p}Nets`); let j = null; let over = false;
  if (WP[p].scanning) return;
  WP[p].scanning = true;
  box.innerHTML = `<div class="row">${spinIc()}<span class="grow">${esc(t('wifi_scanning'))}</span></div>`;
  /* run: sends the scan command, then polls until the scan ends or the deadline passes. */
  const run = async () => {
    await cmd('wifi_scan');
    while (!over) { await wait(1200); const r = await get('/api/wifi/scan'); if (over) return; j = r; if (!r.busy) return; }
  };
  /* job: the running scan; its late errors are ignored once the deadline has passed. */
  const job = run(); job.catch(() => { /* reported by the race below, or too late to matter */ });
  try { await Promise.race([job, wait(15000)]); } catch (e) { toast(e.message); }
  over = true;
  WP[p].scanning = false;
  /* seen: SSIDs already listed; nets: unique named networks, strongest first. */
  const seen = new Set();
  const nets = ((j && j.networks) || []).filter(n => n.ssid && !seen.has(n.ssid) && seen.add(n.ssid)).sort((a, b) => b.rssi - a.rssi);
  box.innerHTML = (nets.length ? '' : `<div class="row">${ic('wifi-off')}<span class="grow">${esc(t('wifi_none_found'))}</span></div>`)
    + nets.map(n => `<button type="button" class="choice" data-net="${esc(n.ssid)}" data-secure="${n.secure ? 1 : 0}" aria-pressed="false">${ic('wifi')}<span class="grow"><b>${esc(n.ssid)}</b></span>${n.secure ? `<span aria-label="${esc(t('secure'))}" role="img">${ic('lock')}</span>` : ''}${sigBars(n.rssi)}</button>`).join('')
    + `<button type="button" class="choice" data-other aria-pressed="false">${ic('pencil')}<span class="grow">${esc(t('wifi_other'))}</span></button><button type="button" class="choice" data-rescan>${ic('refresh-cw')}<span class="grow">${esc(t('scan_again'))}</span></button>`;
}
/* Checks the join form and saves the Wi-Fi settings. */
async function joinNet(p) {
  /* n: the picked network; ssid and pass: the entered values; keep: the stored password stays. */
  const n = WP[p].net; const ssid = n.other ? $(`#${p}Ssid`).value.trim() : n.ssid; const pass = $(`#${p}Pass`).value;
  const keep = !pass && CFG && CFG.wifi.password_set && ssid === CFG.wifi.ssid;
  if (fieldErr($(`#${p}Ssid`), $(`#${p}SsidE`), ssid ? '' : t('wifi_name_need'))) return;
  if (n.secure && !n.other && !pass && !keep && fieldErr($(`#${p}Pass`), $(`#${p}PassE`), t('wifi_pass_need'))) return;
  if (pass && (pass.length < 8 || pass.length > 63) && fieldErr($(`#${p}Pass`), $(`#${p}PassE`), t('wifi_pass_len'))) return;
  fieldErr($(`#${p}Pass`), $(`#${p}PassE`), '');
  /* b: the Join button; w: the wifi settings to save; old: start time of the link before the save. */
  const b = $(`#${p}Go`); const w = { ssid };
  const old = ST && ST.wifi.connected ? ST.wifi.since_s : null;
  if (pass) w.password = pass;
  busy(b, true, t('saving'));
  /* The 20 s join deadline starts now, and the join box shows at once. An error from before the save must not count. */
  Object.assign(WP[p], { at: Date.now(), old, joining: ssid, lost: false, cleared: false, err0: ST && !ST.wifi.connected ? ST.wifi.error : '' });
  $(`#${p}Join`).hidden = true; renderJoin();
  try {
    /* r: the save answer; changed: true when the device took new Wi-Fi settings and rejoins by itself. */
    const r = await post('/api/settings', { wifi: w });
    const changed = (r.changed || []).includes('wifi');
    loadCfg().catch(() => { /* the next state update or reconnect reloads it */ });
    /* An unchanged save does not rejoin, so a link that exists counts as the join. Without a link, ask for one attempt. */
    WP[p].old = changed ? old : null;
    if (!changed && !(ST && ST.wifi.connected)) cmd('wifi_retry').catch(() => { /* the deadline shows the result */ });
    if (WP[p].done) WP[p].done();
  } catch (e) { WP[p].lost = true; renderJoin(); toast(e.message); } /* The save may or may not have arrived. */
  busy(b, false);
}
/* Shows the join progress of every picker: joining, joined with the new address, or the error. */
function renderJoin() {
  Object.keys(WP).forEach(p => {
    /* box: the status element; s: the joining SSID; W: the Wi-Fi state; host: the mDNS link. */
    const box = $(`#${p}Box`); const s = WP[p].joining; if (!box || !s || !ST) return;
    /* fresh: a link other than the one before the save; age: milliseconds since the save. */
    const fresh = ST.wifi.since_s != null && ST.wifi.since_s !== WP[p].old;
    const age = Date.now() - WP[p].at;
    const W = ST.wifi; const host = `http://${esc(CFG.device.hostname)}.local/`;
    /* ap: the numeric hotspot address; the join hint tells the user to stay on the hotspot and use it. */
    const ap = W.ap_ip ? `http://${esc(W.ap_ip)}/` : host;
    if (!W.error) WP[p].cleared = true; /* The old error is gone, so any error now belongs to this join. */
    /* again: the button that reopens the network list. */
    const again = `<div class="btns"><button class="btn sm" type="button" data-rejoin="${p}">${esc(t('wifi_again'))}</button></div>`;
    setHTML(box, W.connected && W.ssid === s && W.ip && fresh
      ? `<div class="note ok" role="status">${ic('circle-check')}<div><p><b>${esc(t('join_ok', s))}</b></p><p>${esc(t('join_ok_p'))} <a class="mono" href="http://${esc(W.ip)}/">http://${esc(W.ip)}/</a> · <a class="mono" href="${host}">${host}</a></p></div></div>`
      : W.error && age >= 2000 && (WP[p].cleared || W.error !== WP[p].err0) ? `<div class="note bad" role="alert">${ic('circle-alert')}<div><p><b>${esc(t('join_bad', s))}</b></p><p>${esc(W.error)}</p>${again}</div></div>`
      : WP[p].lost ? `<div class="note bad" role="alert">${ic('circle-alert')}<div><p><b>${esc(t('join_lost', s))}</b></p><p>${esc(t('join_lost_p'))}</p>${again}</div></div>`
      : age >= 20000 ? `<div class="note bad" role="alert">${ic('circle-alert')}<div><p><b>${esc(t('join_slow', s))}</b></p><p>${esc(t('join_slow_p'))}</p>${again}</div></div>`
        : `<div class="note info" role="status">${spinIc()}<div><p><b>${esc(t('joining', s))}</b></p><p>${esc(t('joining_p'))} <a class="mono" href="${ap}">${ap}</a></p></div></div>`);
  });
}
document.addEventListener('click', e => {
  /* b: a "Pick again" button in a join error. */
  const b = e.target.closest('[data-rejoin]'); if (!b) return;
  WP[b.dataset.rejoin].joining = ''; $(`#${b.dataset.rejoin}Box`).innerHTML = ''; pickNet(b.dataset.rejoin);
});
on('state', renderJoin);
/* The 20 s join deadline must show even when no state arrives, for example after the link drops. */
setInterval(renderJoin, 1000);

/* ---------- Source picker (setup step 3 and Device > Printer data) ---------- */
/* Builds radio choices for the printer-data source. onPick runs with the picked value. */
function srcPicker(box, name, onPick) {
  box.innerHTML = `<fieldset class="srcs"><legend class="vh">${esc(t('src_legend'))}</legend>${['bambu', 'ha', 'none'].map(k =>
    `<label class="choice"><input type="radio" name="${name}" value="${k}">${ic({ bambu: 'printer', ha: 'house', none: 'lightbulb' }[k])}<span class="grow"><b>${esc(t('src_' + k))}${k === 'bambu' ? ` <span class="rec">${esc(t('recommended'))}</span>` : ''}</b><small>${esc(t('src_' + k + '_n'))}</small></span></label>`).join('')}</fieldset>`;
  $$('input', box).forEach(x => x.addEventListener('change', () => onPick(x.value)));
}
/* Selects a value in a source picker. */
const srcSet = (box, v) => $$('input', box).forEach(x => { x.checked = x.value === v; });

/* ---------- Device page ---------- */
/* Renders the Wi-Fi status row. */
function renderWifi() {
  if (!ST || !CFG) return;
  /* W: the Wi-Fi state; tone: the dot class. */
  const W = ST.wifi;
  $('#wfName').textContent = W.connected ? W.ssid : W.configured ? (CFG.wifi.ssid || t('wifi_saved')) : t('wifi_none');
  $('#wfMeta').textContent = W.connected ? `${W.ip} · ${t('sig_' + bars(W.rssi))} (${W.rssi} dBm)`
    : W.error ? W.error : W.configured ? t('wifi_trying') : t('wifi_none_p');
  $('#wfDot').className = 'dot ' + (W.connected ? 'ok' : W.error ? 'bad' : 'warn');
  $('#wfIc use').setAttribute('href', W.connected ? '#i-wifi' : '#i-wifi-off');
  $('#logMeta').textContent = [t('uptime', fmtUp(ST.uptime_s)), INFO && 'MAC ' + INFO.mac, W.ap_on && t('ap_on_meta', W.ap_ssid, W.ap_ip)].filter(Boolean).join(' · ');
}
$('#wfChange').addEventListener('click', e => {
  /* box: the picker container; open: true when it opens now. */
  const box = $('#wfPick'); const open = box.hidden;
  box.hidden = !open; e.currentTarget.setAttribute('aria-expanded', String(open));
  if (open) wifiPicker('dv', box, null);
});

/* Renders the Printer group for the current source. */
function renderDevPrinter() {
  if (!CFG) return;
  /* k: the source; pr: the printer settings; box: the panel. */
  const k = CFG.source; const pr = CFG.printer; const box = $('#devPrinter');
  if (k === 'bambu' && bound()) {
    box.innerHTML = `<div class="row">${ic('printer')}<div class="grow"><b>${esc(pr.name || t('your_printer'))}</b><small class="mono">${esc([pr.model, pr.serial].filter(Boolean).join(' · '))}</small></div></div>${addrHTML('dev')}
     <label class="field" style="border-top:1px solid var(--line)"><span>${esc(t('code'))}</span><span class="pw"><input type="text" id="devCode" class="mono" maxlength="8" autocomplete="off" placeholder="${esc(pr.access_code_set ? t('pw_keep') : t('code_ph'))}" aria-describedby="devCodeE"><button class="btn" type="button" id="devCodeSave">${esc(t('save'))}</button></span><small class="msg bad" id="devCodeE" role="alert"></small></label>
     <div class="btns" style="border-top:1px solid var(--line)"><a class="btn sm" href="#setup" data-setup-step="3">${ic('search')}${esc(t('pr_change'))}</a></div>`;
    bindDevAddr();
    $('#devCodeSave').addEventListener('click', async () => {
      /* v: the new access code. */
      const v = $('#devCode').value.trim();
      if (fieldErr($('#devCode'), $('#devCodeE'), v.length === 8 ? '' : t('code_len'))) return;
      try { await saveCfg({ printer: { access_code: v } }); toast(t('code_saved')); } catch (e) { toast(e.message); }
    });
  } else if (k === 'ha') {
    box.innerHTML = `<div class="row">${ic('house')}<div class="grow"><b>${esc(t('pm_ha'))}</b><small class="mono" data-topic></small></div></div><div class="btns" style="border-top:1px solid var(--line)"><a class="btn sm" href="#ha">${esc(t('nav_ha'))}</a><a class="btn sm" href="#setup" data-setup-step="3">${esc(t('change'))}</a></div>`;
    $$('[data-topic]', box).forEach(x => { x.textContent = haTopic(); });
  } else {
    box.innerHTML = `<div class="row">${ic('lightbulb')}<div class="grow"><b>${esc(t('no_printer'))}</b><small>${esc(t(k === 'none' ? 'pm_manual' : 'pm_setup'))}</small></div></div><div class="btns" style="border-top:1px solid var(--line)"><a class="btn sm primary" href="#setup" data-setup-step="3">${ic('search')}${esc(t('h_connect'))}</a>${k === 'none' ? `<a class="btn sm" href="#lights">${esc(t('h_change_light'))}</a>` : ''}</div>`;
  }
  srcSet($('#devSrc'), k); $('#devSrcSave').parentElement.hidden = true;
  renderSrcDetail();
}
/* Returns the markup of the printer-address switch and IP field. */
function addrHTML(p) {
  return `<div class="row" style="border-top:1px solid var(--line)"><div class="grow"><b id="${p}AutoL">${esc(t('auto_addr'))}</b><small id="${p}AutoH">${esc(t('auto_addr_h'))}</small></div><input type="checkbox" role="switch" id="${p}Auto" aria-labelledby="${p}AutoL" aria-describedby="${p}AutoH"></div>
   <label class="field" style="border-top:1px solid var(--line)"><span>${esc(t('pr_ip'))}</span><span class="pw"><input type="text" id="${p}Ip" class="mono" inputmode="decimal" autocomplete="off" aria-describedby="${p}IpH ${p}IpE">${p === 'dev' ? `<button class="btn" type="button" id="${p}IpSave">${esc(t('save'))}</button>` : ''}</span>
   <small class="hint" id="${p}IpH" style="margin-top:6px"></small><small class="msg bad" id="${p}IpE" role="alert"></small></label>`;
}
/* Switches the address field between automatic (read-only) and fixed (editable). */
function setAddrMode(p, auto) {
  /* ip: the address input; s: the Save button, if any. */
  const ip = $(`#${p}Ip`); $(`#${p}Auto`).checked = auto; ip.readOnly = auto; fieldErr(ip, $(`#${p}IpE`), '');
  ip.placeholder = auto ? (p === 'b' ? t('ip_auto_ph') : '') : '192.168.1.42';
  $(`#${p}IpH`).textContent = t(auto ? (p === 'b' ? 'ip_auto_b' : 'ip_auto') : 'ip_fixed');
  const s = $(`#${p}IpSave`); if (s) s.hidden = auto;
}
/* Checks the address field. Returns true when it shows an error. */
function ipError(p) {
  /* ip: the input; v: its value. */
  const ip = $(`#${p}Ip`); const v = ip.value.trim();
  if (ip.readOnly || IPV4.test(v)) return fieldErr(ip, $(`#${p}IpE`), '');
  return fieldErr(ip, $(`#${p}IpE`), t(v ? 'ip_bad' : 'ip_need'));
}
/* Connects the Device page address controls. */
function bindDevAddr() {
  setAddrMode('dev', CFG.printer.auto_address); $('#devIp').value = (ST && ST.printer.ip) || CFG.printer.ip;
  $('#devAuto').addEventListener('change', async e => {
    /* auto: the new switch value. */
    const auto = e.target.checked;
    setAddrMode('dev', auto);
    try { await saveCfg({ printer: { auto_address: auto } }); toast(auto ? t('auto_on') : t('auto_off', CFG.printer.ip)); } catch (err) { toast(err.message); }
  });
  $('#devIpSave').addEventListener('click', async () => {
    if (ipError('dev')) return;
    /* v: the fixed address. */
    const v = $('#devIp').value.trim();
    try { await saveCfg({ printer: { ip: v } }); toast(t('ip_saved', v)); } catch (err) { toast(err.message); }
  });
}
on('state', () => { const ip = $('#devIp'); if (ip && ip.readOnly) ip.value = ST.printer.ip || CFG.printer.ip; });
/* Renders the Printer data details (Advanced). */
function renderSrcDetail() {
  if (!CFG || !ST) return;
  /* k: the source; P: the printer state; dd: the detail element. */
  const k = CFG.source; const P = ST.printer; const dd = $('#devSrcDetail');
  setHTML(dd, k === 'bambu' ? `<div class="row" style="border-top:1px solid var(--line)"><div class="grow"><b>${esc(t('connection'))}</b><small class="mono">${esc(t('conn_bambu', P.ip || CFG.printer.ip || '–'))}</small></div><span class="val">${esc(t('l_' + P.link))} · ${esc(fmtAgo(P.age_s))}</span></div>`
    : k === 'ha' ? `<div class="row" style="border-top:1px solid var(--line)"><div class="grow"><b>${esc(t('topic'))}</b><small class="mono">${esc(haTopic())}</small></div><span class="val">${esc(P.link === 'live' ? t('last_status', fmtAgo(P.age_s)) : t('lh_offline'))}</span></div><p class="hint" style="padding:0 16px 12px">${esc(t('ha_rule'))}</p>`
      : `<p class="hint" style="padding:12px 16px;border-top:1px solid var(--line)">${esc(t('src_none_detail'))}</p>`);
}
srcPicker($('#devSrc'), 'src-dev', v => { $('#devSrcSave').parentElement.hidden = v === CFG.source; });
$('#devSrcSave').addEventListener('click', async () => {
  /* v: the picked source. */
  const v = $('#devSrc input:checked').value;
  try { await saveCfg({ source: v }); toast(t('src_saved', t('src_' + v))); } catch (e) { toast(e.message); }
});

/* Fills the hotspot and hostname forms unless the user is editing them. */
function fillDevForms() {
  if (!CFG) return;
  if (!$('#apForm').dataset.dirty) {
    $('#apMode').value = CFG.wifi.ap_mode; $('#apSsid').value = CFG.wifi.ap_ssid; $('#apIp').value = CFG.wifi.ap_ip;
    $('#apPass').value = ''; $('#apPass').placeholder = CFG.wifi.ap_password_set ? t('pw_keep') : '';
  }
  if (!$('#hostForm').dataset.dirty) $('#hostIn').value = CFG.device.hostname;
  hostLink();
}
/* Updates the hostname links. */
function hostLink() {
  /* h: the hostname in the field or the saved one. */
  const h = ($('#hostIn').value.trim() || (CFG && CFG.device.hostname) || 'pandastatus').toLowerCase();
  $('#hostUrl').textContent = `http://${h}.local/`; $('#hostUrl').href = `http://${h}.local/`;
  $$('[data-host-link]').forEach(a => { a.textContent = `http://${CFG.device.hostname}.local/`; a.href = a.textContent; });
}
$('#hostIn').addEventListener('input', hostLink);
$('#hostForm').addEventListener('submit', async e => {
  e.preventDefault();
  /* h: the new hostname. */
  const h = $('#hostIn').value.trim().toLowerCase();
  if (fieldErr($('#hostIn'), $('#hostE'), /^[a-z0-9]([a-z0-9-]{0,29}[a-z0-9])?$/.test(h) ? '' : t('host_bad'))) return;
  try { await saveCfg({ device: { hostname: h } }); delete $('#hostForm').dataset.dirty; fillDevForms(); toast(t('host_saved', h)); } catch (err) { toast(err.message); }
});
$('#apForm').addEventListener('submit', async e => {
  e.preventDefault();
  /* w: the hotspot settings; pw: the new password, or empty to keep. */
  const w = { ap_mode: $('#apMode').value, ap_ssid: $('#apSsid').value.trim(), ap_ip: $('#apIp').value.trim() }; const pw = $('#apPass').value;
  if (!w.ap_ssid) { fieldErr($('#apSsid'), null, 'x'); toast(t('ap_name_need')); return; }
  $('#apSsid').removeAttribute('aria-invalid');
  if (fieldErr($('#apPass'), $('#apPassE'), pw && (pw.length < 8 || pw.length > 63) ? t('wifi_pass_len') : '')) return;
  if (fieldErr($('#apIp'), $('#apIpE'), IPV4.test(w.ap_ip) ? '' : t('ip_bad'))) return;
  if (pw) w.ap_password = pw;
  try { await saveCfg({ wifi: w }); delete $('#apForm').dataset.dirty; fillDevForms(); toast(t('saved')); } catch (err) { toast(err.message); }
});

/* Renders the firmware rows from /api/info. */
function renderInfo() {
  if (!INFO) return;
  /* s: the inactive app slot, or null. */
  const s = INFO.inactive;
  $('#fwVer').textContent = t('fw_version', INFO.version);
  $('#fwMeta').textContent = t('fw_running', INFO.project, INFO.running);
  $('#fwDet').textContent = `${INFO.product} · build ${INFO.build} · ESP-IDF ${INFO.idf} · ${INFO.chip} · MAC ${INFO.mac}`;
  $('#slotMeta').textContent = s ? `${s.label}: ${s.project} ${s.version}${s.is_stock ? ' · ' + t('slot_stock') : ''}${s.valid ? '' : ' · ' + t('slot_invalid')}` : t('slot_empty');
  $('#stockBtn').hidden = !(s && s.is_stock && s.valid);
  renderWifi();
}
$('#stockBtn').addEventListener('click', async () => {
  /* s: the inactive slot. */
  const s = INFO.inactive;
  if (!await ask(t('stock_t'), [t('stock_p', s.version), t('stock_p2')], t('stock_yes'), true)) return;
  try { await cmd('boot_inactive'); msg($('#fwMsg'), t('stock_done', s.version), 'ok'); } catch (e) { msg($('#fwMsg'), e.message, 'bad'); }
});

/* Largest app image that fits one app slot (0x1F0000 bytes). */
const SLOT_MAX = 0x1F0000;
$('#fwFile').addEventListener('change', e => { $('#fwGo').disabled = !e.target.files.length; msg($('#fwMsg'), e.target.files[0] ? e.target.files[0].name : ''); });
$('#fwGo').addEventListener('click', async () => {
  /* f: the chosen file; head: its first byte. */
  const f = $('#fwFile').files[0]; if (!f) return;
  const head = new Uint8Array(await f.slice(0, 1).arrayBuffer())[0];
  if (head !== 0xE9) { msg($('#fwMsg'), t('fw_not_app'), 'bad'); return; }
  if (f.size > SLOT_MAX) { msg($('#fwMsg'), t('fw_too_big'), 'bad'); return; }
  if (!await ask(t('fw_ask_t'), [t('fw_ask_p', f.name)], t('fw_install'))) return;
  upload(f);
});
/* Uploads a firmware image to /ota with upload progress, then waits for the restart and checks the running build. */
function upload(f) {
  /* m: the meter; bar: its fill; before: the identity before the update; x: the request. */
  const m = $('#fwMeter'); const bar = m.firstElementChild; const before = INFO ? { v: INFO.version, b: INFO.build } : null;
  const x = new XMLHttpRequest();
  m.hidden = false; bar.style.width = '0'; $('#fwGo').disabled = true; $('#fwFile').disabled = true;
  /* end: restores the controls after a failure. */
  const end = text => { msg($('#fwMsg'), text, 'bad'); $('#fwGo').disabled = false; $('#fwFile').disabled = false; };
  x.open('POST', '/ota');
  x.setRequestHeader('OTA-Type', 'ota_fw');
  x.setRequestHeader('Content-Type', 'application/octet-stream');
  x.upload.onprogress = e => { if (e.lengthComputable) { const p = Math.round(e.loaded / e.total * 100); bar.style.width = p + '%'; msg($('#fwMsg'), t('fw_up', p)); } };
  x.onerror = () => end(t('fw_lost'));
  x.onload = async () => {
    /* j: the JSON answer. */
    let j = null; try { j = JSON.parse(x.responseText); } catch { /* not JSON */ }
    if (x.status !== 200 || !j || !j.ok) { end((j && j.error) || t('err_http', x.status)); return; }
    bar.style.width = '100%'; msg($('#fwMsg'), t('fw_restart'));
    await wait((j.restart_ms || 1500) + 3000);
    for (let i = 0; i < 45; i++) {
      try { await loadInfo(); break; } catch { await wait(2000); }
    }
    $('#fwFile').disabled = false; $('#fwFile').value = '';
    if (!INFO || !before) msg($('#fwMsg'), t('fw_noanswer'), 'bad');
    else if (INFO.version !== before.v || INFO.build !== before.b) msg($('#fwMsg'), t('fw_ok', INFO.version, INFO.build), 'ok');
    else msg($('#fwMsg'), t('fw_same', INFO.version), 'bad');
    m.hidden = true;
  };
  x.send(f);
}

/* ---------- Settings file: export and import ---------- */
$('#exp').addEventListener('click', async () => {
  try {
    /* doc: the settings document; a: the download link. */
    const doc = await get('/api/settings' + ($('#expCred').checked ? '?credentials=1' : ''));
    const a = document.createElement('a');
    a.href = URL.createObjectURL(new Blob([JSON.stringify(doc, null, 2)], { type: 'application/json' }));
    a.download = `panda-status-${CFG.device.hostname}.json`; document.body.append(a); a.click(); a.remove();
    setTimeout(() => URL.revokeObjectURL(a.href), 1000);
  } catch (e) { toast(e.message); }
});
/* Accepted settings fields. A string is a type, an array of strings is a choice list, an array of two numbers is a range. */
const SCHEMA = {
  device: { hostname: 'host', lang: ['en', 'zh'], setup_done: 'b' },
  wifi: { ssid: 's', password: 's', ap_mode: ['auto', 'always', 'off'], ap_ssid: 's', ap_password: 's', ap_ip: 'ip', password_set: 'x', ap_password_set: 'x' },
  source: ['bambu', 'ha', 'none'],
  printer: { name: 's', serial: 's', ip: 'ip0', access_code: 's', model: 's', auto_address: 'b', access_code_set: 'x' },
  ha: { enabled: 'b', host: 's', port: [1, 65535], user: 's', password: 's', discovery: 'b', password_set: 'x' },
  light: { power: 'b', mode: ['printer', 'manual'], brightness: [0, 100], reverse: 'b', standby_min: 'standby', finish_hold_min: [0, 240], led_count: [1, 100], color_order: ORDERS, current_ma: [100, 1200], manual: 'prof', states: 'states' },
};
/* Profile fields. */
const PROF = { effect: FXS, color: 'col', brightness: [0, 100], speed: [1, 100], fill: 'b', rest: 'col' };
/* Checks one value against a spec. Returns the cleaned value, or undefined to drop it. Throws with the field path. */
function checkVal(path, spec, v) {
  /* bad: throws the error for this field. */
  const bad = () => { throw new Error(t('imp_field', path)); };
  if (spec === 'x') return undefined;
  if (Array.isArray(spec)) {
    if (typeof spec[0] === 'number') { if (!Number.isInteger(v) || v < spec[0] || v > spec[1]) bad(); return v; }
    if (!spec.includes(v)) bad(); return v;
  }
  if (spec === 'b') { if (typeof v !== 'boolean') bad(); return v; }
  if (spec === 's') { if (typeof v !== 'string' || v.length > 64) bad(); return v; }
  if (spec === 'host') { if (typeof v !== 'string' || !/^[a-z0-9]([a-z0-9-]{0,29}[a-z0-9])?$/i.test(v)) bad(); return v; }
  if (spec === 'ip' || spec === 'ip0') { if (typeof v !== 'string' || !(IPV4.test(v) || (spec === 'ip0' && v === ''))) bad(); return v; }
  if (spec === 'col') { if (typeof v !== 'string' || !/^#[0-9a-f]{6}$/i.test(v)) bad(); return v.toLowerCase(); }
  if (spec === 'standby') { if (!Number.isInteger(v) || !(v === 0 || (v >= 5 && v <= 240))) bad(); return v; }
  if (spec === 'prof') return checkObj(path, PROF, v);
  if (spec === 'states') {
    if (!v || typeof v !== 'object' || Array.isArray(v)) bad();
    /* o: the cleaned states. */
    const o = {};
    Object.keys(v).forEach(k => { if (!STATES.includes(k)) throw new Error(t('imp_field', path + '.' + k)); o[k] = checkObj(path + '.' + k, PROF, v[k]); });
    return o;
  }
  return checkObj(path, spec, v);
}
/* Checks an object against a spec of fields. Unknown fields are errors. */
function checkObj(path, spec, v) {
  if (!v || typeof v !== 'object' || Array.isArray(v)) throw new Error(t('imp_field', path));
  /* o: the cleaned object. */
  const o = {};
  Object.keys(v).forEach(k => {
    if (!(k in spec)) throw new Error(t('imp_field', path ? path + '.' + k : k));
    /* c: the cleaned field value. */
    const c = checkVal(path ? path + '.' + k : k, spec[k], v[k]);
    if (c !== undefined) o[k] = c;
  });
  return o;
}
$('#imp').addEventListener('change', async e => {
  /* f: the chosen file; doc: the parsed and checked document; changed: the groups that differ. */
  const f = e.target.files[0]; e.target.value = ''; if (!f) return;
  let doc;
  try {
    if (f.size > 16384) throw new Error(t('imp_big'));
    const raw = JSON.parse(await f.text());
    if (!raw || typeof raw !== 'object' || Array.isArray(raw) || raw.version !== 1) throw new Error(t('imp_version'));
    const { version, ...rest } = raw;
    doc = checkObj('', SCHEMA, rest);
  } catch (err) { msg($('#impMsg'), err instanceof SyntaxError ? t('imp_json') : err.message, 'bad'); return; }
  const changed = Object.keys(doc).filter(g => JSON.stringify(doc[g]) !== JSON.stringify(g === 'source' ? CFG.source : Object.fromEntries(Object.keys(doc[g]).map(k => [k, CFG[g][k]]))));
  if (!changed.length) { msg($('#impMsg'), t('imp_same'), 'ok'); return; }
  /* ul: the list of changed groups for the dialog. */
  const ul = document.createElement('ul'); ul.className = 'chk';
  changed.forEach(g => { const li = document.createElement('li'); li.textContent = t('grp_' + g); ul.append(li); });
  if (!await ask(t('imp_t'), [t('imp_p', f.name), ul, t('imp_p2')], t('imp_yes'))) return;
  try { const r = await saveCfg({ version: 1, ...doc }); msg($('#impMsg'), t('imp_ok', (r.changed || changed).map(g => t('grp_' + g)).join(', ')), 'ok'); }
  catch (err) { msg($('#impMsg'), err.message, 'bad'); }
});

/* ---------- Log (Advanced) ---------- */
/* Renders the event log, keeping the scroll at the end when it was there. */
function renderLog() {
  /* el: the log element; atEnd: true when scrolled to the end. */
  const el = $('#log'); const atEnd = el.scrollTop + el.clientHeight >= el.scrollHeight - 8;
  el.innerHTML = LOG.ev.length ? LOG.ev.map(ev => `<span class="${ev.level === 'warn' ? 'w' : ev.level === 'error' ? 'e' : ''}"><span class="t">${fmtClock(ev.t)}</span> ${esc(ev.msg)}</span>`).join('\n') : esc(t('log_empty'));
  if (atEnd) el.scrollTop = el.scrollHeight;
}
on('log', renderLog);
$('#logClr').addEventListener('click', async () => {
  try { await cmd('log_clear'); LOG.ev = []; renderLog(); } catch (e) { toast(e.message); }
});

/* ---------- Restart and resets ---------- */
$$('[data-confirm]').forEach(b => b.addEventListener('click', async () => {
  /* c: the command; m: the result line. */
  const c = b.dataset.confirm; const m = $('#resetMsg');
  if (!await ask(t('cf_' + c + '_t'), [t('cf_' + c + '_p')], t('cf_' + c + '_yes'), c !== 'restart')) return;
  try {
    await cmd(c);
    m.textContent = t('cf_' + c + '_done', CFG.wifi.ap_ssid);
    if (c === 'lighting_reset') { await loadCfg(); toast(t('cf_lighting_reset_done')); }
  } catch (e) { m.textContent = e.message; }
}));

/* Marks forms as edited, so settings reloads do not replace typed values. */
$$('form[data-form]').forEach(f => ['input', 'change'].forEach(ev => f.addEventListener(ev, () => { f.dataset.dirty = '1'; })));
on('lang', () => srcPicker($('#devSrc'), 'src-dev', v => { $('#devSrcSave').parentElement.hidden = v === CFG.source; }));
['state', 'cfg', 'lang', 'info'].forEach(ev => on(ev, renderWifi));
on('cfg', renderDevPrinter); on('lang', renderDevPrinter); on('state', renderSrcDetail);
on('cfg', fillDevForms); on('lang', fillDevForms); on('info', renderInfo); on('lang', renderInfo); on('lang', renderLog);
