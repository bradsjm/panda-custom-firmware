/* The Protection panel of the Power page: the limit settings beside their RAM profile, the profile reset, and Emergency off.
 * It also holds the small form parts that the other power panels share: a number field and a result line. */
import type { JSX } from 'preact';
import { useState } from 'preact/hooks';
import { t } from '../i18n';
import { saveCfg } from '../api/http';
import { octagonX, rotateCcw } from '../icons';
import { fmtVal, num, rangeErr, useCommands, useDraft, type Line } from '../lib/power';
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

/* The protection draft: switches and typed fields. */
type PDraft = { lo: boolean; lw: string; ls: string; so: boolean; sw: string; sm: string; mo: boolean; mm: string };

/* Returns the draft of saved protection settings. */
const toDraft = (p: ProtectSettings): PDraft => ({
  lo: p.limit_w !== null, lw: p.limit_w === null ? '' : String(p.limit_w), ls: String(p.limit_s),
  so: p.sustained_w !== null, sw: p.sustained_w === null ? '' : String(p.sustained_w), sm: String(p.sustained_min),
  mo: p.meter_fail_off, mm: String(p.meter_fail_min),
});

/* The Protection panel. */
export function Protection(): JSX.Element | null {
  /* ps, pc: the power state and settings; C: the command runner; dr: the protection draft. */
  const ps = powerState.value, pc = powerCfg.value;
  const C = useCommands(JSON.stringify(ps?.power ?? null));
  const sp = pc?.pwr.protect;
  const dr = useDraft(sp ? toDraft(sp) : ({} as PDraft));
  /* err: the first invalid field and its message; busy: true while the save runs; sl: the save result line. */
  const [err, setErr] = useState<{ f: string; m: string } | null>(null);
  const [busy, setBusy] = useState(false);
  const [sl, setSl] = useState<Line>();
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
      sustained_min: num(d.sm, 1, 240)!, meter_fail_off: d.mo, meter_fail_min: num(d.mm, 1, 120)!,
    };
    const bad = d.lo && v.limit_w === null ? ['pLw', rangeErr(10, 3000, true)] : v.limit_s === null ? ['pLs', rangeErr(5, 600)]
      : d.so && v.sustained_w === null ? ['pSw', rangeErr(10, 3000, true)] : v.sustained_min === null ? ['pSm', rangeErr(1, 240)]
        : v.meter_fail_min === null ? ['pMm', rangeErr(1, 120)] : null;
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
      dr.done();
      toast(t('saved'));
    } catch (x) {
      setSl({ text: (x as Error).message, tone: 'bad' });
    }
    setBusy(false);
  };
  return (
    <div class="group">
      <h2>{t('pr_title')}</h2>
      <div class="panel">
        <div class="row">
          <div class="grow"><b id="pLoL">{t('pr_limit')}</b><small>{t('pr_limit_h')}</small></div>
          <input type="checkbox" role="switch" id="pLo" aria-labelledby="pLoL" checked={d.lo} onChange={x => dr.set({ lo: x.currentTarget.checked })} />
        </div>
        <div class="pwgrid">
          <NumField id="pLw" label={t('pr_limit') + ' (W)'} value={d.lw} off={!d.lo} frac on={lw => dr.set({ lw })} err={e('pLw')} hint={t('pr_peak', fmtVal(P.peak_w, 1, 'W'))} />
          <NumField id="pLs" label={t('pr_limit_s') + ' (s)'} value={d.ls} on={ls => dr.set({ ls })} err={e('pLs')} hint={t('pr_above_s', P.above_limit_s.toFixed(1))} />
        </div>
        <div class="row topline">
          <div class="grow"><b id="pSoL">{t('pr_sus')}</b><small>{t('pr_sus_h')}</small></div>
          <input type="checkbox" role="switch" id="pSo" aria-labelledby="pSoL" checked={d.so} onChange={x => dr.set({ so: x.currentTarget.checked })} />
        </div>
        <div class="pwgrid">
          <NumField id="pSw" label={t('pr_sus') + ' (W)'} value={d.sw} off={!d.so} frac on={sw => dr.set({ sw })} err={e('pSw')} hint={t('pr_avg', fmtVal(P.avg_1m_w, 1, 'W'))} />
          <NumField id="pSm" label={t('pr_sus_min') + ' (min)'} value={d.sm} on={sm => dr.set({ sm })} err={e('pSm')} hint={t('pr_above_m', P.above_sustained_min.toFixed(2))} />
        </div>
        <div class="row topline">
          <div class="grow"><b id="pMoL">{t('pr_mfail')}</b><small>{t('pr_mfail_h')}</small></div>
          <input type="checkbox" role="switch" id="pMo" aria-labelledby="pMoL" checked={d.mo} onChange={x => dr.set({ mo: x.currentTarget.checked })} />
        </div>
        <div class="pwgrid">
          <NumField id="pMm" label={t('pr_mfail_min') + ' (min)'} value={d.mm} on={mm => dr.set({ mm })} err={e('pMm')} />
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
        <div class="btns topline">
          <button class="btn danger" type="button" id="pwOff" onClick={() => { void C.run('off', 'protect_trip'); }}>
            <Icon i={octagonX} /><span>{t('pr_off')}</span>
          </button>
          <span class="hint">{t('pr_off_h')}</span>
        </div>
        <Msg l={C.line.off} />
      </div>
    </div>
  );
}
