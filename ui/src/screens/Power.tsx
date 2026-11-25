// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Power page of a power product: protection notes, then the instrument block (the port faceplate of the unit docked on the hero
 * with the live power, the load bar, the meter facts, the 60 s power graph, and a running countdown), then Auto power-off (the Touch
 * switch and read-only Touch limits, then the countdown that the Touch or this page starts), Output behavior, Protection, and the
 * Touch link. The faceplate shows only the reported state: a tile never changes from an HTTP answer alone. */
import type { JSX } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import { t, type Key } from '../i18n';
import { saveCfg } from '../api/http';
import { cable, circleAlert, loaderCircle, power as powerIc, rotateCcw, save, thermometer, timer, triangleAlert, x as xIc } from '../icons';
import { alertName, cdHint, cdLeft, fmtDur, fmtVal, loadLevel, num, rangeErr, useCommands, wattsText, type Line } from '../lib/power';
import { fmtAgo } from '../lib/format';
import { hasTouch, powerCfg, powerState, reach, screen } from '../store';
import { ask } from '../parts/Confirm';
import { Icon } from '../parts/Icon';
import { MeterGraph } from '../parts/MeterGraph';
import { Checks, Note } from '../parts/Note';
import { Msg, NumField, Protection } from '../parts/Protection';
import { TouchLink } from '../parts/TouchLink';
import { toast } from '../parts/Toast';

/* The name key of each protection check that a trip reports (products/pwr/API.md, "Trip and profile"). */
const TRIP: Record<string, Key> = { P1: 'trip_p1', P1b: 'trip_p1b', P2: 'trip_p2', P4: 'trip_p4', P7: 'trip_p7', P8: 'trip_p8' };
/* The documented causes of each trip check, for the What to check list. P4, P7, and P8 have no cause to check. */
const TRIP_CHK: Record<string, Key[]> = { P1: ['chk_trip_p1'], P1b: ['chk_trip_p1b', 'chk_trip_heater'], P2: ['chk_trip_p2'] };
/* Largest countdown duration in seconds: the full u32 that the stock firmware stores. */
const DUR_MAX = 4294967295;

