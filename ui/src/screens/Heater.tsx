// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Heater page of a heater product, in task order: the notice stack, then the console (the thermostat dial with the mode control
 * docked on the hero with the mode result, the context line, the status line with its action, and the Element, Blower, and Time
 * facts), then the panel of the selected mode (the Auto rule scale with the material, or Filament drying), the temperature graph,
 * the filter, and the printer status row that opens the Printer page. Turn off is the header stop (HeaterStop in HeaterBits.tsx).
 * The mode control changes only from the next state document, never from an HTTP answer. Heater build only. */
import type { JSX } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import { t, type Key } from '../i18n';
import { get, saveCfg } from '../api/http';
import type { FaultHistory, HeaterSettings, HeaterSnap, HeaterState } from '../api/types';
import { circleAlert, info as infoIc, loaderCircle, play, printer as printerIc, rotateCcw, square, triangleAlert } from '../icons';
import { linkTone, linkWord } from '../lib/conn';
import { notices, statusKeys, type NoticeId } from '../lib/heater';
import { fmtDur, num, useCommands } from '../lib/power';
import { fmtAgo } from '../lib/format';
import { heaterCfg, heaterState, linkDevSection, otaRun, prefs, reach, screen } from '../store';
import { ask } from '../parts/Confirm';
import { Icon } from '../parts/Icon';
import { Checks, Note } from '../parts/Note';
import { Msg, NumField } from '../parts/Protection';
import { OfflineNote } from '../parts/OfflineNote';
import { SaveLine } from '../parts/SaveLine';
import { StatusRow } from '../parts/StatusRow';
import { toast } from '../parts/Toast';
import { clsLabel, faultBody, faultFix, faultSeen, faultTitle, fmtC, modeName } from '../parts/HeaterBits';
import { HeaterDial } from '../parts/HeaterDial';
import { HeaterGraph } from '../parts/HeaterGraph';
import { Seg } from '../parts/Seg';

/* The highest bed temperature of the Auto rule scale in °C, the top of the trigger range (filter_trig_c and heat_trig_c, 0 to 120). */
const BED_MAX_C = 120;
/* Returns the position of a bed temperature on the Auto rule scale in percent, clamped to the scale. */
const bedPct = (c: number): number => Math.max(0, Math.min(100, (c * 100) / BED_MAX_C));
/* Returns the class that keeps a marker label of the Auto rule scale inside the scale near either end. */
const edge = (c: number): string => (bedPct(c) < 12 ? ' e0' : bedPct(c) > 88 ? ' e1' : '');

/* Returns the placeholders of a status line key. */
function lineArgs(k: string, S: HeaterState, C: HeaterSettings): (string | number)[] {
  /* h: the heater state; P: the printer state. */
  const h = S.heater, P = S.printer;
  /* bed: the bed reading. */
  const bed = P.bed === null ? '?' : P.bed.toFixed(0);
  switch (k) {
    case 'ht_r_idle': return [C.heater.filter_trig_c];
    case 'ht_r_bed_low': return [bed, C.heater.filter_trig_c];
    case 'ht_r_below_heat': return [bed, C.heater.heat_trig_c];
    case 'ht_r_material_off': case 'ht_r_job_lock': return [clsLabel(h.material.cls)];
    case 'ht_r_old_relay': return [P.relay_ip];
    case 'ht_r_hold_stale': return [fmtAgo(P.age_s)];
    case 'ht_r_purge': return [fmtDur(h.purge_left_s ?? 0)];
    default: return [];
  }
}

/* The Time fact: the first remaining time that applies. */
function timeFact(h: HeaterSnap): [Key, string] | null {
  if (h.dry.running && h.dry.left_s !== null) return ['time_left', fmtDur(h.dry.left_s)];
  if (h.op === 'purge' && h.purge_left_s !== null) return ['ht_f_purge', fmtDur(h.purge_left_s)];
  if (h.op === 'cooldown' && h.cool_s !== null) return ['ht_f_cool', fmtDur(h.cool_s)];
  return null;
}

