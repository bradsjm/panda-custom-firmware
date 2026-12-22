// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Heater page of a heater product, in task order: the notice stack, then the thermostat card (HeaterDial: the chamber ring, the
 * state with its one action, the output chips, and the Off, Auto, On, and Dry keys), then the card of the reported mode (the Auto
 * chain of printer, bed, and material, or Filament drying) and the temperature graph, side by side from 900px, the filter gauge, and, outside Auto, the printer
 * row that opens the Printer page. Turn off is also the header stop (HeaterStop in HeaterBits.tsx). The mode keys change only from
 * the next state document, never from an HTTP answer. Heater build only. */
import type { JSX } from 'preact';
import { useEffect, useState } from 'preact/hooks';
import { lang, t, type Key } from '../i18n';
import { get, saveCfg } from '../api/http';
import type { FaultHistory, HeaterSnap, HeaterState, MatCls } from '../api/types';
import { chevronRight, circleAlert, disc3, fan, flame, info as infoIc, loaderCircle, play, printer as printerIc, rotateCcw, square, thermometer, triangleAlert } from '../icons';
import { linkTone, linkWord } from '../lib/conn';
import { useDraft } from '../lib/draft';
import { chamberTrend, notices, statusKeys, type NoticeId } from '../lib/heater';
import { fmtDur, num, useCommands } from '../lib/power';
import { lastUpdate } from '../lib/format';
import { heaterCfg, heaterState, linkDevSection, otaRun, prefs, reach } from '../store';
import { ask } from '../parts/Confirm';
import { Icon } from '../parts/Icon';
import { Checks, Note } from '../parts/Note';
import { Msg, NumField } from '../parts/Protection';
import { OfflineNote } from '../parts/OfflineNote';
import { SaveLine } from '../parts/SaveLine';
import { StatusRow } from '../parts/StatusRow';
import { toast } from '../parts/Toast';
import { clsLabel, faultBody, faultFix, faultSeen, FaultRestart, faultTitle, spoolName } from '../parts/HeaterBits';
import { HeaterDial, type DialTone } from '../parts/HeaterDial';
import { HeaterGraph, useHeaterHistory } from '../parts/HeaterGraph';

/* The highest bed temperature of the Auto bed temperature scale in °C, the top of the activation range (filter_trig_c and
 * heat_trig_c, 0 to 120). */
const BED_MAX_C = 120;
/* Returns the position of a bed temperature on the Auto bed temperature scale in percent, clamped to the scale. */
const bedPct = (c: number): number => Math.max(0, Math.min(100, (c * 100) / BED_MAX_C));
/* Returns the class that keeps a marker label of the Auto bed temperature scale inside the scale near either end. */
const edge = (c: number): string => (bedPct(c) < 12 ? ' e0' : bedPct(c) > 88 ? ' e1' : '');
/* The printer inhibits that block heating in Auto: the printer step of the Auto chain turns amber with the reason. */
const PRINTER_BLOCKS = ['no_printer', 'link', 'stale', 'reconnect', 'pause', 'error', 'rearm'];
/* The printer inhibits whose reason the card or the Auto chain states, so the Heater page shows no notice for them. */
const STATED = ['link', 'stale', 'reconnect', 'pause', 'error', 'rearm'];

/* Returns the placeholders of a status line key. */
function lineArgs(k: string, S: HeaterState): (string | number)[] {
  /* h: the heater state; P: the printer state. */
  const h = S.heater, P = S.printer;
  switch (k) {
    case 'ht_r_hold_stale': return [lastUpdate(P.age_s, true)];
    case 'ht_r_hold_error': return [P.print_error];
    /* The purge and the cooldown share the filter fan stop line. */
    case 'ht_r_cool': return [fmtDur((h.op === 'purge' ? h.purge_left_s : h.cool_left_s) ?? 0)];
    default: return [];
  }
}

/* Formats the status lines for both the thermostat and its live region. */
function statusLines(S: HeaterState, ...keys: (string | null)[]): string {
  return keys.filter((k): k is string => !!k).map(k => t(k as Key, ...lineArgs(k, S))).join(' ');
}

