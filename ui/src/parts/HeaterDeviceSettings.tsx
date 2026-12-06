// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The heater groups of the Device settings page (UI contract 2.4 and 9): Auto mode (activation temperatures and purge), Material
 * temperatures, Filter, Sensors, and Faults with the guarded fault clear and the last 10 faults. Heater build only. */
import type { JSX } from 'preact';
import { useEffect, useState } from 'preact/hooks';
import { t } from '../i18n';
import { get, saveCfg } from '../api/http';
import type { FaultHistory, HeaterCfg, MatCls } from '../api/types';
import { activity, hourglass, layers, rotateCcw, thermometer, triangleAlert } from '../icons';
import { useDraft } from '../lib/draft';
import { CLASS_DEFAULTS, CLASSES } from '../lib/heater';
import { fmtDur, num, useCommands } from '../lib/power';
import { fmtAgo } from '../lib/format';
import { heaterCfg, heaterState, reach } from '../store';
import { ask } from './Confirm';
import { Icon } from './Icon';
import { Msg, NumField } from './Protection';
import { SaveLine } from './SaveLine';
import { Section } from './Section';
import { toast } from './Toast';
import { clsLabel, faultSeen, faultTitle, fmtC, modeName } from './HeaterBits';

/* One numeric settings field: member, range, fraction, label and hint keys. */
type Fld = [keyof HeaterCfg, number, number, boolean, string, string];
/* The trigger and timer fields (9.1), the filter life (9.2), and the sensor offsets (9.3). */
const TRIG: Fld[] = [['filter_trig_c', 0, 120, false, 'hs_ftrig_l', 'hs_ftrig_h'], ['heat_trig_c', 0, 120, false, 'hs_htrig_l', 'hs_htrig_h'],
  ['purge_s', 0, 1800, false, 'hs_purge_l', 'hs_purge_h']];
const FIL: Fld[] = [['filter_life_h', 1, 5000, false, 'hf_life_l', 'hf_life_h']];
const SEN: Fld[] = [['off_chamber_c', -5, 5, true, 'hs_offc_l', 'hs_off_h'], ['off_element_c', -5, 5, true, 'hs_offe_l', 'hs_off_h']];

/* One numeric form with its save line. id: the save line id, which is also the draft key; flds: the fields; onPending: reports true
 * while the form holds a change, a running save, or an error. */
function NumForm({ id, flds, C, onPending }: { id: string; flds: Fld[]; C: HeaterCfg; onPending: (on: boolean) => void }): JSX.Element {
  /* saved: the saved values as text; dr: the draft; d: the shown values; busy: a save runs; err: the save error; tried: a save was
   * tried, so field errors show. */
  const saved = Object.fromEntries(flds.map(f => [f[0], String(C[f[0]])]));
  const dr = useDraft<Record<string, string>>(id, saved);
  const d = dr.d;
  const [busy, setBusy] = useState(false);
  const [err, setErr] = useState('');
  const [tried, setTried] = useState(false);
  /* changed: a field is empty or holds a number that differs from the saved value; bad: the fields that fail their range. */
  const changed = dr.dirty && flds.some(f => (d[f[0]] ?? '').trim() === '' || Number(d[f[0]]) !== Number(saved[f[0]]));
  /* pend: the form holds a change, a running save, or a save error. */
  const pend = changed || busy || !!err;
  useEffect(() => {
    onPending(pend);
  }, [pend]);
  const bad = flds.filter(f => num(d[f[0]] ?? '', f[1], f[2], f[3]) === null).map(f => f[0]);
  /* Saves the changed fields. Field errors show from the first save attempt. */
  const save = async (): Promise<void> => {
    setTried(true);
    if (bad.length) {
      document.getElementById(`${id}${bad[0]}`)?.focus();
      return;
    }
    setBusy(true);
    setErr('');
    try {
      await saveCfg({ heater: Object.fromEntries(flds.filter(f => d[f[0]] !== saved[f[0]]).map(f => [f[0], Number(d[f[0]])])) });
      dr.reset();
      setTried(false);
    } catch (e) {
      setErr((e as Error).message);
    }
    setBusy(false);
  };
  return (
    <>
      <div class="pwgrid">
        {flds.map(([k, lo, hi, frac, l, h]) => (
          <NumField key={k} id={`${id}${k}`} label={t(l as never)} hint={t(h as never)} value={d[k] ?? ''} frac={frac}
            on={v => dr.set({ [k]: v })} err={tried && bad.includes(k) ? t(frac ? 'err_num' : 'err_int', lo, hi) : ''} />
        ))}
      </div>
      <SaveLine id={id} changed={changed} moved={dr.moved} busy={busy} disabled={!reach.value} onSave={() => void save()}
        onDiscard={() => { dr.reset(); setTried(false); setErr(''); }}>
        {err ? <span class="msg bad" role="alert">{err}</span> : null}
      </SaveLine>
    </>
  );
}