/* The Heater page. */
export function Heater(): JSX.Element | null {
  /* S, C: the heater state and settings; R: the command runner. */
  const S = heaterState.value, C = heaterCfg.value;
  const R = useCommands(JSON.stringify(S?.heater.mode ?? null) + (S?.heater.op ?? ''));
  /* dis: the dismissed notices; ann: the announced status. */
  const [dis, setDis] = useState<ReadonlySet<NoticeId>>(() => {
    /* d: the dismissal times. */
    const d = prefs.get<Record<string, number | string>>('hnote', {});
    return new Set(Object.keys(d).filter(k => (k === 'filter_due' ? Date.now() - Number(d[k]) < 86400000 : k === 'old_relay')) as NoticeId[]);
  });
  const [ann, setAnn] = useState('');
  /* fh: the fault history, which holds the uptime of the active fault, or null before it loads or after a load error. */
  const [fh, setFh] = useState<FaultHistory | null>(null);
  /* dd: the edited custom Dry values, or null while they follow the saved values; dTried: a save was tried, so field errors show;
   * dBusy: a save runs; dErr: the save error. */
  const [dd, setDd] = useState<{ c: string; h: string } | null>(null);
  const [dTried, setDTried] = useState(false);
  const [dBusy, setDBusy] = useState(false);
  const [dErr, setDErr] = useState('');
  /* boot: the last seen boot id and mode. */
  const boot = useRef<{ id: number; mode: string } | null>(null);
  /* Announces an operating state and reason that holds for 2 s. */
  useEffect(() => {
    if (!S || !C) return;
    /* k: the status keys; id: the delay. */
    const k = statusKeys(S.heater.op, S.heater.reason);
    const id = setTimeout(() => setAnn(t('ht_announce', t(k.title as Key), k.line ? t(k.line as Key, ...lineArgs(k.line, S, C)) : '')), 2000);
    return () => clearTimeout(id);
  }, [S?.heater.op, S?.heater.reason]);
  /* Shows the restart toast when the boot id changes after On or Dry ran. */
  useEffect(() => {
    if (!S) return;
    /* b: the last seen boot. */
    const b = boot.current;
    if (b && b.id !== S.heater.boot_id && (b.mode === 'on' || b.mode === 'dry')) toast(t('ht_rebooted'));
    boot.current = { id: S.heater.boot_id, mode: S.heater.mode };
  }, [S?.heater.boot_id, S?.heater.mode]);
  /* Loads the fault history when a fault starts, for the uptime of the fault. */
  useEffect(() => {
    /* Fault numbers restart with each boot, so a history from an earlier boot must not answer for the new fault. */
    setFh(null);
    if (!S?.heater.fault.code) return;
    get<FaultHistory>('/api/heater/faults').then(setFh, () => setFh(null));
  }, [S?.heater.fault.seq, S?.heater.boot_id]);
  if (!S || !C) return null;
  /* h, P: the heater and printer states; off: controls are unavailable; ota: an update runs; k: the status keys. */
  const h = S.heater, P = S.printer;
  const ota = otaRun.value || h.op === 'update';
  const off = !reach.value || ota;
  const k = statusKeys(h.op, h.reason);
  const noPrinter = C.source === 'none';
  /* line: the status line text. */
  const line = [k.line, k.line2].filter(Boolean).map(x => t(x as Key, ...lineArgs(x as string, S, C))).join(' ');
  /* Re-arms a job-specific Auto block. */
  const rearm = (): void => void R.run('act', 'heater_mode', { mode: h.selected, rearm: true });
  /* Dismisses a notice and stores the time. */
  const dismiss = (id: NoticeId): void => {
    setDis(d => new Set([...d, id]));
    prefs.set('hnote', { ...prefs.get('hnote', {}), [id]: id === 'old_relay' ? P.relay_ip : Date.now() });
  };
  /* bound: a printer is bound; N: the notices. */
  const bound = C.source === 'bambu' && !!(C.printer.serial || C.printer.ip);
  const N = notices({
    fault: h.fault.code, inhibit: h.inhibit, reach: reach.value, ota,
    link: bound ? P.link : null, oldRelay: P.relay === 'follow' && P.relay_rev !== null && P.relay_rev < 4, filterPersist: h.filter.persist_ok,
    filterDue: h.filter.due, dismissed: dis,
  });
  /* fb: the fault body and checks. */
  const fb = faultBody(h);
  /* Renders one notice. */
  const note = (id: NoticeId): JSX.Element | null => {
    switch (id) {
      case 'fault': case 'owner':
        return (
          <div class="note-wrap" key={id}>
            <Note tone="bad" icon={circleAlert} title={faultTitle(h.fault.code ?? '')} body={[fb.body, faultFix(h.fault.code ?? '')].filter(Boolean).join(' ')}>
              <p class="hint">{faultSeen(h.fault, fh)}</p>
              {/* Turn off is the header stop on every screen, so the notice links only to the fault details. */}
              <div class="btns">
                <a class="btn sm" href="#device" onClick={e => linkDevSection(e, 'grpHFlt')}>{t('hx_go_clear')}</a>
              </div>
              {fb.checks.length ? <Checks items={fb.checks} /> : null}
            </Note>
          </div>
        );
      case 'inhibit': {
        /* ik: the inhibit text keys; sens: the sensor with a fault. */
        const ik = ({ sensor: ['hi_sensor_t', 'hi_sensor_p'], strap: ['hi_strap_t', 'hi_strap_p'], timer: ['hi_timer_t', 'hi_restart_p'] } as Record<string, [Key, Key]>)[h.inhibit ?? ''];
        const sens = h.element.fault ? h.element : h.chamber;
        return <Note key={id} tone="warn" icon={triangleAlert} title={t(ik[0])} body={t(ik[1], t(h.element.fault ? 'hx_s_element' : 'hx_s_chamber'), t(`hi_w_${sens.fault ?? 'adc'}` as Key))} />;
      }
      case 'offline':
        return <OfflineNote key={id} />;
      case 'update':
        return <Note key={id} tone="info" icon={infoIc} title={t('ht_ota_t')} />;
      case 'error':
        return h.inhibit === 'rearm'
          ? <Note key={id} tone="warn" icon={triangleAlert} title={t('hp_n_rearm_t')} body={t('ht_r_rearm')} />
          : <Note key={id} tone="warn" icon={triangleAlert} title={t('hp_n_err_t')} body={t('hp_n_err_p', P.print_error)} />;
      case 'link':
        return P.link === 'auth_failed'
          ? <Note key={id} tone="bad" icon={circleAlert} title={t('n_code_t')} body={t('n_code_p')}><div class="btns"><a class="btn sm" href="#printer">{t('change')}</a></div></Note>
          : P.link === 'offline'
            ? <Note key={id} tone="warn" icon={triangleAlert} title={t('n_off_t', P.name)} body={t('n_off_p', fmtAgo(P.age_s))} />
            : <Note key={id} tone="warn" icon={triangleAlert} title={t('hp_n_stale_t')} body={t('hp_n_stale_p', fmtAgo(P.age_s))} />;
      case 'info':
        return <Note key={id} tone="info" icon={infoIc} title={t(h.inhibit === 'pause' ? 'hp_n_pause_t' : 'ht_op_hold')} body={h.inhibit === 'reconnect' ? t('ht_r_hold_reconnect') : undefined} />;
      case 'old_relay':
        return (
          <Note key={id} tone="info" icon={infoIc} title={t('hm_old_relay_t')} body={t('hm_old_relay_p', P.relay_ip)}>
            <div class="btns">
              <a class="btn sm" href={`http://${P.relay_ip}/`} target="_blank" rel="noopener">{t('hp_open_relay', P.relay_ip)}</a>
              <button class="btn sm" type="button" onClick={() => dismiss(id)}>{t('dismiss')}</button>
            </div>
          </Note>
        );
      case 'filter_persist':
        return <Note key={id} tone="warn" icon={triangleAlert} title={t('hf_persist')} />;
      case 'filter_due':
        return (
          <Note key={id} tone="warn" icon={triangleAlert} title={t('hf_due_t')} body={t('hf_due_p', (h.filter.used_h ?? 0).toFixed(1), C.heater.filter_life_h)}>
            <div class="btns">
              <a class="btn sm" href="#heater/filter" onClick={e => { e.preventDefault(); document.getElementById('hfT')?.scrollIntoView(); }}>{t('hf_reset')}</a>
              <button class="btn sm" type="button" onClick={() => dismiss(id)}>{t('dismiss')}</button>
            </div>
          </Note>
        );
      default:
        return null;
    }
  };
  /* act: the status line action. */
  const act = (): JSX.Element | null => {
    switch (k.act) {
      case 'connect': return <a class="btn sm" href="#printer">{t('hp_connect')}</a>;
      case 'material': return <a class="btn sm" href="#device" onClick={e => linkDevSection(e, 'grpHMat')}>{t('hm_edit')}</a>;
      case 'relay': return <a class="btn sm" href={`http://${P.relay_ip}/`} target="_blank" rel="noopener">{t('hp_open_relay', P.relay_ip)}</a>;
      case 'rearm': return <button class="btn sm" type="button" aria-disabled={off || R.busy.act ? 'true' : undefined} onClick={() => { if (!off && !R.busy.act) rearm(); }}><Icon i={rotateCcw} /><span>{t('ht_rearm')}</span></button>;
      default: return null;
    }
  };
  /* tf: the Time fact; ctx: the context line. */
  const tf = timeFact(h);
  /* tray: the active printer tray, or "" without one; ctx: the context line, the mode and the material, then the tray. */
  const tray = P.tray.kind === 'ams' ? t('hp_tray_ams', (P.tray.ams ?? 0) + 1, (P.tray.slot ?? 0) + 1) : P.tray.kind === 'ext' ? t('hp_tray_ext') : '';
  const mctx = h.mode === 'off' ? t('ht_ctx', modeName(h.selected)) : h.mode === 'auto' && h.material.name ? `${modeName(h.mode)} · ${clsLabel(h.material.cls)}` : modeName(h.mode);
  const ctx = tray ? `${mctx} · ${tray}` : mctx;
  /* title: the operation word of the dial, with the last-known prefix while the device does not answer. */
  const title = (reach.value ? '' : `${t('last_known')} · `) + t(k.title as Key);
  /* f, ht: the filter and heat triggers of the Auto rule scale in °C. */
  const f = C.heater.filter_trig_c, ht = C.heater.heat_trig_c;
  /* Starts or stops drying. */
  const dryStop = async (): Promise<void> => {
    if (await ask(t('hd_stop_t'), [t('hd_stop_p', fmtDur(h.dry.left_s ?? 0))], t('hd_stop'), true)) void R.run('dry', 'drying_stop');
  };
  /* noReset: true while the device is unreachable or an output runs, because the firmware refuses a filter reset then. */
  const noReset = off || h.heater_on || h.blower_on;
  /* Resets the filter usage after the confirm. */
  const fReset = async (): Promise<void> => {
    if (noReset) return;
    if (await ask(t('hf_reset_t'), [t('hf_reset_p', (h.filter.used_h ?? 0).toFixed(1))], t('hf_reset'), true)) void R.run('filter', 'filter_reset');
  };
  /* F: the filter state; used: the used share in percent, capped. */
  const F = h.filter;
  const used = F.used_h === null ? 0 : Math.min(100, (F.used_h * 100) / Math.max(1, F.life_h));
  /* dSaved: the saved custom Dry values as text; dv: the shown values; dc, dh: the parsed values, null when out of range;
   * dChanged: the shown values differ from the saved values. */
  const dSaved = { c: String(C.heater.dry.custom_c), h: String(C.heater.dry.custom_h) };
  const dv = dd ?? dSaved;
  const dc = num(dv.c, 40, 60), dh = num(dv.h, 1, 99);
  const dChanged = dv.c !== dSaved.c || dv.h !== dSaved.h;
  /* Sets the draft. A draft equal to the saved values clears, so the fields follow later saved changes again. */
  const setDraft = (n: { c: string; h: string }): void => setDd(n.c === dSaved.c && n.h === dSaved.h ? null : n);
  /* Saves the custom Dry values. Field errors show from the first save attempt. */
  const dSave = async (): Promise<void> => {
    setDTried(true);
    if (dc === null || dh === null) {
      document.getElementById(dc === null ? 'hdC' : 'hdH')?.focus();
      return;
    }
    setDBusy(true);
    setDErr('');
    try {
      await saveCfg({ heater: { dry: { custom_c: dc, custom_h: dh } } });
      setDd(null);
      setDTried(false);
    } catch (e) {
      setDErr((e as Error).message);
    }
    setDBusy(false);
  };
  /* preset: the Dry preset buttons. */
  const presets = [['pla', 'PLA', 55, 12], ['petg', 'PETG', 60, 12], ['custom', t('hd_custom'), C.heater.dry.custom_c, C.heater.dry.custom_h]] as const;
  return (
    <section class="screen" data-screen="heater" aria-labelledby="h-heater" hidden={screen.value !== 'heater'}>
      <h1 id="h-heater" class="vh">{t('nav_heater')}</h1>
      {N.show.map(note)}
      {N.more ? <p class="hint" style={{ 'margin-bottom': '16px' }}>{t('ht_more', N.more)}</p> : null}
      {/* The console: the thermostat dial with the mode control docked on the hero, as one object. The mode result line sits at the top
        * of the hero and takes no space while empty. */}
      <div class="console">
        <HeaterDial h={h} C={C} title={title} off={off} fault={!!h.fault.code} busy={!!R.busy.mode} onMode={m => void R.run('mode', 'heater_mode', { mode: m })} />
        <div class="panel hero" data-stale={reach.value ? undefined : ''}>
          <div class="hmsg"><Msg l={R.line.mode} /></div>
          <p class="file">{ctx}</p>
          <div class="hline" id="htLine">
            {line}
            {act() ? <div>{act()}</div> : null}
            <Msg l={R.line.act} />
          </div>
          {/* The heater switches on and off to hold the target, so its state of one second is left out; the graph shows its share. */}
          <dl class="facts">
            <div><dt>{t('ht_f_el')}</dt><dd>{h.element.valid ? fmtC(h.element.c) : t('unavail')}</dd></div>
            <div><dt>{t('ht_f_air')}</dt><dd><i class="fdot" data-k="air" data-on={h.blower_on ? '' : undefined} />{t(h.blower_on ? 'on' : 'off')}</dd></div>
            {tf ? <div><dt>{t(tf[0])}</dt><dd>{tf[1]}</dd></div> : null}
          </dl>
        </div>
      </div>
      <div class="vh" aria-live="polite">{ann}</div>
      {h.mode === 'dry' || h.selected === 'dry' && h.mode === 'off'
        ? (
          <section class="hgrp">
            <h2>{t('hm_dry_h')}</h2>
            <div class="panel">
              <div class="row">
                <Seg class="wide" role="group" aria-label={t('hm_dry_h')}>
                  {presets.map(([id, name, c, hr]) => (
                    <button key={id} type="button" aria-pressed={C.heater.dry.preset === id} disabled={h.dry.running}
                      onClick={() => { saveCfg({ heater: { dry: { preset: id } } }).catch(e => toast((e as Error).message)); }}>
                      {name}<small>{t('hd_preset_v', c, hr)}</small>
                    </button>
                  ))}
                </Seg>
              </div>
              {C.heater.dry.preset === 'custom' && !h.dry.running
                ? (
                  <>
                    <div class="pwgrid">
                      <NumField id="hdC" label={t('hd_c_l')} value={dv.c} on={c => setDraft({ ...dv, c })} err={dTried && dc === null ? t('err_int', 40, 60) : ''} />
                      <NumField id="hdH" label={t('hd_h_l')} value={dv.h} on={v => setDraft({ ...dv, h: v })} err={dTried && dh === null ? t('err_int', 1, 99) : ''} />
                    </div>
                    <SaveLine id="hdry" changed={dChanged} busy={dBusy} disabled={!reach.value} onSave={() => void dSave()} onDiscard={() => { setDd(null); setDTried(false); }}>
                      {dErr ? <span class="msg bad" role="alert">{dErr}</span> : null}
                    </SaveLine>
                  </>
                )
                : null}
              {h.dry.running ? <p class="hint" style={{ padding: '0 16px' }}>{t('hd_locked_h')}</p> : null}
              <div class="btns">
                {h.dry.running
                  ? <button class="btn" type="button" onClick={() => void dryStop()}><Icon i={square} /><span>{t('hd_stop')}</span></button>
                  : <button class="btn primary" type="button" disabled={h.mode !== 'dry' || off || R.busy.dry || (C.heater.dry.preset === 'custom' && dChanged)} onClick={() => void R.run('dry', 'drying_start')}><Icon i={play} /><span>{t('hd_start')}</span></button>}
                {h.mode !== 'dry' && !h.dry.running ? <span class="hint">{t('hd_start_h')}</span> : null}
              </div>
              <Msg l={R.line.dry} />
              <p class="hint" style={{ padding: '0 16px 12px' }}>{t('hd_timer_h')}</p>
            </div>
          </section>
        )
        : h.selected === 'auto'
          ? (
            <section class="hgrp">
              <h2>{t('hm_auto_h')}</h2>
              <div class="panel">
                {/* The rule scale repeats the triggers and the bed reading for the eye only; the row under it states the rule. */}
                {/* The padded box holds the room of the labels over and under the scale inside the panel. */}
                <div class="hrulebox" aria-hidden="true">
                  <div class="hrule" style={{ '--f': `${bedPct(f)}%`, '--h': `${bedPct(ht)}%` }}>
                    <i class={edge(f)} style={{ '--p': `${bedPct(f)}%` }}><b>{`${f} °C`}</b></i>
                    <i class={edge(ht)} style={{ '--p': `${bedPct(ht)}%` }}><b>{`${ht} °C`}</b></i>
                    {P.bed === null ? null : <i class={`bed${edge(P.bed)}`} style={{ '--p': `${bedPct(P.bed)}%` }}><b>{t('ht_bed_v', P.bed.toFixed(0))}</b></i>}
                  </div>
                </div>
                <div class="row">
                  <div class="grow">{t('ht_trig_v', f, ht)}</div>
                  <a class="btn sm" href="#device" onClick={e => linkDevSection(e, 'grpHTrig')}>{t('change')}</a>
                </div>
                {noPrinter
                  ? null
                  : (
                    <div class="row">
                      <div class="grow">
                        {h.material.meta === 'unconfirmed'
                          ? <span class="hdim"><Icon i={loaderCircle} spin /> {h.material.name || t('unknown')}</span>
                          : h.material.meta === 'old_relay' || h.material.meta === 'missing' ? <b>{t('hm_old_relay')}</b>
                            : <b>{t('hm_mat_v', h.material.name || t('unknown'), P.tray.kind === 'ams' ? t('hp_tray_ams', (P.tray.ams ?? 0) + 1, (P.tray.slot ?? 0) + 1) : P.tray.kind === 'ext' ? t('hp_tray_ext') : t('hp_tray_none'))}</b>}
                        <small>{h.target.src === 'none' || h.target.eff_c === null ? t('ht_eff_none') : t('ht_eff_v', h.target.eff_c, clsLabel(h.material.cls), h.target.class_c ?? '?', C.heater.target_c)}</small>
                      </div>
                      <a class="btn sm" href="#device" onClick={e => linkDevSection(e, 'grpHMat')}>{t('hm_edit')}</a>
                    </div>
                  )}
              </div>
            </section>
          )
          : null}
      <HeaterGraph />
      <section class="hgrp">
        <h2 id="hfT" tabIndex={-1}>{t('hf_title')}</h2>
        <div class="panel">
          <div class="row">
            <div class="grow">
              {F.used_h === null
                ? <><b>{t('hf_unknown')}</b><small>{t('hf_unknown_p')}</small></>
                : <><span class="hbig">{t('hf_used_v', F.used_h.toFixed(1))}</span><small>{t('hf_left_v', (F.left_h ?? 0).toFixed(1), F.life_h)}</small></>}
            </div>
          </div>
          {F.used_h === null
            ? null
            : <div class={`meter${F.used_h >= F.life_h ? ' warn' : ''}`} role="meter" aria-valuemin={0} aria-valuemax={F.life_h} aria-valuenow={F.used_h} aria-label={t('hf_meter')}><span style={{ width: `${used}%` }} /></div>}
          {F.persist_ok ? null : <p class="msg bad" style={{ padding: '0 16px 8px' }}>{t('hf_persist')}</p>}
          <div class="row">
            <div class="grow">{t('hf_life_v', F.life_h)}</div>
            <a class="btn sm" href="#device" onClick={e => linkDevSection(e, 'grpHFil')}>{t('change')}</a>
          </div>
          <div class="btns">
            <button class="btn sm" type="button" aria-disabled={noReset ? 'true' : undefined} onClick={() => void fReset()}><Icon i={rotateCcw} /><span>{t('hf_reset')}</span></button>
            {reach.value && (h.heater_on || h.blower_on) ? <span class="hint">{t('hf_reset_off_h')}</span> : null}
          </div>
          <Msg l={R.line.filter} />
        </div>
      </section>
      {/* The printer status row: the printer and its link; the Printer page holds the binding, the data path, and the field validity. */}
      <section class="hgrp">
        <div class="panel">
          <StatusRow
            icon={printerIc}
            title={noPrinter ? t('hp_empty_t') : P.name || C.printer.name}
            value={noPrinter ? t('hp_connect') : linkWord(P, P.link, true)}
            tone={noPrinter ? undefined : linkTone(P.link)}
            href="#printer"
          />
        </div>
      </section>
    </section>
  );
}
