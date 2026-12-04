// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Protection panel of the Protection group of Settings (PowerDeviceSettings.tsx): the scale of the live power, the peak, and the
 * limits as they are typed, the limit settings with their RAM profile, and the profile reset. Emergency off is the header stop
 * (PowerStop.tsx). It also holds the small form parts that the other power and heater panels share: a number field and a result
 * line, and the protection summary of the Power status row and the Settings group. */
import type { JSX } from 'preact';
import { useEffect, useState } from 'preact/hooks';
import { t } from '../i18n';
import { saveCfg } from '../api/http';
import { rotateCcw } from '../icons';
import { useDraft } from '../lib/draft';
import { fmtVal, num, rangeErr, scaleTop, useCommands, type Line } from '../lib/power';
import { powerCfg, powerState } from '../store';
import type { ProtectSettings } from '../api/types';
import { Icon } from './Icon';
import { SaveLine } from './SaveLine';
import { toast } from './Toast';

/* A text field for a number. The label element holds only the field name; the hint and the inline error sit outside it and
 * describe the input. frac: true when the field takes fractions, which picks the decimal keypad; off: true while the switch
 * of the field is off. */
export function NumField({ id, label, value, on, err, hint, off, frac }: {
  id: string; label: string; value: string; on: (v: string) => void; err?: string; hint?: string; off?: boolean; frac?: boolean;
}): JSX.Element {
  /* desc: the ids of the hint and the error that describe the input. */
  const desc = hint ? `${id}H ${id}E` : `${id}E`;
  return (
    <div class="field">
      <label class="lbl" for={id}>{label}</label>
      <input
        type="text"
        inputMode={frac ? 'decimal' : 'numeric'}
        id={id}
        autoComplete="off"
        disabled={off}
        aria-invalid={err ? 'true' : undefined}
        aria-describedby={desc}
        value={value}
        onInput={e => on(e.currentTarget.value)}
      />
      {hint ? <small class="hint fieldhint" id={id + 'H'}>{hint}</small> : null}
      <small class="msg bad" id={id + 'E'} role="alert">{err}</small>
    </div>
  );
}

/* One inline result line of a command, or nothing. */
export function Msg({ l }: { l?: Line }): JSX.Element | null {
  return l?.text ? <p class={`msg pwmsg${l.tone ? ' bad' : ''}`} role="status">{l.text}</p> : null;
}

/* The save failure text of a form, after the hint of its save line, or nothing. */
export function SaveErr({ l }: { l?: Line }): JSX.Element | null {
  return l?.text ? <span class="msg bad" role="alert">{l.text}</span> : null;
}

/* Returns the one-line protection summary: the lockout while it holds, else both limits in W or Off. */
export function protSummary(sp: ProtectSettings, lockout: boolean): string {
  /* on: one limit in W, or Off. */
  const on = (x: number | null): string => (x === null ? t('off') : `${x} W`);
  return lockout ? t('pw_trip_t') : t('pr_sum_v', on(sp.limit_w), on(sp.sustained_w));
}

/* The protection draft: switches and typed fields. */
type PDraft = { lo: boolean; lw: string; ls: string; so: boolean; sw: string; sm: string; mo: boolean };

/* Returns the draft of saved protection settings. */
const toDraft = (p: ProtectSettings): PDraft => ({
  lo: p.limit_w !== null, lw: p.limit_w === null ? '' : String(p.limit_w), ls: String(p.limit_s),
  so: p.sustained_w !== null, sw: p.sustained_w === null ? '' : String(p.sustained_w), sm: String(p.sustained_min),
  mo: p.meter_fail_off,
});

/* The Protection panel: the scale, the limit form with its save line, and Reset profile, or nothing before the documents arrive.
 * onPending: reports true while the form holds a changed field, a running save, or an error, so Settings keeps the group open. */
