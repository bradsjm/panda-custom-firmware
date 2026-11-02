/* Panda Status device UI, part 5: the Home Assistant page and the example automation for the HA printer source. */

/* Returns the HA input topic for printer status. */
const haTopic = () => ((ST && ST.ha.base) || 'panda_status/<id>') + '/printer/input';
/* Returns the example automation that sends printer status to the light bar. Entity names are placeholders. */
function automation() {
  return `alias: Panda Status printer feed
triggers:
  - trigger: state
    entity_id: sensor.p1s_print_status
  - trigger: time_pattern
    seconds: "/30"
actions:
  - action: mqtt.publish
    data:
      topic: ${haTopic()}
      payload: >-
        {% set s = states('sensor.p1s_print_status') %}
        {% set map = {'idle': 'idle', 'prepare': 'preparing', 'slicing': 'preparing',
           'running': 'printing', 'pause': 'paused', 'finish': 'finished', 'failed': 'failed'} %}
        {{ {"version": 1,
            "online": s not in ['unavailable', 'unknown', 'offline'],
            "phase": map.get(s, 'unknown'),
            "progress": states('sensor.p1s_print_progress') | int(none),
            "remaining_min": states('sensor.p1s_remaining_time') | int(none),
            "stage": none, "error": false, "warning": false} | to_json }}`;
}
/* Draws the automation help into every [data-automation] box and the topic into every [data-topic] element. */
function renderAutomation() {
  $$('[data-automation]').forEach(x => setHTML(x, `<details class="how"><summary>${esc(t('auto_show'))}</summary><p class="hint" style="margin-bottom:8px">${esc(t('auto_help'))}</p><pre class="code" tabindex="0" aria-label="${esc(t('auto_label'))}">${esc(automation())}</pre><div class="btns"><button class="btn sm" type="button" data-copy>${ic('copy')}${esc(t('copy'))}</button></div></details>`));
  $$('[data-topic]').forEach(x => { x.textContent = haTopic(); });
}
document.addEventListener('click', async e => {
  /* b: a Copy button. */
  const b = e.target.closest('[data-copy]'); if (!b) return;
  try { await navigator.clipboard.writeText(automation()); toast(t('copied')); }
  catch { getSelection().selectAllChildren(b.closest('details').querySelector('pre')); toast(t('copy_select')); }
});

