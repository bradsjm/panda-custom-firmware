// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Printer page of a heater product (UI contract 2.2): the link notice, the Printer data row, the print facts, the active
 * material with the job material classes, the per-field data validity (one closed line while every field is current, else a row per
 * field), and the printer binding with Change and Disconnect. Heater build only. */
import type { JSX } from 'preact';
import { signal } from '@preact/signals';
import { useEffect, useState } from 'preact/hooks';
import { t, type Key } from '../i18n';
import { saveCfg } from '../api/http';
import { circleAlert, info as infoIc, loaderCircle, printer as printerIc, triangleAlert } from '../icons';
import { fmtAgo, lastUpdate, modelName } from '../lib/format';
import { heaterCfg, heaterState, reach } from '../store';
import { ask } from '../parts/Confirm';
import { Icon } from '../parts/Icon';
import { Note } from '../parts/Note';
import { toast } from '../parts/Toast';
import { clsLabel, PrinterDataRow, spoolName } from '../parts/HeaterBits';
import { PrinterBind, resetBind } from '../parts/PrinterBind';

/* The validity rows: field member and name key. */
const FIELDS = [['phase', 'hp_v_phase'], ['bed', 'hp_v_bed'], ['tray', 'hp_v_spool'], ['material', 'hp_v_mat']] as const;

/* True while the bind form is open: always while no printer is bound, and after Change printer. A live link closes it. It lives in
 * the module, so an open form survives a page change. */
const chgOpen = signal(false);

