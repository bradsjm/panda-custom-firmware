// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Heater page of a heater product (UI contract 2.1): the notice stack, the panel housing with the Auto, On, Dry, and Power keys,
 * the status panel, the mode group, the temperature graph, the filter, and the active material. Keys change only from the next state
 * document, never from an HTTP answer. Heater build only. */
import type { JSX } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import { t, type Key } from '../i18n';
import { get, saveCfg } from '../api/http';
import type { FaultHistory, HeaterSettings, HeaterSnap, HeaterState } from '../api/types';
import { circleAlert, info as infoIc, loaderCircle, play, rotateCcw, square, triangleAlert } from '../icons';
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
import { toast } from '../parts/Toast';
import { clsLabel, faultBody, faultSeen, faultTitle, fmtC, modeName, PrinterDataRow } from '../parts/HeaterBits';
import { HeaterGraph } from '../parts/HeaterGraph';
import { Seg } from '../parts/Seg';

/* The mode keys in physical order (amendment U16), with their LED color. */
const KEYS = [['auto', 'hm_auto', '#3DDC84'], ['on', 'hm_on', '#FFD43B'], ['dry', 'hm_dry', '#4DABF7']] as const;
/* The chamber scale of the hero in °C: the lowest shown value, and the highest target (breath_board.h BREATH_TARGET_MAX_C). */
const SCALE_MIN_C = 15, SCALE_MAX_C = 60;
/* Returns the position of a temperature on the chamber scale in percent, clamped to the scale. */
const scalePct = (c: number): number => Math.max(0, Math.min(100, ((c - SCALE_MIN_C) * 100) / (SCALE_MAX_C - SCALE_MIN_C)));