/* The heater groups. open, onToggle: the open groups of the page and the toggle report; onPending: reports true while a group holds a
 * change, a running action, or an error, so Settings keeps it open when the page shows again. */
export function HeaterDeviceSettings({ open, onToggle, onPending }: {
  open: ReadonlySet<string>;
  onToggle: (id: string, open: boolean) => void;
  onPending: (id: 'grpHTrig' | 'grpHMat' | 'grpHFil' | 'grpHSen', pending: boolean) => void;
}): JSX.Element | null {
  /* S, C: the heater state and settings; R: the command runner; hist: the fault history or its load error; mat: the draft of the
   * material table. */
  const S = heaterState.value, C = heaterCfg.value;
  const R = useCommands(JSON.stringify(S?.heater.fault ?? null));
  const [hist, setHist] = useState<FaultHistory | 'fail' | null>(null);
  const mat = useDraft<Record<MatCls, { heat: boolean; target_c: number }>>('hmat', C?.heater.classes ?? ({} as Record<MatCls, { heat: boolean; target_c: number }>));
  useEffect(() => {
    onPending('grpHMat', mat.dirty);
  }, [mat.dirty]);
  const fOpen = open.has('grpHFlt');
  /* Loads the fault history. */
  const loadHist = (): void => {
    get<FaultHistory>('/api/heater/faults').then(setHist, () => setHist('fail'));
  };
  /* Fault numbers restart with each boot, so a new boot reloads the history too. */
  useEffect(() => {
    if (fOpen) loadHist();
  }, [fOpen, S?.heater.fault.seq, S?.heater.boot_id]);
  useEffect(() => {
    if (S?.heater.fault.code && !open.has('grpHFlt')) onToggle('grpHFlt', true);
  }, [S?.heater.fault.code]);
  if (!S || !C) return null;
  /* h: the heater state; H: the heater settings; F: the fault state; cls: the shown class table. */
  const h = S.heater, H = C.heater, F = h.fault;
  const cls = mat.d;
  /* Sets one class field in the draft. */
  const setCls = (c: MatCls, v: Partial<{ heat: boolean; target_c: number }>): void => mat.set({ [c]: { ...cls[c], ...v } });
  /* Saves the changed classes. */
  const saveMat = async (all?: Record<MatCls, { heat: boolean; target_c: number }>): Promise<void> => {
    /* src: the table to send. */
    const src = all ?? cls;
    try {
      await saveCfg({ heater: { classes: Object.fromEntries(CLASSES.filter(c => all || src[c].heat !== H.classes[c].heat || src[c].target_c !== H.classes[c].target_c).map(c => [c, src[c]])) } });
      mat.reset();
    } catch (e) {
      toast((e as Error).message);
    }
  };
  /* Resets the class table to the defaults after the confirm. */
  const defaults = async (): Promise<void> => {
    if (await ask(t('hm_defaults_t'), [t('hm_defaults_p')], t('hm_defaults'), true)) void saveMat(CLASS_DEFAULTS);
  };
  /* noReset: true while the device is unreachable or an output runs, because the firmware refuses a filter reset then. */
  const noReset = !reach.value || h.heater_on || h.blower_on;
  /* Resets the filter usage after the confirm. */
  const fReset = async (): Promise<void> => {
    if (noReset) return;
    if (await ask(t('hf_reset_t'), [t('hf_reset_p', (h.filter.used_h ?? 0).toFixed(1))], t('hf_reset'), true)) void R.run('filter', 'filter_reset');
  };
  return (
    <>
      <Section id="grpHTrig" icon={thermometer} title={t('hs_trig')} value={t('hs_trig_v', H.filter_trig_c, H.heat_trig_c, fmtDur(H.purge_s))} open={open.has('grpHTrig')} onToggle={onToggle}>
        <div class="panel"><NumForm id="htrig" flds={TRIG} C={H} onPending={p => onPending('grpHTrig', p)} /></div>
      </Section>
      <Section id="grpHMat" icon={layers} title={t('hs_mat')} value={t('hs_mat_v', CLASSES.filter(c => H.classes[c].heat).length)} open={open.has('grpHMat')} onToggle={onToggle}>
        <div class="panel hmat">
          {CLASSES.map(c => (
            <div class="row" key={c}>
              <div class="grow"><b id={`hmN${c}`}>{clsLabel(c)}</b>
                {cls[c].heat !== CLASS_DEFAULTS[c].heat || cls[c].target_c !== CLASS_DEFAULTS[c].target_c ? <span class="hchip">{t('hm_changed')}</span> : null}
                <small>{t(`hm_ex_${c}` as never)}</small>
              </div>
              <span class="vh" id={`hmH${c}`}>{t('hm_heat_l')}</span>
              <input type="checkbox" role="switch" aria-labelledby={`hmN${c} hmH${c}`} checked={cls[c].heat} onChange={e => setCls(c, { heat: e.currentTarget.checked })} />
              <span class="vh" id={`hmT${c}`}>{t('hm_tgt_l')}</span>
              <span class="stepper">
                <button type="button" aria-label={`${clsLabel(c)} −`} disabled={!cls[c].heat || cls[c].target_c <= 30} onClick={() => setCls(c, { target_c: cls[c].target_c - 1 })}>−</button>
                <output aria-labelledby={`hmN${c} hmT${c}`}>{cls[c].target_c} °C</output>
                <button type="button" aria-label={`${clsLabel(c)} +`} disabled={!cls[c].heat || cls[c].target_c >= 60} onClick={() => setCls(c, { target_c: cls[c].target_c + 1 })}>+</button>
              </span>
            </div>
          ))}
          <p class="hint" style={{ padding: '8px 16px' }}>{t('hm_table_h')}</p>
          <SaveLine id="hmat" changed={mat.dirty} moved={mat.moved} disabled={!reach.value} onSave={() => void saveMat()} onDiscard={mat.reset}>
            <button class="btn sm" type="button" onClick={() => void defaults()}><Icon i={rotateCcw} /><span>{t('hm_defaults')}</span></button>
          </SaveLine>
        </div>
      </Section>
      <Section id="grpHFil" icon={hourglass} title={t('hf_title')} value={h.filter.due ? t('hf_due_s') : h.filter.used_h === null ? t('hf_unknown') : t('hf_used_v', h.filter.used_h.toFixed(1))} open={open.has('grpHFil')} onToggle={onToggle}>
        <div class="panel">
          <NumForm id="hfil" flds={FIL} C={H} onPending={p => onPending('grpHFil', p)} />
          <div class="row">
            <div class="grow">{h.filter.used_h === null ? t('hf_unknown') : t('hf_left_v', (h.filter.left_h ?? 0).toFixed(1), H.filter_life_h)}</div>
            <button class="btn sm" type="button" aria-disabled={noReset ? 'true' : undefined} onClick={() => void fReset()}><Icon i={rotateCcw} /><span>{t('hf_reset')}</span></button>
          </div>
          {reach.value && (h.heater_on || h.blower_on) ? <p class="hint" style={{ padding: '0 16px 12px' }}>{t('hf_reset_off_h')}</p> : null}
          <Msg l={R.line.filter} />
        </div>
      </Section>
      <Section id="grpHSen" icon={activity} title={t('hs_sen')} value={t('hs_sen_v', fmtC(h.chamber.c), fmtC(h.element.c))} open={open.has('grpHSen')} onToggle={onToggle}>
        <div class="panel">
          {(['chamber', 'element'] as const).map(k => (
            <div class="row" key={k}>
              <div class="grow">{t(k === 'chamber' ? 'hg_ch' : 'hg_el')}</div>
              <span class={`val${h[k].valid ? '' : ' bad'}`}>{h[k].valid ? t('hs_read_v', fmtC(h[k].c), fmtC(h[k].raw_c)) : t(`hi_w_${h[k].fault ?? 'adc'}` as never)}</span>
            </div>
          ))}
          <NumForm id="hsen" flds={SEN} C={H} onPending={p => onPending('grpHSen', p)} />
        </div>
      </Section>
      <Section id="grpHFlt" icon={triangleAlert} title={t('hs_flt')} value={F.code ? faultTitle(F.code) : t('hx_none')} open={fOpen} onToggle={onToggle}>
        {F.code
          ? (
            <div class="panel" style={{ 'margin-bottom': '16px' }}>
              <div class="row"><div class="grow"><b>{faultTitle(F.code)}</b><small>{faultSeen(F, hist && hist !== 'fail' ? hist : null)}</small></div></div>
              <p class="hint" style={{ padding: '0 16px 8px' }}>{t('hx_off_rule')}</p>
              <div class="btns">
                <button class="btn danger" type="button" aria-disabled={h.mode === 'off' || R.busy.off ? 'true' : undefined}
                  onClick={() => { if (h.mode !== 'off' && !R.busy.off) void R.run('off', 'heater_enable', { on: false }); }}>{t('hx_turn_off')}</button>
                <a class="btn sm" href="#heater">{t('hx_go_heater')}</a>
              </div>
              <Msg l={R.line.off} />
            </div>
          )
          : null}
        <h3 class="lbl" style={{ margin: '0 0 8px' }}>{t('hx_hist_t')}</h3>
        <div class="panel">
          {hist === 'fail'
            ? <div class="btns"><span class="msg bad">{t('hx_load_fail')}</span><button class="btn sm" type="button" onClick={loadHist}>{t('retry')}</button></div>
            : !hist ? null
              : !hist.faults.length ? <p class="row">{t('hx_none')}</p>
                : (
                  <ol class="hflt">
                    {hist.faults.map(f => (
                      <li key={f.seq}>
                        <b>{faultTitle(f.code)}</b>
                        <small class="hint">{f.boot === h.boot_id ? t('hx_when_this', fmtAgo(Math.max(0, S.uptime_s - f.up_s))) : t('hx_when_boot', f.boot, fmtDur(f.up_s))}</small>
                        <small class="hint">{t('hx_vals', modeName(f.mode), f.target_c === null ? t('unavail') : `${f.target_c} °C`, f.ch_ok ? fmtC(f.ch_c) : t('unavail'), f.el_ok ? fmtC(f.el_c) : t('unavail'), t(f.heat ? 'on' : 'off'), t(f.air ? 'on' : 'off'))}</small>
                                    </li>
                    ))}
                  </ol>
                )}
          <p class="hint" style={{ padding: '0 16px 12px' }}>{t('hx_hist_ram')}</p>
        </div>
      </Section>
    </>
  );
}