/* The Printer page. */
export function HeaterPrinter(): JSX.Element | null {
  /* S, C: the heater state and settings; chg: the bind form is open. */
  const S = heaterState.value, C = heaterCfg.value;
  const chg = chgOpen.value;
  /* vOpen: the user opened the validity rows of current data, so new states keep them open. */
  const [vOpen, setVOpen] = useState(false);
  /* Sets the bind form open or closed. */
  const setChg = (v: boolean): void => {
    chgOpen.value = v;
  };
  /* Opens the form while no printer is bound, so the first bind keeps its form, wait, and result after the save binds the printer. */
  useEffect(() => {
    if (C?.source === 'none') setChg(true);
  }, [C?.source]);
  if (!S || !C) return null;
  /* P: the printer state; none: no printer source; bound: a printer is bound. */
  const P = S.printer, h = S.heater;
  const none = C.source === 'none';
  /* Disconnects the printer after the confirm. */
  const disc = async (): Promise<void> => {
    if (!await ask(t('hp_disc_t'), [t('hp_disc_p')], t('hp_disconnect'), true)) return;
    /* The bind form that opens without a printer starts empty, with a new search. */
    resetBind();
    saveCfg({ printer: { source: 'none' } }).catch(e => toast((e as Error).message));
  };
  /* note: the link notice of a bound printer. */
  const note = none ? null
    : P.link === 'auth_failed' ? <Note tone="bad" icon={circleAlert} title={t('n_code_t')} body={t('n_code_p')} />
    : P.link === 'offline' ? <Note tone="warn" icon={triangleAlert} title={t('n_off_t', P.name)} body={t('n_off_p', lastUpdate(P.age_s, true))} />
    : P.link === 'stale' ? <Note tone="warn" icon={triangleAlert} title={t('hp_n_stale_t')} body={t('hp_n_stale_p', lastUpdate(P.age_s, true))} />
    : P.link === 'connecting' || P.link === 'waiting' ? <Note tone="info" icon={loaderCircle} title={t('n_conn', P.name)} />
    : P.phase === 'paused' ? <Note tone="info" icon={infoIc} title={t('hp_n_pause_t')} />
    : P.error ? <Note tone="warn" icon={triangleAlert} title={t('hp_n_err_t')} body={t('hp_n_err_p', P.print_error)} />
    : null;
  /* phase: the shown print state; stage: the printer's own stage text, which is always English, or '' when it repeats the print state
   * in either language or the file name. */
  const phase = t(P.error ? 'ph_attention' : (`ph_${P.phase}` as Key));
  const raw = (P.stage_text ?? '').trim();
  const stage = [phase, P.phase, (P.job ?? '').trim()].some(x => x.toLowerCase() === raw.toLowerCase()) ? '' : raw;
  /* current: every validity field is fresh on a live link; rows: one row per field with its age or its problem. */
  const current = reach.value && P.link === 'live' && FIELDS.every(([f]) => P.fields[f].state === 'fresh');
  const rows = FIELDS.map(([f, k]) => {
    /* v: the field validity. */
    const v = P.fields[f];
    return (
      <div class="row" key={f}>
        <div class="grow">{t(k)}</div>
        <span class={`val${v.state === 'stale' ? ' warnt' : v.state === 'missing' ? ' hdim' : ''}`}>
          {v.state === 'fresh' ? fmtAgo(v.age_s) : v.state === 'stale' ? t('hp_stale', fmtAgo(v.age_s)) : v.state === 'missing' ? t('hp_missing') : <><Icon i={loaderCircle} spin /> {t('hm_unconfirmed')}</>}
        </span>
      </div>
    );
  });
  /* Temp: a reading with its target. */
  const temp = (v: number | null, tg: number | null): JSX.Element => <>{v === null ? t('unavail') : `${v.toFixed(0)} °C`}{tg ? <span>{t('target', tg)}</span> : null}</>;
  return (
    <section class="screen" data-screen="printer" aria-labelledby="h-printer">
      <h1 id="h-printer" class="hph">{t('nav_printer')}</h1>
      {note}
      {none
        ? null
        : (
          <>
            <div class="panel">
              <PrinterDataRow S={S} />
              <div class="row">
                <span class={`dot ${P.link === 'live' ? 'ok' : P.link === 'offline' || P.link === 'auth_failed' ? 'bad' : 'warn'}`} />
                <div class="grow"><b>{P.name || C.printer.name}</b><small>{[modelName(P.model || C.printer.model), t(`l_${P.link}` as Key)].filter(Boolean).join(' · ')}</small></div>
              </div>
              {P.job ? <div class="row"><div class="grow"><small>{t('hp_file')}</small><b class="hjob">{P.job}</b></div></div> : null}
            </div>
            <div class="panel hero" style={{ 'margin-top': '16px' }}>
              <h2 class="hph2">{t('hp_g_print')}</h2>
              <dl class="facts">
                <div><dt>{t('hp_v_phase')}</dt><dd>{phase}{stage ? <span>{stage}</span> : null}</dd></div>
                <div><dt>{t('bed')}</dt><dd>{temp(P.bed, P.bed_target)}</dd></div>
                <div><dt>{t('nozzle')}</dt><dd>{temp(P.nozzle, P.nozzle_target)}</dd></div>
                {P.chamber === null ? null : <div><dt>{t('hp_cmp_l')}</dt><dd>{`${P.chamber.toFixed(0)} °C`}<span>{t('hp_cmp_v', h.chamber.c === null ? '?' : h.chamber.c.toFixed(1))}</span></dd></div>}
              </dl>
              {P.chamber === null ? null : <p class="hint" style={{ 'margin-top': '12px' }}>{t('hp_cmp_h')}</p>}
            </div>
            <div class="panel" style={{ 'margin-top': '16px' }}>
              <div class="row"><div class="grow">{t('hp_v_spool')}</div><span class="val">{spoolName(P.tray) || t('hp_spool_none')}</span></div>
              <div class="row"><div class="grow">{t('hm_mat_l')}</div><span class="val">{P.material || t('unknown')}</span></div>
              <div class="row"><div class="grow">{t('hm_cls_l')}</div><span class="val">{h.material.heat ? t('hm_cls_heat', clsLabel(h.material.cls), h.material.cls_target_c) : t('hm_cls_filter', clsLabel(h.material.cls))}</span></div>
              {/* A job with two or more material classes uses the lowest temperature; the Heater page shows the result only. */}
              {h.material.job.length >= 2
                ? <div class="row"><div class="grow">{t('hm_job_l')}<small>{t('hm_job_h')}</small></div><span class="val">{h.material.job.map(clsLabel).join(', ')}</span></div>
                : null}
            </div>
            <h2 class="hsec">{t('hp_g_valid')}</h2>
            <div class="panel">
              {current
                ? <details class="hgd hvd" open={vOpen} onToggle={e => setVOpen(e.currentTarget.open)}><summary>{t('hp_current')}</summary>{rows}</details>
                : rows}
            </div>
            <p class="hint" style={{ margin: '8px 0 0' }}>{t('hp_valid_h')}</p>
          </>
        )}
      <h2 class="hsec" id="hpBindH" tabIndex={-1}>{t('hp_g_bind')}</h2>
      {none
        ? (
          <div class="panel" style={{ 'margin-bottom': '16px' }}>
            <div class="row"><Icon i={printerIc} /><div class="grow"><b>{t('hp_empty_t')}</b><small>{t('hp_empty_p')}</small></div></div>
          </div>
        )
        : (
          <div class="panel" style={{ 'margin-bottom': '16px' }}>
            <div class="row">
              <div class="grow"><b>{C.printer.name || P.name}</b><small>{modelName(C.printer.model)} · <span class="mono">{C.printer.serial}</span></small></div>
            </div>
            <div class="btns">
              {/* One button opens and closes the form, so the focus stays on it; opening moves the focus to the form heading. */}
              <button class="btn sm" type="button" id="hpChg" aria-expanded={chg} onClick={() => {
                /* A form that opens starts empty, with a new search. */
                if (!chg) resetBind();
                setChg(!chg);
                if (!chg) requestAnimationFrame(() => document.getElementById('hpBindH')?.focus());
              }}>{t(chg ? 'cancel' : 'hp_change')}</button>
              <button class="btn danger sm" type="button" onClick={() => void disc()}>{t('hp_disconnect')}</button>
            </div>
          </div>
        )}
      {/* The form searches when it opens, so for a bound printer it mounts only after Change printer. A live link closes it and moves
        * the focus to Change printer. */}
      {none || chg ? <PrinterBind nextId="hpChg" onLive={() => setChg(false)} codeHint={t('hp_bind_relay_h')} /> : null}
    </section>
  );
}