export function Protection({ onPending }: { onPending: (on: boolean) => void }): JSX.Element | null {
  /* ps, pc: the power state and settings; C: the command runner; dr: the protection draft. */
  const ps = powerState.value, pc = powerCfg.value;
  const C = useCommands(JSON.stringify(ps?.power ?? null));
  const sp = pc?.pwr.protect;
  const dr = useDraft('pr', sp ? toDraft(sp) : ({} as PDraft));
  /* err: the first invalid field and its message; busy: true while the save runs; sl: the save result line. */
  const [err, setErr] = useState<{ f: string; m: string } | null>(null);
  const [busy, setBusy] = useState(false);
  const [sl, setSl] = useState<Line>();
  /* pend: the form holds a changed field, a running save, a field error, or a save error, or Reset profile runs or failed. */
  const pend = dr.dirty || busy || !!err || !!sl?.text || !!C.busy.reset || !!C.line.reset?.tone;
  useEffect(() => {
    onPending(pend);
  }, [pend]);
  if (!ps || !sp) return null;
  /* d: the edited values; P: the RAM profile; e: the error of one field. */
  const d = dr.d, P = ps.power.protect.profile;
  const e = (f: string): string => (err?.f === f ? err.m : '');
  /* Returns the fields to the saved values, the current ones after a change elsewhere, and clears the errors. The focus moves to
   * the first switch, because the Discard or Reload button hides. */
  const discard = (): void => {
    dr.reset();
    setErr(null);
    setSl(undefined);
    document.getElementById('pLo')?.focus();
  };
  /* Checks every field, then saves only the changed protection fields in one patch. */
  const store = async (): Promise<void> => {
    /* v: the checked values; bad: the first invalid field id and its message. */
    const v: ProtectSettings = {
      limit_w: d.lo ? num(d.lw, 10, 3000, true) : null, limit_s: num(d.ls, 5, 600)!, sustained_w: d.so ? num(d.sw, 10, 3000, true) : null,
      sustained_min: num(d.sm, 1, 240)!, meter_fail_off: d.mo,
    };
    const bad = d.lo && v.limit_w === null ? ['pLw', rangeErr(10, 3000, true)] : v.limit_s === null ? ['pLs', rangeErr(5, 600)]
      : d.so && v.sustained_w === null ? ['pSw', rangeErr(10, 3000, true)] : v.sustained_min === null ? ['pSm', rangeErr(1, 240)]
        : null;
    setErr(bad ? { f: bad[0], m: bad[1] } : null);
    if (bad) {
      document.getElementById(bad[0])?.focus();
      return;
    }
    /* patch: the fields that differ from the saved settings. */
    const patch = Object.fromEntries(Object.entries(v).filter(([k, x]) => x !== sp[k as keyof ProtectSettings]));
    setBusy(true);
    setSl(undefined);
    try {
      await saveCfg({ pwr: { protect: patch } });
      dr.reset();
      toast(t('saved'));
    } catch (x) {
      setSl({ text: (x as Error).message, tone: 'bad' });
    }
    setBusy(false);
  };
  /* lim, sus: the typed limits in W while their switch is on and the text is valid, else null, so the scale follows the edit; w: the
   * live power; top: the scale top in W; pos: a value in percent of the scale. */
  const lim = d.lo ? num(d.lw, 10, 3000, true) : null;
  const sus = d.so ? num(d.sw, 10, 3000, true) : null;
  const w = ps.power.meter.power_w;
  const top = scaleTop([lim, sus], P.peak_w);
  const pos = (v: number): number => Math.min(100, (v * 100) / top);
  /* Returns the class that keeps a marker label inside the scale near either end. */
  const edge = (v: number): string => (pos(v) < 12 ? ' e0' : pos(v) > 88 ? ' e1' : '');
  return (
    <div class="panel">
      {/* The scale repeats the values for the eye only; the line under it states them: the live power as the fill, each enabled
        * limit as a tick with its label over the bar (overpower red, sustained load amber), and the peak under the bar. */}
      <div class="pscale" aria-hidden="true">
        <span style={{ '--p': `${w === null ? 0 : pos(w)}%` }} />
        {lim === null ? null : <i class={`up${edge(lim)}`} style={{ '--p': `${pos(lim)}%`, '--c': 'var(--bad)' }}><b>{`${lim} W`}</b></i>}
        {sus === null ? null : <i class={`up${edge(sus)}`} style={{ '--p': `${pos(sus)}%`, '--c': 'var(--warn)' }}><b>{`${sus} W`}</b></i>}
        {P.peak_w === null ? null : <i class={`dn${edge(P.peak_w)}`} style={{ '--p': `${pos(P.peak_w)}%`, '--c': 'var(--text-3)' }}><b>{t('pw_peak', fmtVal(P.peak_w, 1, 'W'))}</b></i>}
      </div>
      <p class="hint pscalev">{t('pr_scale_v', fmtVal(w, 1, 'W'), fmtVal(P.peak_w, 1, 'W'), fmtVal(P.avg_1m_w, 1, 'W'))}</p>
      <div class="row topline">
        <div class="grow"><b id="pLoL">{t('pr_limit')}</b><small>{t('pr_limit_h')}</small></div>
        <input type="checkbox" role="switch" id="pLo" aria-labelledby="pLoL" checked={d.lo} onChange={x => dr.set({ lo: x.currentTarget.checked })} />
      </div>
      <div class="pwgrid">
        <NumField id="pLw" label={t('pr_limit_l')} value={d.lw} off={!d.lo} frac on={lw => dr.set({ lw })} err={e('pLw')} />
        <NumField id="pLs" label={t('pr_limit_s_l')} value={d.ls} on={ls => dr.set({ ls })} err={e('pLs')} hint={t('pr_above_s', P.above_limit_s.toFixed(1))} />
      </div>
      <div class="row topline">
        <div class="grow"><b id="pSoL">{t('pr_sus')}</b><small>{t('pr_sus_h')}</small></div>
        <input type="checkbox" role="switch" id="pSo" aria-labelledby="pSoL" checked={d.so} onChange={x => dr.set({ so: x.currentTarget.checked })} />
      </div>
      <div class="pwgrid">
        <NumField id="pSw" label={t('pr_sus_l')} value={d.sw} off={!d.so} frac on={sw => dr.set({ sw })} err={e('pSw')} />
        <NumField id="pSm" label={t('pr_sus_min_l')} value={d.sm} on={sm => dr.set({ sm })} err={e('pSm')} hint={t('pr_above_m', P.above_sustained_min.toFixed(2))} />
      </div>
      <div class="row topline">
        <div class="grow"><b id="pMoL">{t('pr_mfail')}</b><small>{t('pr_mfail_h')}</small></div>
        <input type="checkbox" role="switch" id="pMo" aria-labelledby="pMoL" checked={d.mo} onChange={x => dr.set({ mo: x.currentTarget.checked })} />
      </div>
      <SaveLine id="pr" changed={dr.dirty} moved={dr.moved} busy={busy} onSave={() => { void store(); }} onDiscard={discard}>
        <SaveErr l={sl} />
      </SaveLine>
      <div class="btns topline">
        <button class="btn sm" type="button" disabled={C.busy.reset} onClick={() => { void C.run('reset', 'protect_profile_reset'); }}>
          <Icon i={rotateCcw} /><span>{t('pr_reset')}</span>
        </button>
        <span class="hint">{t('pr_reset_h')}</span>
      </div>
      <Msg l={C.line.reset} />
    </div>
  );
}