/* Entities that HA discovery creates (API.md), with a function that returns the current value. */
const ENTS = [
  ['light', 'e_light', () => (ST.light.power ? `${t('on')} · ${CFG.light.brightness}%` : t('off'))],
  ['select', 'e_mode', () => t(CFG.light.mode === 'manual' ? 'mode_manual' : 'mode_printer')],
  ['number', 'e_speed', () => CFG.light.manual.speed],
  ['number', 'e_standby', () => (CFG.light.standby_min ? t('min', CFG.light.standby_min) : t('never'))],
  ['switch', 'e_reverse', () => t(CFG.light.reverse ? 'on' : 'off')],
  ['sensor', 'e_pstate', () => t('ph_' + ST.printer.phase)],
  ['sensor', 'e_progress', () => (ST.printer.progress === null ? '–' : ST.printer.progress + ' %')],
  ['sensor', 'e_remaining', () => (ST.printer.remaining_min === null ? '–' : fmtLeft(ST.printer.remaining_min))],
  ['sensor', 'e_stage', () => ST.printer.stage_text || '–'],
];
/* Renders the live parts of the Home Assistant page. */
function renderHA() {
  if (!ST || !CFG) return;
  /* H: the HA state; host: the broker address with port. */
  const H = ST.ha; const host = `${CFG.ha.host}:${CFG.ha.port}`;
  setHTML($('#haNote'), !CFG.ha.enabled ? `<div class="note info">${ic('info')}<div><p><b>${esc(t('ha_n_off_t'))}</b></p><p>${esc(t('ha_n_off_p'))}</p></div></div>`
    : H.connected ? note('ok', 'circle-check', t('ha_n_ok_t', host), CFG.ha.discovery ? t('ha_n_ok_p', ENTS.length) : t('ha_n_ok_nodisc'))
      : H.error ? note('bad', 'circle-alert', t('ha_n_bad_t'), `${H.error.replace(/\.$/, '')}. ${t('ha_n_bad_p')}`)
        : `<div class="note info" role="status">${spinIc()}<div><p><b>${esc(t('ha_n_conn', host))}</b></p></div></div>`);
  $('#haBase').textContent = H.base || '–';
  $('#haSrcTxt').textContent = t(CFG.source === 'ha' ? 'ha_src_used' : CFG.source === 'bambu' ? 'ha_src_bambu' : 'ha_src_none');
  $('#haInput').hidden = CFG.source !== 'ha';
  $('#haSrcRow').hidden = CFG.source === 'ha';
  $('#haAge').textContent = ST.printer.link === 'live' ? t('last_status', fmtAgo(ST.printer.age_s)) : t('lh_offline');
  renderAutomation();
  setHTML($('#haEnts'), CFG.ha.discovery ? `<ul class="ents">${ENTS.map(([k, n, v]) => `<li><span class="kind">${esc(t('k_' + k))}</span><b>${esc(t(n))}</b><span class="v">${H.connected ? esc(v()) : ''}</span><span class="hint">${esc(t(n + '_h'))}</span></li>`).join('')}</ul>`
    : `<div class="empty" style="padding:24px">${ic('eye-off')}<h2 style="font-size:18px">${esc(t('disc_off_t'))}</h2><p style="margin-bottom:0">${esc(t('disc_off_p'))}</p></div>`);
}
/* Fills the HA form from the settings unless the user is editing it. */
function fillHA() {
  if (!CFG || $('#haForm').dataset.dirty) return;
  $('#haEn').checked = CFG.ha.enabled; $('#haHost').value = CFG.ha.host; $('#haPort').value = CFG.ha.port;
  $('#haUser').value = CFG.ha.user; $('#haPass').value = ''; $('#haPass').placeholder = CFG.ha.password_set ? t('pw_keep') : '';
  $('#haDisc').checked = CFG.ha.discovery;
}
/* Checks broker fields. Returns the ha settings object, or null after showing an error. */
function haFields(host, port, user, pass, errEl, enabled = true) {
  /* h: the trimmed host; p: the port number. */
  const h = host.value.trim(); const p = +port.value;
  if (enabled && fieldErr(host, errEl, h ? '' : t('ha_host_need'))) return null;
  if (!(p >= 1 && p <= 65535 && Number.isInteger(p))) { fieldErr(port, null, 'x'); toast(t('port_bad')); return null; }
  port.removeAttribute('aria-invalid');
  /* o: the ha settings. */
  const o = { enabled, host: h, port: p, user: user.value.trim() };
  if (pass.value) o.password = pass.value;
  return o;
}
$('#haForm').addEventListener('submit', async e => {
  e.preventDefault();
  /* o: the ha settings; b: the Save button. */
  const o = haFields($('#haHost'), $('#haPort'), $('#haUser'), $('#haPass'), $('#haHostE'), $('#haEn').checked);
  if (!o) return;
  o.discovery = $('#haDisc').checked;
  const b = $('#haSave');
  busy(b, true, t('saving'));
  try { await saveCfg({ ha: o }); delete $('#haForm').dataset.dirty; fillHA(); msg($('#haMsg'), t(o.enabled ? 'ha_saved_on' : 'saved'), 'ok'); }
  catch (err) { msg($('#haMsg'), err.message, 'bad'); }
  busy(b, false);
});
['state', 'cfg', 'lang'].forEach(ev => on(ev, renderHA));
on('cfg', fillHA); on('lang', fillHA);
