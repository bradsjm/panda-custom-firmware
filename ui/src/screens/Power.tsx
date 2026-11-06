/* The Power page of a power product: protection notes, outputs, meter, countdown, stored auto power-off, Protection, and the Touch link.
 * Outputs show only the reported state: a switch never changes from an HTTP answer alone. */
import type { JSX } from 'preact';
import { useEffect, useState } from 'preact/hooks';
import { t, type Key } from '../i18n';
import { saveCfg } from '../api/http';
import { cable, circleAlert, power as powerIc, rotateCcw, save, thermometer, timer, triangleAlert, x as xIc, zap } from '../icons';
import { fmtDur, fmtVal, num, rangeErr, useCommands, useDraft, type Line } from '../lib/power';
import { fmtAgo } from '../lib/format';
import { hasTouch, powerCfg, powerState, screen } from '../store';
import { ask } from '../parts/Confirm';
import { Icon } from '../parts/Icon';
import { Checks, Note } from '../parts/Note';
import { Msg, NumField, Protection, SaveErr } from '../parts/Protection';
import { SaveLine } from '../parts/SaveLine';
import { TouchLink } from '../parts/TouchLink';
import { toast } from '../parts/Toast';

/* The name key of each protection check that a trip reports (products/pwr/API.md, "Trip and profile"). */
const TRIP: Record<string, Key> = { P1: 'trip_p1', P1b: 'trip_p1b', P2: 'trip_p2', P4: 'trip_p4', P7: 'trip_p7', P8: 'trip_p8' };
/* The documented causes of each trip check, for the What to check list. P4, P7, and P8 have no cause to check. */
const TRIP_CHK: Record<string, Key[]> = { P1: ['chk_trip_p1'], P1b: ['chk_trip_p1b', 'chk_trip_heater'], P2: ['chk_trip_p2'] };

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
  /* ao: the auto power-off limits draft; aoErr: its field error; aoBusy: true while its save runs; sl: a save result line. */
  const ao = useDraft({ bed: String(pc?.pwr.auto_off_bed_c ?? ''), noz: String(pc?.pwr.auto_off_nozzle_c ?? '') });
  const [aoErr, setAoErr] = useState<{ f: string; m: string } | null>(null);
  const [aoBusy, setAoBusy] = useState(false);
  const [sl, setSl] = useState<Record<string, Line>>({});
  useEffect(() => {
    if (pc && !dur) setDur(String(pc.pwr.countdown_s));
  }, [pc?.pwr.countdown_s]);
  useEffect(() => {
    setAt(Date.now());
  }, [p?.countdown_left_s, p?.countdown]);
  /* The local display counts down between two states while the countdown runs. It never decides that the countdown ended. */
  useEffect(() => {
    if (p?.countdown !== 'running') return;
    /* id: the display timer. */
    const id = setInterval(() => setNow(Date.now()), 1000);
    return () => clearInterval(id);
  }, [p?.countdown]);
  if (!p || !pc) return null;
  /* M: the meter; P: the protection state; left: the shown remaining seconds, at least 1 while not idle. */
  const M = p.meter, P = p.protect;
  const left = p.countdown_left_s === null ? null : p.countdown === 'running' ? Math.max(1, p.countdown_left_s - Math.floor(Math.max(0, now - at) / 1000)) : p.countdown_left_s;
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
  const secs = num(dur, 1, 86400);
  /* Checks the typed duration and shows its error. Returns the seconds or null. */
  const checkDur = (): number | null => {
    setDurErr(secs === null ? rangeErr(1, 86400) : '');
    if (secs === null) document.getElementById('pwDur')?.focus();
    return secs;
  };
  /* Saves the auto power-off limits after the range checks. */
  const saveAo = async (): Promise<void> => {
    /* b, n: the checked limits; bad: the first invalid field. */
    const b = num(ao.d.bed, 0, 127), n = num(ao.d.noz, 0, 127);
    const bad = b === null ? 'aoBed' : n === null ? 'aoNoz' : '';
    setAoErr(bad ? { f: bad, m: rangeErr(0, 127) } : null);
    if (bad) {
      document.getElementById(bad)?.focus();
      return;
    }
    setAoBusy(true);
    if (await savePwr('ao', { auto_off_bed_c: b, auto_off_nozzle_c: n })) {
      ao.done();
      toast(t('saved'));
    }
    setAoBusy(false);
  };
  /* Returns the limits to the saved values, the current ones after a change elsewhere, and clears their errors. The focus moves to
   * the first limit field, because the Discard or Reload button hides. */
  const discardAo = (): void => {
    ao.reset();
    setAoErr(null);
    setSl({ ...sl, ao: { text: '', tone: '' } });
    document.getElementById('aoBed')?.focus();
  };
  /* T: the latched trip; tn: the check name; up: the uptime of the trip; trip: the trip line with the value and unit when known;
   * tchk: the documented causes of the check. */
  const T = P.trip;
  const tn = T ? (TRIP[T.check] ? t(TRIP[T.check]) : T.check) : '';
  const up = T?.uptime_s == null ? t('unknown') : fmtDur(Math.round(T.uptime_s));
  const trip = !T ? '' : T.value === null ? t('pw_trip_pn', tn, up) : t('pw_trip_p', tn, `${T.value} ${T.unit === 'none' ? '' : T.unit}`.trim(), up);
  const tchk = T ? (TRIP_CHK[T.check] ?? []) : [];
  return (
    <section class="screen" data-screen="power" aria-labelledby="h-pw" hidden={screen.value !== 'power'}>
      <h1 id="h-pw">{t('nav_power')}</h1>
      {P.lockout
        ? (
          <Note tone="bad" icon={circleAlert} title={t('pw_trip_t')} body={(trip + ' ' + t('pw_trip_h')).trim()}>
            {tchk.length ? <Checks items={tchk.map(k => t(k))} /> : null}
          </Note>
        )
        : null}
      {P.alerts.map(a => <Note key={a} tone="bad" icon={triangleAlert} title={a === 'welded_relay' || a === 'meter_fail' ? t(`al_${a}`) : t('al_other', a)} body={a === 'welded_relay' || a === 'meter_fail' ? t(`al_${a}_p`) : undefined} />)}
      {P.persist_ok ? null : <Note tone="warn" icon={triangleAlert} title={t('pw_trip_persist')} />}
      {p.relay_persist_ok ? null : <Note tone="warn" icon={triangleAlert} title={t('pw_relay_persist')} />}
      <div class="group">
        <h2>{t('pw_outputs')}</h2>
        <div class="panel">
          <div class="row">
            <Icon i={powerIc} />
            <div class="grow"><b id="pwRelL">{t('pw_relay')}</b><small>{t(p.relay ? 'on' : 'off')}</small></div>
            <input type="checkbox" role="switch" id="pwRelay" aria-labelledby="pwRelL" checked={p.relay} disabled={C.busy.relay} onChange={e => { e.currentTarget.checked = p.relay; void relay(!p.relay); }} />
          </div>
          <Msg l={C.line.relay} />
          <div class="row">
            <Icon i={cable} />
            <div class="grow"><b id="pwUsbL">{t('pw_usb1')}</b><small>{p.usb1_follow ? t('pw_usb1_follow_h', t(p.usb1 ? 'on' : 'off')) : t(p.usb1 ? 'on' : 'off')}</small></div>
            <input type="checkbox" role="switch" id="pwUsb" aria-labelledby="pwUsbL" checked={p.usb1} disabled={p.usb1_follow || C.busy.usb} onChange={e => { e.currentTarget.checked = p.usb1; void C.run('usb', 'usb1_set', { on: !p.usb1 }); }} />
          </div>
          <Msg l={C.line.usb} />
          <div class="row">
            <div class="grow"><b id="pwFolL">{t('pw_follow')}</b><small>{t('pw_follow_h')}</small></div>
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
      <div class="group">
        <h2>{t('pw_meter')}</h2>
        <div class="panel">
          <div class="row">
            <Icon i={zap} />
            <div class="grow"><span class="pwbig">{fmtVal(M.power_w, 1, 'W')}</span><small>{t(M.valid ? 'm_valid' : 'm_invalid')} · {t('m_age', fmtAgo(M.age_s))}</small></div>
          </div>
          <dl class="facts pwfacts">
            <div><dt>{t('m_v')}</dt><dd>{fmtVal(M.voltage_v, 1, 'V')}</dd></div>
            <div><dt>{t('m_a')}</dt><dd>{fmtVal(M.current_a, 3, 'A')}</dd></div>
            <div><dt>{t('m_hz')}</dt><dd>{fmtVal(M.frequency_hz, 2, 'Hz')}</dd></div>
            <div><dt>{t('m_kwh')}</dt><dd>{fmtVal(M.energy_kwh, 3, 'kWh')}</dd></div>
          </dl>
          {M.energy_kwh === null ? <p class="hint pad">{t('en_null')}</p> : null}
          <div class="btns topline">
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
        </div>
      </div>
      <div class="group">
        <h2>{t('cd_title')}</h2>
        <div class="panel">
          <div class="row">
            <Icon i={timer} />
            <div class="grow">
              <b>{t(`cd_${p.countdown}`)}{left === null ? '' : ' · ' + t('cd_left_v', fmtDur(left))}</b>
              <small>{t(p.countdown === 'paused' ? 'cd_paused_h' : p.relay ? 'cd_h' : 'cd_off_h')}</small>
            </div>
          </div>
          <NumField id="pwDur" label={t('cd_dur') + ' (s)'} value={dur} on={setDur} err={durErr} hint={t('cd_saved', pc.pwr.countdown_s)} />
          <div class="btns">
            <button class="btn sm primary" type="button" disabled={!p.relay || C.busy.cd} onClick={() => { const s = checkDur(); if (s !== null) void C.run('cd', 'countdown_start', { seconds: s }); }}>
              <Icon i={timer} /><span>{t(p.countdown === 'idle' ? 'cd_start' : 'cd_restart')}</span>
            </button>
            {p.countdown === 'idle' ? null : <button class="btn sm" type="button" disabled={C.busy.cdx} onClick={() => { void C.run('cdx', 'countdown_cancel'); }}><Icon i={xIc} /><span>{t('cd_cancel')}</span></button>}
            <button class="btn sm" type="button" disabled={secs === pc.pwr.countdown_s} onClick={() => { const s = checkDur(); if (s !== null) void savePwr('cd', { countdown_s: s }).then(ok => ok && toast(t('saved'))); }}>
              <Icon i={save} /><span>{t('cd_default')}</span>
            </button>
          </div>
          <Msg l={C.line.cd} />
          <Msg l={C.line.cdx} />
          <Msg l={sl.cd} />
        </div>
      </div>
      <div class="group">
        <h2>{t('pw_auto')}</h2>
        <div class="panel">
          <div class="row">
            <Icon i={thermometer} />
            <div class="grow"><b id="pwAoL">{t('pw_auto')}</b><small>{t('ao_h')}</small></div>
            <input type="checkbox" role="switch" id="pwAo" aria-labelledby="pwAoL" checked={p.auto_off} disabled={C.busy.ao} onChange={e => { e.currentTarget.checked = p.auto_off; void C.run('ao', 'auto_off_set', { on: !p.auto_off }, true); }} />
          </div>
          <Msg l={C.line.ao} />
          <div class="pwgrid">
            <NumField id="aoBed" label={t('ao_bed') + ' (°C)'} value={ao.d.bed} on={bed => ao.set({ bed })} err={aoErr?.f === 'aoBed' ? aoErr.m : ''} />
            <NumField id="aoNoz" label={t('ao_noz') + ' (°C)'} value={ao.d.noz} on={noz => ao.set({ noz })} err={aoErr?.f === 'aoNoz' ? aoErr.m : ''} />
          </div>
          <SaveLine id="ao" changed={ao.dirty} moved={ao.moved} busy={aoBusy} onSave={() => { void saveAo(); }} onDiscard={discardAo}>
            <SaveErr l={sl.ao} />
          </SaveLine>
        </div>
      </div>
      <Protection />
      {hasTouch.value ? <TouchLink /> : null}
    </section>
  );
}