/* Returns the placeholders of a status line key. */
function lineArgs(k: string, S: HeaterState, C: HeaterSettings): (string | number)[] {
  /* h: the heater state; P: the printer state. */
  const h = S.heater, P = S.printer;
  /* bed: the bed reading. */
  const bed = P.bed === null ? '?' : P.bed.toFixed(0);
  switch (k) {
    case 'ht_r_off': return [modeName(h.selected)];
    case 'ht_r_idle': return [C.heater.filter_trig_c];
    case 'ht_r_bed_low': return [bed, C.heater.filter_trig_c];
    case 'ht_r_below_heat': return [bed, C.heater.heat_trig_c];
    case 'ht_r_material_off': case 'ht_r_job_lock': return [clsLabel(h.material.cls)];
    case 'ht_r_old_relay': return [P.relay_ip];
    case 'ht_r_hold_stale': return [fmtAgo(P.age_s)];
    case 'ht_r_purge': return [fmtDur(h.purge_left_s ?? 0)];
    case 'ht_r_fault': return [faultTitle(h.fault.code ?? '')];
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
  /* S, C: the heater state and settings; C2: the command runner. */
  const S = heaterState.value, C = heaterCfg.value;
  const R = useCommands(JSON.stringify(S?.heater.mode ?? null) + (S?.heater.op ?? ''));
  /* tgt: the typed target; tgtSt: the target save status; dis: the dismissed notices; ann: the announced status. */
  const [tgt, setTgt] = useState('');
  const [tgtSt, setTgtSt] = useState<'' | 'saving' | 'saved' | 'bad'>('');
  const [tgtErr, setTgtErr] = useState('');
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
  /* timer: the target save delay; boot: the last seen boot id and mode. */
  const timer = useRef(0);
  const boot = useRef<{ id: number; mode: string } | null>(null);
  useEffect(() => {
    if (C && tgtSt !== 'saving' && !timer.current) setTgt(String(C.heater.target_c));
  }, [C?.heater.target_c]);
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
  /* Presses a mode key. A pressed key sends nothing. */
  const press = (m: 'auto' | 'on' | 'dry'): void => {
    if (off || R.busy.mode || h.mode === m) return;
    void R.run('mode', 'heater_mode', { mode: m });
  };
  /* Presses Power. */
  const power = (): void => {
    if (off || R.busy.mode) return;
    void R.run('mode', 'heater_enable', { on: h.mode === 'off' });
  };
  /* Re-arms a job-specific Auto block. */
  const rearm = (): void => void R.run('act', 'heater_mode', { mode: h.selected, rearm: true });
  /* Saves the target 800 ms after the last change. */
  const setTarget = (v: string): void => {
    setTgt(v);
    clearTimeout(timer.current);
    timer.current = 0;
    /* n: the parsed target. */
    const n = num(v, 0, 60);
    if (n === null) {
      setTgtErr(t('err_int', 0, 60));
      return;
    }
    setTgtErr('');
    timer.current = window.setTimeout(async () => {
      timer.current = 0;
      setTgtSt('saving');
      try {
        await saveCfg({ heater: { target_c: n } });
        setTgtSt('saved');
        setTimeout(() => setTgtSt(s => (s === 'saved' ? '' : s)), 2000);
      } catch (e) {
        setTgtSt('bad');
        toast((e as Error).message);
      }
    }, 800);
  };
  /* step: the current typed target as a number. */
  const step = num(tgt, 0, 60) ?? C.heater.target_c;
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
            <Note tone="bad" icon={circleAlert} title={faultTitle(h.fault.code ?? '')} body={fb.body}>
              <p class="hint">{faultSeen(h.fault, fh)}</p>
              {fb.checks.length ? <Checks items={fb.checks} /> : null}
              <div class="btns">
                <button class="btn sm" type="button" aria-disabled={off || R.busy.off ? 'true' : undefined}
                  onClick={() => { if (!off && !R.busy.off) void R.run('off', 'heater_enable', { on: false }); }}>{t('hx_turn_off')}</button>
                <a class="btn sm" href="#device" onClick={e => linkDevSection(e, 'grpHFlt')}>{t('hx_go_clear')}</a>
              </div>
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
      case 'off': return <button class="btn sm" type="button" aria-disabled={off || R.busy.off ? 'true' : undefined} onClick={() => { if (!off && !R.busy.off) void R.run('off', 'heater_enable', { on: false }); }}>{t('hx_turn_off')}</button>;
      default: return null;
    }
  };
  /* tf: the Time fact; ctx: the context line. */
  const tf = timeFact(h);
  /* tray: the active printer tray, or "" without one; ctx: the context line, the mode and the material, then the tray. */
  const tray = P.tray.kind === 'ams' ? t('hp_tray_ams', (P.tray.ams ?? 0) + 1, (P.tray.slot ?? 0) + 1) : P.tray.kind === 'ext' ? t('hp_tray_ext') : '';
  const mctx = h.mode === 'off' ? t('ht_ctx', modeName(h.selected)) : h.mode === 'auto' && h.material.name ? `${modeName(h.mode)} · ${clsLabel(h.material.cls)}` : modeName(h.mode);
  const ctx = tray ? `${mctx} · ${tray}` : mctx;
  /* chOk: true while the chamber reading is valid, so the scale can place it. */
  const chOk = h.chamber.valid && h.chamber.c !== null;
  /* dryLeft: the elapsed share of a running drying timer. */
  const dryPct = h.dry.running && h.dry.total_s ? Math.round(((h.dry.total_s - (h.dry.left_s ?? 0)) * 100) / h.dry.total_s) : 0;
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
    <section class="screen" data-screen="heater" hidden={screen.value !== 'heater'}>
      <h1 class="vh">{t('nav_heater')}</h1>
      {N.show.map(note)}
      {N.more ? <p class="hint" style={{ 'margin-bottom': '16px' }}>{t('ht_more', N.more)}</p> : null}
      {/* The console: the drawn panel keys docked on the hero, as one object. The mode result line sits right under the keys. */}
      <div class="console">
        <div class="hhous">
          <span class="vh" id="hmL">{t('hm_group')}</span>
          <div role="group" aria-labelledby="hmL">
            {KEYS.map(([m, lbl, c]) => (
              <button key={m} type="button" class="hkey" aria-pressed={h.mode === m} aria-disabled={off || R.busy.mode ? 'true' : undefined} aria-busy={R.busy.mode ? 'true' : undefined} onClick={() => press(m)}>
                <i class="led" aria-hidden="true" data-l={h.leds[m]} style={{ '--c': c }} /><span>{t(lbl)}</span>
              </button>
            ))}
          </div>
          <button type="button" class="hkey" aria-pressed={h.mode !== 'off'} aria-disabled={off || R.busy.mode ? 'true' : undefined} aria-busy={R.busy.mode ? 'true' : undefined} onClick={power}>
            <i class="led" aria-hidden="true" data-l={h.leds.power} style={{ '--c': '#FF5A4F' }} /><span>{t('hm_power')}</span>
          </button>
        </div>
        <div class="panel hero">
          <div class="hmsg"><Msg l={R.line.mode} /></div>
          <p class="file">{ctx}</p>
          <div class="hero-row">
            <h2>{reach.value ? '' : `${t('last_known')} · `}{t(k.title as Key)}</h2>
            <span class="pct" aria-describedby="htLine">{chOk ? <>{h.chamber.c!.toFixed(1)}<small>°C</small></> : t('unavail')}</span>
          </div>
          <div class="hline" id="htLine">
            {line}
            {act() ? <div>{act()}</div> : null}
            <Msg l={R.line.act} />
          </div>
          {/* The chamber scale from 15 to 60 °C repeats the readout and the target for the eye only: a --heat fill while the heater
            * runs, and a tick at the target. */}
          {chOk
            ? (
              <div class="hscale" aria-hidden="true">
                <span data-on={h.heater_on ? '' : undefined} style={{ '--p': `${scalePct(h.chamber.c!)}%` }} />
                {h.target.eff_c === null ? null : <i style={{ left: `${scalePct(h.target.eff_c)}%` }} />}
              </div>
            )
            : null}
          <span class="htgt">{h.target.eff_c === null ? t('ht_tg_none') : t('target', h.target.eff_c)}</span>
          <dl class="facts">
            <div><dt>{t('ht_f_el')}</dt><dd>{h.element.valid ? fmtC(h.element.c) : t('unavail')}</dd></div>
            <div><dt>{t('ht_f_heat')}</dt><dd><i class="fdot" data-k="heat" data-on={h.heater_on ? '' : undefined} />{t(h.heater_on ? 'on' : 'off')}</dd></div>
            <div><dt>{t('ht_f_air')}</dt><dd><i class="fdot" data-k="air" data-on={h.blower_on ? '' : undefined} />{t(h.blower_on ? 'on' : 'off')}</dd></div>
            {tf ? <div><dt>{t(tf[0])}</dt><dd>{tf[1]}</dd></div> : null}
          </dl>
          <PrinterDataRow S={S} cls="connrow" />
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
              {h.dry.running && h.dry.left_s !== null
                ? (
                  <div class="row">
                    <div class="grow">
                      <b>{t('hd_left_v', fmtDur(h.dry.left_s))}</b>
                      <div class="track" role="progressbar" aria-valuemin={0} aria-valuemax={100} aria-valuenow={dryPct} aria-label={t('hm_dry_h')} style={{ '--p': `${dryPct}%`, 'margin-top': '8px' }}><span /></div>
                    </div>
                  </div>
                )
                : null}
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
        : (
          <section class="hgrp">
            <h2>{t(h.selected === 'on' ? 'hm_on_h' : 'hm_auto_h')}</h2>
            <div class="panel">
              <div class="field">
                <label class="lbl" for="htTgt">{t(h.selected === 'on' ? 'ht_target_l' : 'ht_cap_l')}</label>
                <div class="hstep">
                  <span class="stepper">
                    <button type="button" aria-label={t('ht_dec')} disabled={off || step <= 0} onClick={() => setTarget(String(step - 1))}>−</button>
                    <input id="htTgt" type="number" inputMode="numeric" min={0} max={60} step={1} value={tgt} disabled={off}
                      aria-describedby="htTgtH htTgtE" onInput={e => setTarget(e.currentTarget.value)} />
                    <button type="button" aria-label={t('ht_inc')} disabled={off || step >= 60} onClick={() => setTarget(String(step + 1))}>+</button>
                  </span>
                  <span class="msg" role="status">{tgtSt === 'saving' ? t('saving') : tgtSt === 'saved' ? t('saved') : tgtSt === 'bad' ? t('ht_not_saved') : ''}</span>
                </div>
                <span class="msg bad" id="htTgtE">{tgtErr}</span>
                <span class="hint" id="htTgtH">{t(h.selected === 'on' ? 'ht_target_h' : 'ht_cap_h')}</span>
              </div>
              {h.selected === 'auto'
                ? (
                  <>
                    <div class="row"><div class="grow">{h.target.src === 'none' || h.target.eff_c === null ? t('ht_eff_none') : t('ht_eff_v', h.target.eff_c, clsLabel(h.material.cls), h.target.class_c ?? '?', C.heater.target_c)}</div></div>
                    <div class="row">
                      <div class="grow">{t('ht_trig_v', C.heater.filter_trig_c, C.heater.heat_trig_c)}</div>
                      <a class="btn sm" href="#device" onClick={e => linkDevSection(e, 'grpHTrig')}>{t('change')}</a>
                    </div>
                  </>
                )
                : null}
            </div>
          </section>
        )}
      <HeaterGraph />
      <div class="hcols">
        <section class="hgrp">
          <h2 id="hfT" tabIndex={-1}>{t('hf_title')}</h2>
          <div class="panel">
            {F.due ? <div style={{ padding: '12px 16px 0' }}><Note tone="warn" icon={triangleAlert} title={t('hf_due_t')} body={t('hf_due_p', (F.used_h ?? 0).toFixed(1), F.life_h)} /></div> : null}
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
        {h.selected === 'auto' && !noPrinter
          ? (
            <section class="hgrp">
              <h2>{t('hm_mat_l')}</h2>
              <div class="panel">
                <div class="row">
                  <div class="grow"><small>{t('hm_mat_l')}</small>
                    {h.material.meta === 'unconfirmed'
                      ? <span class="hdim"><Icon i={loaderCircle} spin /> {h.material.name || t('unknown')}</span>
                      : h.material.meta === 'old_relay' || h.material.meta === 'missing' ? <b>{t('hm_old_relay')}</b>
                        : <b>{t('hm_mat_v', h.material.name || t('unknown'), P.tray.kind === 'ams' ? t('hp_tray_ams', (P.tray.ams ?? 0) + 1, (P.tray.slot ?? 0) + 1) : P.tray.kind === 'ext' ? t('hp_tray_ext') : t('hp_tray_none'))}</b>}
                  </div>
                </div>
                <div class="row">
                  <div class="grow"><small>{t('hm_cls_l')}</small>
                    <b>{h.material.meta === 'unconfirmed' ? t('hm_unconfirmed') : h.material.meta === 'unknown' ? t('hm_cls_unknown')
                      : h.material.heat ? t('hm_cls_heat', clsLabel(h.material.cls), h.material.cls_target_c) : t('hm_cls_filter', clsLabel(h.material.cls))}</b>
                  </div>
                </div>
                {h.material.job.length >= 2
                  ? <div class="row"><div class="grow"><small>{t('hm_job_l')}</small><b>{h.material.job.map(clsLabel).join(', ')}</b><small>{t('hm_job_h')}</small></div></div>
                  : null}
                <div class="row">
                  <div class="grow"><small>{t('hm_src_l')}</small><b>{P.relay === 'follow' && P.relay_ip ? t('hm_src_relay', P.relay_ip) : t('hm_src_direct')}</b></div>
                  <a class="btn sm" href="#device" onClick={e => linkDevSection(e, 'grpHMat')}>{t('hm_edit')}</a>
                </div>
              </div>
            </section>
          )
          : null}
      </div>
    </section>
  );
}