/* The Power page. */
export function Power(): JSX.Element | null {
  /* ps, pc: the power state and settings; p: the power snapshot; C: the command runner. */
  const ps = powerState.value, pc = powerCfg.value;
  const p = ps?.power;
  const C = useCommands(JSON.stringify(p ?? null));
  /* dur: the typed countdown duration; durErr: its error; at: the time of the last state, for the local countdown display. */
  const [dur, setDur] = useState('');
  const [durErr, setDurErr] = useState('');
  const [at, setAt] = useState(0);
  /* now: the time of the last local display tick. */
  const [now, setNow] = useState(0);
  /* sl: a save result line. */
  const [sl, setSl] = useState<Record<string, Line>>({});
  /* durSaved: the saved duration that the field last showed, so a saved change elsewhere replaces an unedited field. */
  const durSaved = useRef('');
  useEffect(() => {
    if (!pc) return;
    /* v: the new saved duration as text. */
    const v = String(pc.pwr.countdown_s);
    if (!dur || dur === durSaved.current) setDur(v);
    durSaved.current = v;
  }, [pc?.pwr.countdown_s]);
  useEffect(() => {
    setAt(Date.now());
  }, [p?.countdown_left_s, p?.countdown_ctl]);
  /* The local display counts down between two states only while the countdown ticks. It never decides that it ended. */
  useEffect(() => {
    if (!p?.countdown_ticking) return;
    /* id: the display timer. */
    const id = setInterval(() => setNow(Date.now()), 1000);
    return () => clearInterval(id);
  }, [p?.countdown_ticking]);
  if (!p || !pc) return null;
  /* M: the meter; P: the protection state; left: the shown stored seconds, interpolated only while ticking. */
  const M = p.meter, P = p.protect;
  const left = cdLeft(p.countdown_left_s, p.countdown_ticking, Math.max(0, now - at) / 1000);
  /* cdh: the hint key of the countdown row, or null when the row explains itself. */
  const cdh = cdHint(p.countdown_ctl, p.auto_off, p.countdown_ticking);
  /* Requests a relay level. Switching on during a lockout first asks, because it clears the trip and energizes the outlet. */
  const relay = async (on: boolean): Promise<void> => {
    if (on && P.lockout && !await ask(t('pw_on_trip_t'), [t('pw_on_trip_p')], t('pw_on_trip_yes'), true)) return;
    await C.run('relay', 'relay_set', { on });
  };
  /* Saves one sparse power setting and shows its result line. */
  const savePwr = async (key: string, patch: object): Promise<boolean> => {
    try {
      await saveCfg({ pwr: patch });
      setSl({ ...sl, [key]: { text: '', tone: '' } });
      return true;
    } catch (e) {
      setSl({ ...sl, [key]: { text: (e as Error).message, tone: 'bad' } });
      return false;
    }
  };
  /* secs: the typed duration as whole seconds, or null. */
  const secs = num(dur, 0, DUR_MAX);
  /* Checks the typed duration and shows its error. Returns the seconds or null. */
  const checkDur = (): number | null => {
    setDurErr(secs === null ? rangeErr(0, DUR_MAX) : '');
    if (secs === null) document.getElementById('pwDur')?.focus();
    return secs;
  };
  /* T: the latched trip; tn: the check name; up: the uptime of the trip; trip: the trip line with the value and unit when known;
   * tchk: the documented causes of the check. */
  const T = P.trip;
  const tn = T ? (TRIP[T.check] ? t(TRIP[T.check]) : T.check) : '';
  const up = T?.uptime_s == null ? t('unknown') : fmtDur(Math.round(T.uptime_s));
  const trip = !T ? '' : T.value === null ? t('pw_trip_pn', tn, up) : t('pw_trip_p', tn, `${T.value} ${T.unit === 'none' ? '' : T.unit}`.trim(), up);
  const tchk = T ? (TRIP_CHK[T.check] ?? []) : [];
  /* lims: the read-only Touch limit rows, bed then nozzle: the name key and the limit, null until the Touch sends it after a restart. */
  const lims = [['ao_bed', p.touch_limits.bed], ['ao_noz', p.touch_limits.nozzle]] as const;
  /* L: the load bar against the lowest configured limit, or null without a reading or a limit. */
  const L = loadLevel(M.power_w, [pc.pwr.protect.limit_w, pc.pwr.protect.sustained_w]);
  /* usbOff: true while USB1 refuses a direct command: it follows the relay, or a command runs. */
  const usbOff = p.usb1_follow || !!C.busy.usb;
  return (
    <section class="screen" data-screen="power" aria-labelledby="h-pw" hidden={screen.value !== 'power'}>
      <h1 id="h-pw" class="vh">{t('nav_power')}</h1>
      {P.lockout
        ? (
          <Note tone="bad" icon={circleAlert} title={t('pw_trip_t')} body={(trip + ' ' + t('pw_trip_h')).trim()}>
            {tchk.length ? <Checks items={tchk.map(k => t(k))} /> : null}
          </Note>
        )
        : null}
      {P.alerts.map(a => <Note key={a} tone="bad" icon={triangleAlert} title={alertName(a)} body={a === 'welded_relay' || a === 'meter_fail' ? t(`al_${a}_p`) : undefined} />)}
      {P.persist_ok ? null : <Note tone="warn" icon={triangleAlert} title={t('pw_trip_persist')} />}
      {p.relay_persist_ok ? null : <Note tone="warn" icon={triangleAlert} title={t('pw_relay_persist')} />}
      {/* The instrument block: the port faceplate of the unit docked on the hero. */}
      <div class="console">
        {/* The faceplate tiles follow the physical order of the unit: the outlet cable, then the USB2 and USB1 ports. A tile shows
          * only the reported state: a click never flips it before the next state document. */}
        <div class="pface" role="group" aria-label={t('pw_outputs')}>
          <button
            type="button"
            class="ptile"
            role="switch"
            id="pwRelay"
            aria-checked={p.relay}
            aria-labelledby="pwRelL"
            aria-busy={C.busy.relay ? 'true' : undefined}
            aria-disabled={C.busy.relay ? 'true' : undefined}
            onClick={() => { if (!C.busy.relay) void relay(!p.relay); }}
          >
            <span class="ptop"><Icon i={C.busy.relay ? loaderCircle : powerIc} spin={C.busy.relay} /><span id="pwRelL">{t('pw_relay')}</span></span>
            <small aria-hidden="true">{t(p.relay ? 'on' : 'off')}</small>
          </button>
          <div class="ptile">
            <span class="ptop"><Icon i={cable} /><span>{t('pw_usb2')}</span></span>
            <small>{t('pw_always_on')}</small>
          </div>
          <button
            type="button"
            class="ptile"
            role="switch"
            id="pwUsb"
            aria-checked={p.usb1}
            aria-labelledby="pwUsbL"
            aria-describedby={p.usb1_follow ? 'pwUsbS' : undefined}
            aria-busy={C.busy.usb ? 'true' : undefined}
            aria-disabled={usbOff ? 'true' : undefined}
            onClick={() => { if (!usbOff) void C.run('usb', 'usb1_set', { on: !p.usb1 }); }}
          >
            <span class="ptop"><Icon i={C.busy.usb ? loaderCircle : cable} spin={C.busy.usb} /><span id="pwUsbL">{t('pw_usb1')}</span></span>
            {/* The state word repeats aria-checked, so it stays silent; while USB1 follows the relay it also describes the switch, so a
              * screen reader says why a click does nothing. */}
            <small id="pwUsbS" aria-hidden="true">{p.usb1_follow ? t('pw_follows') : t(p.usb1 ? 'on' : 'off')}</small>
          </button>
        </div>
        <div class="panel hero pwhero">
          <Msg l={C.line.relay} />
          <Msg l={C.line.usb} />
          <p class="file">{t(M.valid ? 'm_valid' : 'm_invalid')} · {t('m_age', fmtAgo(M.age_s))}</p>
          <div class="hero-row">
            <h2>{reach.value ? '' : `${t('last_known')} · `}{t(P.lockout ? 'pw_trip_t' : p.relay ? 'pw_hero_on' : 'pw_hero_off')}</h2>
            <p class="pct">{M.power_w === null ? t('unavail') : <>{wattsText(M.power_w)}<small>W</small></>}</p>
          </div>
          {L
            ? (
              <>
                <div class="pload" aria-hidden="true"><span data-tone={L.tone || undefined} style={{ '--p': `${L.fill}%` }} /><i /></div>
                <p class="hint">{t('pw_load', L.pct, L.ref)}</p>
              </>
            )
            : null}
          <dl class="facts">
            <div><dt>{t('m_v')}</dt><dd>{fmtVal(M.voltage_v, 1, 'V')}</dd></div>
            <div><dt>{t('m_a')}</dt><dd>{fmtVal(M.current_a, 3, 'A')}</dd></div>
            <div><dt>{t('m_hz')}</dt><dd>{fmtVal(M.frequency_hz, 1, 'Hz')}</dd></div>
            <div><dt>{t('m_kwh')}</dt><dd>{fmtVal(M.energy_kwh, 3, 'kWh')}</dd></div>
          </dl>
          {M.energy_kwh === null ? <p class="hint">{t('en_null')}</p> : null}
          <MeterGraph limit={L ? L.ref : null} />
          <div class="btns pwbtns">
            <button
              class="btn sm"
              type="button"
              disabled={C.busy.en}
              onClick={async () => {
                if (await ask(t('en_reset_t'), [t('en_reset_p')], t('en_reset'), true)) await C.run('en', 'energy_reset');
              }}
            >
              <Icon i={rotateCcw} /><span>{t('en_reset')}</span>
            </button>
          </div>
          <Msg l={C.line.en} />
          {/* The countdown footer shows only while a countdown runs; its controls stay in the Auto power-off group. */}
          {p.countdown === 'running'
            ? (
              <div class="row herofoot">
                <Icon i={timer} />
                <div class="grow"><b>{t('cd_running')}{left === null ? '' : ' · ' + t('cd_left_v', fmtDur(left))}</b></div>
              </div>
            )
            : null}
        </div>
      </div>
      {/* From 900px the groups sit in two columns: the automation and the output behavior, then protection and the Touch link. */}
      <div class="hcols">
        <div>
        <div class="group">
          <h2>{t('pw_auto')}</h2>
          <div class="panel">
            <div class="row">
              <Icon i={thermometer} />
              <div class="grow"><b id="pwAoL">{t('pw_auto')}</b><small>{t('ao_h')}</small></div>
              <input type="checkbox" role="switch" id="pwAo" aria-labelledby="pwAoL" checked={p.auto_off} disabled={C.busy.ao} onChange={e => { e.currentTarget.checked = p.auto_off; void C.run('ao', 'auto_off_set', { on: !p.auto_off }, true); }} />
            </div>
            <Msg l={C.line.ao} />
            {hasTouch.value
              ? lims.map(([k, l]) => (
                <div class="row" key={k}>
                  <div class="grow"><b>{t(k)}</b>{l ? <small>{t('ao_below', l.c)}</small> : null}</div>
                  <span class="val">{t(!l ? 'unknown' : l.on ? 'on' : 'off')}</span>
                </div>
              ))
              : null}
            <div class="row">
              <Icon i={timer} />
              <div class="grow">
                <b>{t(`cd_${p.countdown}`)}{left === null ? '' : ' · ' + t('cd_left_v', fmtDur(left))}</b>
                {cdh === null ? null : <small>{t(cdh)}</small>}
              </div>
              <span class="val">{t('pw_auto')} {t(p.auto_off ? 'on' : 'off')}</span>
            </div>
            <NumField id="pwDur" label={t('cd_dur_l')} value={dur} on={setDur} err={durErr} hint={t('cd_saved', pc.pwr.countdown_s)} />
            <div class="btns">
              {p.countdown_ctl === 1
                ? <button class="btn sm primary" type="button" disabled={C.busy.cd} onClick={() => { void C.run('cd', 'countdown_pause'); }}><Icon i={timer} /><span>{t('cd_pause')}</span></button>
                : <button class="btn sm primary" type="button" disabled={C.busy.cd} onClick={() => { void C.run('cd', 'countdown_start'); }}><Icon i={timer} /><span>{t(p.countdown_ctl === 0 ? 'cd_start' : 'cd_resume')}</span></button>}
              <button class="btn sm" type="button" disabled={C.busy.cdr} onClick={() => { const s = checkDur(); if (s !== null) void C.run('cdr', 'countdown_start', { seconds: s }); }}>
                <Icon i={timer} /><span>{t('cd_restart')}</span>
              </button>
              {p.countdown_ctl === 0 ? null : <button class="btn sm" type="button" disabled={C.busy.cdx} onClick={() => { void C.run('cdx', 'countdown_cancel'); }}><Icon i={xIc} /><span>{t('cd_cancel')}</span></button>}
            </div>
            {/* The saved default duration has its own row, apart from the controls of the running countdown. */}
            <div class="btns topline">
              <button class="btn sm" type="button" onClick={() => { const s = checkDur(); if (s !== null) void savePwr('cd', { countdown_s: s }).then(ok => ok && toast(t('saved'))); }}>
                <Icon i={save} /><span>{t('cd_default')}</span>
              </button>
            </div>
            <Msg l={C.line.cd} />
            <Msg l={C.line.cdr} />
            <Msg l={C.line.cdx} />
            <Msg l={sl.cd} />
          </div>
        </div>
          <div class="group">
            <h2>{t('pw_behavior')}</h2>
            <div class="panel">
              <div class="row">
                <div class="grow"><b id="pwFolL">{t('pw_follow')}</b></div>
                <input type="checkbox" role="switch" id="pwFollow" aria-labelledby="pwFolL" checked={p.usb1_follow} disabled={C.busy.follow} onChange={e => { e.currentTarget.checked = p.usb1_follow; void C.run('follow', 'follow_set', { on: !p.usb1_follow }, true); }} />
              </div>
              <Msg l={C.line.follow} />
              <div class="row">
                <div class="grow"><b id="pwBootL">{t('pw_boot')}</b><small>{t('pw_boot_h')}</small></div>
                <select id="pwBoot" aria-labelledby="pwBootL" value={pc.pwr.relay_boot} onChange={e => { const v = e.currentTarget.value; e.currentTarget.value = pc.pwr.relay_boot; void savePwr('boot', { relay_boot: v }); }}>
                  <option value="off">{t('off')}</option>
                  <option value="on">{t('on')}</option>
                  <option value="last">{t('pw_boot_last')}</option>
                </select>
              </div>
              <Msg l={sl.boot} />
            </div>
          </div>
        </div>
        <div>
          <Protection />
          {hasTouch.value ? <TouchLink /> : null}
        </div>
      </div>
    </section>
  );
}
