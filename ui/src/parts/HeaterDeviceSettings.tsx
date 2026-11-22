/* The heater groups of the Device settings page (UI contract 2.4 and 9): Auto triggers and timers, Material policy, Filter, Sensors,
 * and Faults with the guarded fault clear and the last 10 faults. Heater build only. */
import type { JSX } from 'preact';
import { useEffect, useState } from 'preact/hooks';
import { t } from '../i18n';
import { get, saveCfg } from '../api/http';
import type { FaultHistory, HeaterCfg, MatCls } from '../api/types';
import { rotateCcw } from '../icons';
import { CLASS_DEFAULTS, CLASSES, preIndex } from '../lib/heater';
import { fmtDur, num, useCommands } from '../lib/power';
import { fmtAgo } from '../lib/format';
import { heaterCfg, heaterState, reach } from '../store';
import { ask } from './Confirm';
import { Icon } from './Icon';
import { Msg, NumField } from './Protection';
import { SaveLine } from './SaveLine';
import { Section } from './Section';
import { toast } from './Toast';
import { clsLabel, faultTitle, fmtC, modeName } from './HeaterBits';

/* One numeric settings field: member, range, fraction, label and hint keys. */
type Fld = [keyof HeaterCfg, number, number, boolean, string, string];
/* The trigger and timer fields (9.1), the filter life (9.2), and the sensor offsets (9.3). */
const TRIG: Fld[] = [['filter_trig_c', 0, 120, false, 'hs_ftrig_l', 'hs_ftrig_h'], ['heat_trig_c', 0, 120, false, 'hs_htrig_l', 'hs_htrig_h'],
  ['purge_s', 0, 1800, false, 'hs_purge_l', 'hs_purge_h'], ['session_h', 1, 24, false, 'hs_sess_l', 'hs_sess_h']];
const FIL: Fld[] = [['filter_life_h', 1, 5000, false, 'hf_life_l', 'hf_life_h']];
const SEN: Fld[] = [['off_chamber_c', -5, 5, true, 'hs_offc_l', 'hs_off_h'], ['off_element_c', -5, 5, true, 'hs_offe_l', 'hs_off_h']];

/* One numeric form with its save line. id: the save line id; flds: the fields. */
function NumForm({ id, flds, C }: { id: string; flds: Fld[]; C: HeaterCfg }): JSX.Element {
  /* saved: the saved values as text; d: the edited values; busy: a save runs; err: the save error. */
  const saved = Object.fromEntries(flds.map(f => [f[0], String(C[f[0]])]));
  const [d, setD] = useState<Record<string, string>>(saved);
  const [busy, setBusy] = useState(false);
  const [err, setErr] = useState('');
  /* changed: a field differs from the saved value; bad: the fields that fail their range. */
  const changed = flds.some(f => d[f[0]] !== saved[f[0]]);
  useEffect(() => {
    if (!changed) setD(saved);
  }, [JSON.stringify(saved)]);
  const bad = flds.filter(f => num(d[f[0]] ?? '', f[1], f[2], f[3]) === null).map(f => f[0]);
  /* Saves the changed fields. */
  const save = async (): Promise<void> => {
    if (bad.length) return;
    setBusy(true);
    setErr('');
    try {
      await saveCfg({ heater: Object.fromEntries(flds.filter(f => d[f[0]] !== saved[f[0]]).map(f => [f[0], Number(d[f[0]])])) });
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
            on={v => setD(x => ({ ...x, [k]: v }))} err={bad.includes(k) ? t(frac ? 'err_num' : 'err_int', lo, hi) : ''} />
        ))}
      </div>
      <SaveLine id={id} changed={changed} busy={busy} disabled={!reach.value || bad.length > 0} onSave={() => void save()} onDiscard={() => setD(saved)}>
        {err ? <span class="msg bad" role="alert">{err}</span> : null}
      </SaveLine>
    </>
  );
}