/* Returns a duration in whole minutes as hours and minutes, or minutes alone under one hour. */
const fmtHm = (s: number): string => {
  /* m: whole minutes, rounded up so that the last minute does not read 0 min. */
  const m = Math.ceil(s / 60);
  return m >= 60 ? t('up_hm', Math.floor(m / 60), m % 60) : t('min', m);
};

/* Returns the state color of the thermostat card. Off stays grey while the filter fan cools the heater; the cooldown shows on the
 * Off key. */
function toneOf(h: HeaterSnap): DialTone {
  if (h.fault.code) return 'bad';
  if (h.mode === 'off' || h.op === 'update' || h.op === 'off') return 'idle';
  if (h.mode === 'dry' && h.op !== 'cooldown') return 'dry';
  if (h.op === 'heating') return 'heat';
  if (h.op === 'hold') return 'hold';
  if (h.op === 'filter' || h.op === 'purge' || h.op === 'cooldown') return 'filt';
  return h.op === 'auto_wait' ? 'auto' : 'idle';
}

/* The Heater page. */
export function Heater(): JSX.Element | null {
  /* S, C: the heater state and settings; R: the command runner. */
  const S = heaterState.value, C = heaterCfg.value;
  const R = useCommands(JSON.stringify(S?.heater.mode ?? null) + (S?.heater.op ?? ''));
  /* hist: the temperature history, shared by the thermostat card and the graph. */
  const hist = useHeaterHistory();
  /* dis: the dismissed notices; ann: the announced status. */
  const [dis, setDis] = useState<ReadonlySet<NoticeId>>(() => {
    /* d: the dismissal times. */
    const d = prefs.get<Record<string, number | string>>('hnote', {});
    return new Set(Object.keys(d).filter(k => (k === 'filter_due' ? Date.now() - Number(d[k]) < 86400000 : k === 'old_relay')) as NoticeId[]);
  });
  const [ann, setAnn] = useState('');
  /* fh: the fault history, which holds the uptime of the active fault, or null before it loads or after a load error. */
  const [fh, setFh] = useState<FaultHistory | null>(null);
  /* dTried: a custom Dry save was tried, so field errors show; dBusy: a save runs; dErr: the save error. */
  const [dTried, setDTried] = useState(false);
  const [dBusy, setDBusy] = useState(false);
  const [dErr, setDErr] = useState('');
  /* The cooldown replaces the operating reason. Resolve the printer inhibit for both the card and the announcement. */
  const cooldownReason = S && S.heater.op === 'cooldown' && S.heater.mode !== 'off' && S.heater.inhibit && PRINTER_BLOCKS.includes(S.heater.inhibit)
    ? statusKeys('hold', S.heater.inhibit, S.printer.link === 'live').line : null;
  /* Announces an operating state and reason that holds for 2 s. */
  useEffect(() => {
    if (!S || !C) return;
    /* k: the status keys; id: the delay. */
    const k = statusKeys(S.heater.op, S.heater.reason, S.printer.link === 'live');
    const reason = statusLines(S, cooldownReason, k.line); /**< Announce the cause before the countdown. */
    const id = setTimeout(() => setAnn(t('ht_announce', t(k.title as Key), reason)), 2000);
    return () => clearTimeout(id);
  }, [S?.heater.op, S?.heater.reason, S?.printer.link, cooldownReason]);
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
  const k = statusKeys(h.op, h.reason, P.link === 'live');
  const noPrinter = C.source === 'none';
  /* drying: the drying timer runs; dryLeft: its seconds left, or null. */
  const drying = h.mode === 'dry' && h.dry.running;
  const dryLeft = drying ? h.dry.left_s : null;
  /* pBlock: the printer blocks heating, so its reason shows: in the printer step of the Auto chain, else in the card line. */
  const pBlock = noPrinter || (!!h.inhibit && PRINTER_BLOCKS.includes(h.inhibit));
  /* The printer reason belongs in the Auto chain, not the fan countdown. */
  const pKey = h.op === 'cooldown' ? cooldownReason : h.mode !== 'off' && pBlock ? k.line : null;
  /* line: the status line text: the printer reason outside Auto, then the state line. In Auto the chain carries the printer
   * reason, so the card keeps only the cooldown line. */
  const line = statusLines(S, h.mode === 'auto' || pKey === k.line ? null : pKey,
    h.mode === 'auto' && pBlock && h.op !== 'cooldown' ? null : k.line, k.line2);
  /* Re-arms a job-specific Auto block. */
  const rearm = (): void => void R.run('act', 'heater_mode', { mode: h.selected, rearm: true });
  /* Dismisses a notice and stores the time. */
  const dismiss = (id: NoticeId): void => {
    setDis(d => new Set([...d, id]));
    prefs.set('hnote', { ...prefs.get('hnote', {}), [id]: id === 'old_relay' ? P.relay_ip : Date.now() });
  };
  /* bound: a printer is bound; N: the notices. */
  const bound = C.source === 'bambu' && !!(C.printer.serial || C.printer.ip);
  /* The card line or the Auto chain states the printer link, pause, and error reasons, so only a refused access code, which needs
   * a new code on the Printer page, shows as a notice. */
  const N = notices({
    fault: h.fault.code, inhibit: STATED.includes(h.inhibit ?? '') ? null : h.inhibit,
    reach: reach.value, ota,
    link: bound && P.link === 'auth_failed' ? P.link : null, oldRelay: P.relay === 'follow' && P.relay_rev !== null && P.relay_rev < 4, filterPersist: h.filter.persist_ok,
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
              {/* Turn off is the header stop on every screen, so the notice holds only the restart of a fault that needs it and the
                * link to the fault details. */}
              <div class="btns">
                <FaultRestart />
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
      case 'link':
        return <Note key={id} tone="bad" icon={circleAlert} title={t('n_code_t')} body={t('n_code_p')}><div class="btns"><a class="btn sm" href="#printer">{t('change')}</a></div></Note>;
      case 'old_relay':
        return (
          <Note key={id} tone="info" icon={infoIc} title={t('hm_old_relay_t', P.relay_ip)} body={t('hm_old_relay_p')}>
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
              <a class="btn sm" href="#device" onClick={e => linkDevSection(e, 'grpHFil')}>{t('hf_reset')}</a>
              <button class="btn sm" type="button" onClick={() => dismiss(id)}>{t('dismiss')}</button>
            </div>
          </Note>
        );
      default:
        return null;
    }
  };
  /* act: the one action of the state: connect a printer or resume heating. */
  const act = (): JSX.Element | null => {
    switch (k.act) {
      case 'connect': return <a class="btn sm" href="#printer">{t('hp_connect')}</a>;
      case 'rearm': return <button class="btn sm" type="button" aria-disabled={off || R.busy.act ? 'true' : undefined} onClick={() => { if (!off && !R.busy.act) rearm(); }}><Icon i={rotateCcw} /><span>{t('ht_rearm')}</span></button>;
      default: return null;
    }
  };
  /* tkey: the state word: Drying while the drying timer runs and nothing holds it, else the operating state. */
  const tkey = drying && (h.op === 'heating' || h.op === 'filter') ? 'ht_op_drying' : k.title;
  /* title: the state word, with the last-known prefix while the device does not answer. */
  const title = (reach.value ? '' : `${t('last_known')} · `) + t(tkey as Key);
  /* f, ht: the filter fan and heating activation temperatures of the bed in °C; w: the end of the waiting range, the lower of the
   * two, because heating also runs the filter fan. */
  const f = C.heater.filter_trig_c, ht = C.heater.heat_trig_c;
  const w = Math.min(f, ht);
  /* near: the two activation ticks sit closer than their labels are wide, so the filter fan label ends at its tick and the heating
   * label starts at its tick, unless a scale end already aligns one. */
  const near = ht > f && bedPct(ht) - bedPct(f) < 14;
  /* M: the active material; spool: the active spool, or "" while no filament is loaded. */
  const M = h.material;
  const spool = spoolName(P.tray);
  /* heatC: the temperature that Auto heats to: the live target while Auto has one from the materials of the job (the lowest of
   * them), else the configured temperature of the active material. */
  const heatC = h.target.src === 'class' && h.target.eff_c !== null ? h.target.eff_c : C.heater.classes[M.cls as MatCls]?.target_c ?? M.cls_target_c;
  /* lock: the filter-only material of this print that keeps Auto from heating, or undefined. */
  const lock = M.job_lock && M.heat ? M.job.find(c => !C.heater.classes[c]?.heat) : undefined;
  /* heats: Auto heats for the active material. */
  const heats = M.heat && !M.job_lock && M.meta !== 'old_relay' && M.meta !== 'missing' && !!M.name;
  /* pLine: the printer step line: the reason while the printer blocks heating, else the print state and progress. */
  const pLine = noPrinter ? t('ht_r_no_printer')
    : pKey ? t(pKey as Key, ...lineArgs(pKey, S))
      : P.link !== 'live' ? linkWord(P, P.link, true)
        : P.error ? t('ph_attention')
          : P.phase === 'printing' && P.progress !== null ? t('hp_printing_v', P.progress) : t(`ph_${P.phase}` as Key);
  /* Stops drying after the confirm. */
  const dryStop = async (): Promise<void> => {
    if (await ask(t('hd_stop_t'), [t('hd_stop_p', fmtHm(h.dry.left_s ?? 0))], t('hd_stop'), true)) void R.run('dry', 'drying_stop');
  };
  /* Sends a mode. Leaving Dry while the drying timer runs discards the time left, so it asks first. */
  const setMode = async (m: string): Promise<void> => {
    if (drying && m !== 'dry' && !(await ask(t('hd_stop_t'), [t('hd_stop_p', fmtHm(h.dry.left_s ?? 0))], t('hd_stop'), true))) return;
    void R.run('mode', 'heater_mode', { mode: m });
  };
  /* F: the filter state; left: the hours left inside the filter life, or null while unknown. */
  const F = h.filter;
  const left = F.left_h === null ? null : Math.max(0, Math.min(F.life_h, F.left_h));
  /* dDr: the draft of the custom Dry values as text; dv: the shown values; dc, dh: the parsed values, null when out of range. */
  const dDr = useDraft('hdry', { c: String(C.heater.dry.custom_c), h: String(C.heater.dry.custom_h) });
  const dv = dDr.d;
  const dc = num(dv.c, 40, 60), dh = num(dv.h, 1, 99);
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
      dDr.reset();
      setDTried(false);
    } catch (e) {
      setDErr((e as Error).message);
    }
    setDBusy(false);
  };
  /* presets: the Dry presets: id, name, temperature, and hours. */
  const presets = [['pla', 'PLA', 55, 12], ['petg', 'PETG', 60, 12], ['custom', t('hd_custom'), C.heater.dry.custom_c, C.heater.dry.custom_h]] as const;
  /* ends: the local clock time when drying ends. */
  const ends = dryLeft === null ? '' : new Date(Date.now() + dryLeft * 1000).toLocaleTimeString(lang.value, { hour: 'numeric', minute: '2-digit' });
  return (
    <section class="screen" data-screen="heater" aria-labelledby="h-heater">
      <h1 id="h-heater" class="vh">{t('nav_heater')}</h1>
      {N.show.map(note)}
      {N.more ? <p class="hint" style={{ 'margin-bottom': '16px' }}>{t('ht_more', N.more)}</p> : null}
      <div class="console">
        <HeaterDial h={h} C={C} title={title} tone={toneOf(h)} trend={reach.value ? chamberTrend(hist, h) : null} off={off} fault={!!h.fault.code} busy={!!R.busy.mode} onMode={m => void setMode(m)}>
          {line ? <p class="hln" id="htLine">{line}</p> : null}
          {/* The target of the knob. On edits its target in the stepper, and Off has none. */}
          {(h.mode === 'auto' || h.mode === 'dry') && h.target.eff_c !== null ? <p class="htgt">{t('hg_tg')} <b>{`${h.target.eff_c} °C`}</b></p> : null}
          {dryLeft !== null
            ? (
              <div class="hdry">
                <b>{fmtHm(dryLeft)}</b>
                {h.dry.total_s
                  ? <div class="meter" role="meter" aria-label={t('hd_progress')} aria-valuemin={0} aria-valuemax={h.dry.total_s} aria-valuenow={h.dry.total_s - dryLeft}><span style={{ width: `${(100 * (h.dry.total_s - dryLeft)) / h.dry.total_s}%` }} /></div>
                  : null}
                <p class="hln">{t('hd_ends_v', ends)}</p>
              </div>
            )
            : null}
          {act()}
          <Msg l={R.line.mode} />
          <Msg l={R.line.act} />
        </HeaterDial>
      </div>
      <div class="vh" aria-live="polite">{ann}</div>
      {/* The wrapper stays in every mode, so a mode change keeps the graph with its zoom and its open Details. */}
      <div class={h.mode === 'auto' || h.mode === 'dry' ? 'hcols hwork' : undefined}>
        {h.mode === 'dry'
          ? (
            <section class="hgrp">
              <h2>{t('hm_dry_h')}</h2>
              <div class="panel">
                <div class="htiles" role="group" aria-label={t('hm_dry_h')}>
                  {presets.map(([id, name, c, hr]) => (
                    <button key={id} type="button" class="htile" aria-pressed={C.heater.dry.preset === id} disabled={h.dry.running || off}
                      onClick={() => { saveCfg({ heater: { dry: { preset: id } } }).catch(e => toast((e as Error).message)); }}>
                      <Icon i={disc3} /><b>{name}</b><small>{t('hd_preset_v', c, hr)}</small>
                    </button>
                  ))}
                </div>
                {C.heater.dry.preset === 'custom' && !h.dry.running
                  ? (
                    <>
                      <div class="pwgrid">
                        <NumField id="hdC" label={t('hd_c_l')} value={dv.c} on={c => dDr.set({ c })} err={dTried && dc === null ? t('err_int', 40, 60) : ''} />
                        <NumField id="hdH" label={t('hd_h_l')} value={dv.h} on={v => dDr.set({ h: v })} err={dTried && dh === null ? t('err_int', 1, 99) : ''} />
                      </div>
                      <SaveLine id="hdry" changed={dDr.dirty} moved={dDr.moved} busy={dBusy} disabled={!reach.value} onSave={() => void dSave()} onDiscard={() => { dDr.reset(); setDTried(false); setDErr(''); }}>
                        {dErr ? <span class="msg bad" role="alert">{dErr}</span> : null}
                      </SaveLine>
                    </>
                  )
                  : null}
                <div class="btns">
                  {h.dry.running
                    ? <button class="btn" type="button" disabled={off} onClick={() => void dryStop()}><Icon i={square} /><span>{t('hd_stop')}</span></button>
                    : <button class="btn primary" type="button" disabled={off || R.busy.dry || (C.heater.dry.preset === 'custom' && dDr.dirty)} onClick={() => void R.run('dry', 'drying_start')}><Icon i={play} /><span>{t('hd_start')}</span></button>}
                  <span class="hint">{t('hd_timer_h')}</span>
                </div>
                <Msg l={R.line.dry} />
              </div>
            </section>
          )
          : h.mode === 'auto'
            ? (
              <section class="hgrp">
                <h2>{t('hm_auto_h')}</h2>
                {/* The Auto chain: the printer, the bed, and the material, each step with what it needs for heat. The printer step
                  * turns amber with the reason while the printer blocks heating, and the later steps lose their color. */}
                <ol class="panel hchain" data-block={pBlock ? '' : undefined}>
                  <li data-warn={pBlock ? '' : undefined}>
                    <span class="hnd"><Icon i={pBlock ? triangleAlert : printerIc} /></span>
                    <div class="grow">
                      <small>{t('nav_printer')}</small>
                      <b>{noPrinter ? t('hp_empty_t') : P.name || C.printer.name}</b>
                      <small>{pLine}</small>
                    </div>
                    <a class="hgo" href="#printer" aria-label={t('nav_printer')}><Icon i={chevronRight} /></a>
                  </li>
                  <li class="hstep">
                    <span class="hnd" data-k={P.bed !== null && P.bed > ht ? 'heat' : P.bed !== null && P.bed > f ? 'air' : undefined}><Icon i={thermometer} /></span>
                    <div class="grow">
                      <small>{t('ht_bed_l')}</small>
                      {/* The bed temperature scale: each range names what Auto does in it, each activation temperature sits over its
                        * boundary, and the bed reading points up from under the bar. The sentence under it states the same for
                        * screen readers. */}
                      <div class="hrule" aria-hidden="true">
                        {w > 0 ? <span style={{ left: 0, width: `${bedPct(w)}%` }}>{t('ht_op_wait')}</span> : null}
                        {ht > f ? <span class="sf" style={{ left: `${bedPct(f)}%`, width: `${bedPct(ht) - bedPct(f)}%` }}>{t('ht_op_filter')}</span> : null}
                        {ht < BED_MAX_C ? <span class="sh" style={{ left: `${bedPct(ht)}%`, right: 0 }}>{t('ht_op_heat')}</span> : null}
                        {f < ht ? <i class={edge(f) || (near ? ' e1' : '')} style={{ '--p': `${bedPct(f)}%` }}><b>{`${f} °C`}</b></i> : null}
                        <i class={edge(ht) || (near ? ' e0' : '')} style={{ '--p': `${bedPct(ht)}%` }}><b>{`${ht} °C`}</b></i>
                        {P.bed === null ? null : <i class={`bed${edge(P.bed)}`} style={{ '--p': `${bedPct(P.bed)}%` }}><b>{`${P.bed.toFixed(0)} °C`}</b></i>}
                      </div>
                      {/* Below 360px the ranges are too narrow for their names, so this key names them in the same order. */}
                      <div class="hzone" aria-hidden="true">
                        {w > 0 ? <span><i />{t('ht_op_wait')}</span> : null}
                        {ht > f ? <span><i class="sf" />{t('ht_op_filter')}</span> : null}
                        {ht < BED_MAX_C ? <span><i class="sh" />{t('ht_op_heat')}</span> : null}
                      </div>
                      <p class="vh">{t('ht_trig_v', f, ht)}{P.bed === null ? '' : ` ${t('ht_bed_v', P.bed.toFixed(0))}.`}</p>
                    </div>
                    <a class="hgo" href="#device" aria-label={t('ht_auto_set')} onClick={e => linkDevSection(e, 'grpHTrig')}><Icon i={chevronRight} /></a>
                  </li>
                  <li>
                    <span class="hnd" data-k={heats ? 'heat' : 'air'}><Icon i={disc3} /></span>
                    <div class="grow">
                      <small>{t('hm_mat_l')}</small>
                      {M.meta === 'unconfirmed'
                        ? <><b class="hdim"><Icon i={loaderCircle} spin /> {M.name || t('hm_unknown')}</b><small>{t('hm_unconfirmed')}</small></>
                        : M.meta === 'old_relay' || M.meta === 'missing'
                          ? <><b>{t('hm_unknown')}</b><small>{spool}</small></>
                          : <><b>{M.name || (spool ? t('hm_unknown') : t('hp_spool_none'))}</b><small>{lock ? t('hm_job_off', clsLabel(lock)) : spool}</small></>}
                    </div>
                    <span class="hdec" data-k={heats ? 'heat' : 'air'}><Icon i={heats ? flame : fan} />{heats ? `${heatC} °C` : t('hm_filter_only')}</span>
                    <a class="hgo" href="#device" aria-label={t('hm_edit')} onClick={e => linkDevSection(e, 'grpHMat')}><Icon i={chevronRight} /></a>
                  </li>
                </ol>
              </section>
            )
            : null}
        <HeaterGraph hist={hist} />
      </div>
      {/* The filter gauge shows the life left; Settings holds the filter life and the usage reset. */}
      <section class="hgrp">
        <div class="panel">
          <a class="row hfrow" id="hfT" href="#device" onClick={e => linkDevSection(e, 'grpHFil')}>
            <div class="grow">
              <small>{t('hf_title')}</small>
              <b class={F.due ? 'hfdue' : undefined}>{F.due ? <Icon i={triangleAlert} /> : null}{F.due ? t('hf_due_s') : left === null ? t('hf_unknown') : t('hf_left_v', left.toFixed(0), F.life_h)}</b>
              {left === null || F.life_h <= 0
                ? null
                : <div class={`meter${F.due ? ' warn' : ''}`} role="meter" aria-valuemin={0} aria-valuemax={F.life_h} aria-valuenow={left} aria-valuetext={t('hf_left_v', left.toFixed(0), F.life_h)} aria-label={t('hf_meter')}><span style={{ width: `${(left * 100) / F.life_h}%` }} /></div>}
            </div>
            <Icon i={chevronRight} />
          </a>
        </div>
      </section>
      {/* The printer status row outside Auto, where the Auto chain shows the printer: the Printer page holds the binding, the data
        * path, and the field validity. */}
      {h.mode === 'auto'
        ? null
        : (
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
        )}
    </section>
  );
}