/* The heater groups. open, onToggle: the open groups of the page and the toggle report. */
export function HeaterDeviceSettings({ open, onToggle }: { open: ReadonlySet<string>; onToggle: (id: string, open: boolean) => void }): JSX.Element | null {
  /* S, C: the heater state and settings; R: the command runner; hist: the fault history or its load error; ack: the welded check. */
  const S = heaterState.value, C = heaterCfg.value;
  const R = useCommands(JSON.stringify(S?.heater.fault ?? null));
  const [hist, setHist] = useState<FaultHistory | 'fail' | null>(null);
  const [ack, setAck] = useState(false);
  const [mat, setMat] = useState<Record<MatCls, { heat: boolean; target_c: number }> | null>(null);
  const fOpen = open.has('grpHFlt');
  /* Loads the fault history. */
  const loadHist = (): void => {
    get<FaultHistory>('/api/heater/faults').then(setHist, () => setHist('fail'));
  };
  useEffect(() => {
    if (fOpen) loadHist();
  }, [fOpen, S?.heater.fault.seq]);
  useEffect(() => {
    if (S?.heater.fault.code && !open.has('grpHFlt')) onToggle('grpHFlt', true);
  }, [S?.heater.fault.code]);
  if (!S || !C) return null;
  /* h: the heater state; H: the heater settings; F: the fault state; cls: the edited class table. */
  const h = S.heater, H = C.heater, F = h.fault;
  const cls = mat ?? H.classes;
  const matChanged = !!mat && CLASSES.some(c => mat[c].heat !== H.classes[c].heat || mat[c].target_c !== H.classes[c].target_c);
  /* Sets one class field in the draft. */
  const setCls = (c: MatCls, v: Partial<{ heat: boolean; target_c: number }>): void => setMat({ ...cls, [c]: { ...cls[c], ...v } });
  /* Saves the changed classes. */
  const saveMat = async (all?: Record<MatCls, { heat: boolean; target_c: number }>): Promise<void> => {
    /* src: the table to send. */
    const src = all ?? cls;
    try {
      await saveCfg({ heater: { classes: Object.fromEntries(CLASSES.filter(c => all || src[c].heat !== H.classes[c].heat || src[c].target_c !== H.classes[c].target_c).map(c => [c, src[c]])) } });
      setMat(null);
    } catch (e) {
      toast((e as Error).message);
    }
  };
  /* Resets the class table to the defaults after the confirm. */
  const defaults = async (): Promise<void> => {
    if (await ask(t('hm_defaults_t'), [t('hm_defaults_p')], t('hm_defaults'), true)) void saveMat(CLASS_DEFAULTS);
  };
  /* Clears the fault after the confirm. */
  const clear = async (): Promise<void> => {
    if (!F.clear.ready || (F.clear.ack && !ack)) return;
    /* body: the confirm text. */
    const body = [t('hx_clear_p'), ...(F.code === 'welded' ? [t('hx_clear_welded_p')] : [])];
    if (!await ask(t('hx_clear_t'), body, t('hx_clear'), true)) return;
    /* ok: the command was admitted. */
    const ok = await R.run('clear', 'fault_clear', F.clear.ack ? { ack: true } : {});
    setAck(false);
    if (ok) toast(t('hx_cleared'));
  };
  /* Resets the filter usage after the confirm. */
  const fReset = async (): Promise<void> => {
    if (await ask(t('hf_reset_t'), [t('hf_reset_p', (h.filter.used_h ?? 0).toFixed(1))], t('hf_reset'), true)) void R.run('filter', 'filter_reset');
  };
  /* pre: the precondition keys; first: the index of the first unmet one. */
  const pre = ['hx_pre_off', 'hx_pre_valid', 'hx_pre_cool', 'hx_pre_trend'] as const;
  const first = preIndex(F.clear.block);
  return (
    <>
      <Section id="grpHTrig" title={t('hs_trig')} value={t('hs_trig_v', H.filter_trig_c, H.heat_trig_c, fmtDur(H.purge_s), H.session_h)} open={open.has('grpHTrig')} onToggle={onToggle}>
        <div class="panel"><NumForm id="htrig" flds={TRIG} C={H} /></div>
      </Section>
      <Section id="grpHMat" title={t('hs_mat')} value={t('hs_mat_v', CLASSES.filter(c => H.classes[c].heat).length)} open={open.has('grpHMat')} onToggle={onToggle}>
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
          <SaveLine id="hmat" changed={matChanged} disabled={!reach.value} onSave={() => void saveMat()} onDiscard={() => setMat(null)}>
            <button class="btn sm" type="button" onClick={() => void defaults()}><Icon i={rotateCcw} /><span>{t('hm_defaults')}</span></button>
          </SaveLine>
        </div>
      </Section>
      <Section id="grpHFil" title={t('hf_title')} value={h.filter.due ? t('hf_due_s') : h.filter.used_h === null ? t('hf_unknown') : t('hf_used_v', h.filter.used_h.toFixed(1))} open={open.has('grpHFil')} onToggle={onToggle}>
        <div class="panel">
          <NumForm id="hfil" flds={FIL} C={H} />
          <div class="row">
            <div class="grow">{h.filter.used_h === null ? t('hf_unknown') : t('hf_left_v', (h.filter.left_h ?? 0).toFixed(1), h.filter.life_h)}</div>
            <button class="btn sm" type="button" aria-disabled={!reach.value ? 'true' : undefined} onClick={() => void fReset()}><Icon i={rotateCcw} /><span>{t('hf_reset')}</span></button>
          </div>
          <Msg l={R.line.filter} />
        </div>
      </Section>
      <Section id="grpHSen" title={t('hs_sen')} value={t('hs_sen_v', fmtC(h.chamber.c), fmtC(h.element.c))} open={open.has('grpHSen')} onToggle={onToggle}>
        <div class="panel">
          <p class="hint" style={{ padding: '12px 16px 0' }}>{t('hs_off_note')}</p>
          {(['chamber', 'element'] as const).map(k => (
            <div class="row" key={k}>
              <div class="grow">{t(k === 'chamber' ? 'hg_ch' : 'hg_el')}</div>
              <span class={`val${h[k].valid ? '' : ' bad'}`}>{h[k].valid ? t('hs_read_v', fmtC(h[k].c), fmtC(h[k].raw_c)) : t(`hi_w_${h[k].fault ?? 'adc'}` as never)}</span>
            </div>
          ))}
          <NumForm id="hsen" flds={SEN} C={H} />
        </div>
      </Section>
      <Section id="grpHFlt" title={t('hs_flt')} value={F.code ? faultTitle(F.code) : t('hx_none')} open={fOpen} onToggle={onToggle}>
        {F.code
          ? (
            <div class="panel" style={{ 'margin-bottom': '16px' }}>
              <div class="row"><div class="grow"><b>{faultTitle(F.code)}</b><small>{t('hx_seen', F.seq ?? 0, fmtDur(S.uptime_s))}</small></div></div>
              <p class="lbl" style={{ padding: '8px 16px 0' }}>{t('hx_pre_t')}</p>
              <ul class="hpre">
                {pre.map((k, i) => (
                  <li key={k} id={`hxP${i}`}>
                    <span class={`dot ${first === -1 || i < first ? 'ok' : 'warn'}`} />{t(k)}
                    {k === 'hx_pre_cool' && F.clear.wait_s !== null ? <span class="hint" aria-hidden="true">{t('hx_pre_wait', 30 - F.clear.wait_s)}</span> : null}
                  </li>
                ))}
              </ul>
              {h.mode !== 'off' ? <div class="btns"><button class="btn" type="button" onClick={() => void R.run('off', 'heater_enable', { on: false })}>{t('hx_turn_off')}</button></div> : null}
              {F.clear.ack
                ? (
                  <label class="hack">
                    <input type="checkbox" checked={ack} onChange={e => setAck(e.currentTarget.checked)} aria-describedby="hxAckH" />
                    <span>{t('hx_ack_l')}<small class="hint" id="hxAckH">{t('hx_ack_h')}</small></span>
                  </label>
                )
                : null}
              <div class="btns">
                <button class="btn danger" type="button" aria-disabled={!F.clear.ready || (F.clear.ack && !ack) || R.busy.clear ? 'true' : undefined}
                  aria-describedby={first >= 0 ? `hxP${first}` : undefined} onClick={() => void clear()}>{t('hx_clear')}</button>
                <a class="btn sm" href="#heater">{t('hx_go_heater')}</a>
              </div>
              <Msg l={R.line.clear ?? R.line.off} />
              {F.persist_ok ? null : <p class="msg bad" style={{ padding: '0 16px 12px' }}>{t('hx_persist')}</p>}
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
                        <details><summary>{t('hx_details')}</summary><dl>{Object.entries(f.m).map(([k, v]) => <><dt key={k}>{k}</dt><dd>{JSON.stringify(v)}</dd></>)}</dl></details>
                      </li>
                    ))}
                  </ol>
                )}
          {hist && hist !== 'fail' && !hist.persist_ok ? <p class="msg bad" style={{ padding: '0 16px 12px' }}>{t('hx_persist')}</p> : null}
        </div>
      </Section>
    </>
  );
}
