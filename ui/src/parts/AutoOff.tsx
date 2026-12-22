// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Auto power-off group of the Power page: the Auto power-off switch, the countdown as calm tabular digits with a draining bar
 * and the clock time when the AC output switches off, the duration presets, the countdown commands, and the Panda Touch start
 * limits. While Auto power-off is off and the countdown is idle, only the switch, its messages, and the Touch limits show. An idle
 * countdown shows its duration in words of time (durParts) without a bar. Power build only.
 * Contract: the digits count down locally between two state documents only while the countdown ticks (cdLeft); a held countdown
 * keeps its stored time and dims (cdView). A preset saves countdown_s, which also sets the stored time left, so presets work only
 * while the countdown is idle (control 0). Start and Resume send countdown_start without seconds, so they keep the stored time; they
 * are disabled while Auto power-off is off, because the firmware holds the countdown then. The Touch start limits show only while a
 * Touch is paired or reaches the device over HTTP. */
import type { JSX } from 'preact';
import { useEffect, useState } from 'preact/hooks';
import { lang, t } from '../i18n';
import { saveCfg } from '../api/http';
import type { TouchLimit } from '../api/types';
import { tablet, timer, x as xIc } from '../icons';
import { cdLeft, cdView, durParts, fmtDur, useCommands, type Line } from '../lib/power';
import { hasTouch, powerCfg, powerState } from '../store';
import { Icon } from './Icon';
import { Msg } from './Protection';
import { Seg } from './Seg';

/* The duration presets in seconds: 15 min, 30 min, 1 h, and 2 h. Other durations stay settable from Home Assistant and the Touch. */
const PRESETS = [900, 1800, 3600, 7200] as const;

/* Returns the label of a duration preset: minutes below an hour, else whole hours. */
const presetName = (s: number): string => (s < 3600 ? t('min', s / 60) : t('cd_hr', s / 3600));

/* Returns the value of one Touch start limit: unknown until the Touch sends it, the limit while its Touch switch is on, else Off. */
const limText = (l: TouchLimit | null): string => (!l ? t('unknown') : l.on ? t('ao_below', l.c) : t('off'));

/* The Auto power-off group, or nothing before the power state and settings arrive. */
export function AutoOff(): JSX.Element | null {
  /* ps, pc: the power state and settings; p: the power snapshot; C: the command runner of this group. */
  const ps = powerState.value, pc = powerCfg.value;
  const p = ps?.power;
  const C = useCommands(JSON.stringify(p ?? null));
  /* at: the time of the last countdown change, for the local display; now: the time of the last local display tick. */
  const [at, setAt] = useState(0);
  const [now, setNow] = useState(0);
  /* sl: the result line of a preset save. */
  const [sl, setSl] = useState<Line>();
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
  /* idle: no countdown runs or pauses; left: the shown seconds left, or the duration while idle; v: the display state; parts: the
   * idle duration in words of time; digits: the time left as h:mm:ss or m:ss, or the idle duration; frac: the bar fill in percent of
   * the saved duration, or of the time left when it is longer; end: the clock time when the AC output switches off. */
  const idle = p.countdown_ctl === 0;
  const left = cdLeft(p.countdown_left_s, p.countdown_ticking, Math.max(0, now - at) / 1000);
  const v = cdView(p.countdown_ctl, p.auto_off, p.countdown_ticking, left);
  const parts = idle && left !== null ? durParts(left) : null;
  const digits = left === null ? '--' : parts ? parts.join(' ') : fmtDur(left);
  const frac = left === null ? 0 : Math.min(100, (left * 100) / Math.max(1, left, pc.pwr.countdown_s));
  const end = left === null ? '' : new Date(Date.now() + left * 1000).toLocaleTimeString(lang.value === 'zh' ? 'zh-CN' : [], { hour: 'numeric', minute: '2-digit' });
  /* line: the text beside the state word: the end time while it ticks, or the Auto power-off gate hint. */
  const line = v.line === 'end' ? t('cd_end_at', end) : v.line === 'cd_gate_h' ? t('cd_gate_h') : '';
  /* gated: Resume shows and Auto power-off is off, so the button is disabled and the gate hint describes it. A running
   * countdown (control 1) names the gate in its state line instead. */
  const gated = p.countdown_ctl !== 1 && !p.auto_off;
  /* touch: a Touch is paired, or it reached the device over HTTP, so its start limits apply. */
  const touch = hasTouch.value && (p.touch.peer !== null || p.touch.reachable);
  /* Saves one preset as the countdown duration and shows a failure under the commands. */
  const preset = (s: number): void => {
    setSl(undefined);
    saveCfg({ pwr: { countdown_s: s } }).catch(e => setSl({ text: (e as Error).message, tone: 'bad' }));
  };
  return (
    <div class="group">
      <h2>{t('pw_auto')}</h2>
      <div class="panel">
        <div class="row">
          <Icon i={timer} />
          <div class="grow"><b id="pwAoL">{t('pw_auto')}</b></div>
          <input type="checkbox" role="switch" id="pwAo" aria-labelledby="pwAoL" checked={p.auto_off} disabled={C.busy.ao} onChange={e => { e.currentTarget.checked = p.auto_off; void C.run('ao', 'auto_off_set', { on: !p.auto_off }, true); }} />
        </div>
        <Msg l={C.line.ao} />
        {/* The countdown: the state word and its line, the digits and the bar for the eye, and one timer text for screen readers. The
          * timer role is not live, so the seconds are not announced. An idle countdown has no bar, because nothing drains. */}
        {idle && !p.auto_off
          ? null
          : (
            <>
              <div class="cdbox" data-dim={v.dim ? '' : undefined} data-warn={v.warn ? '' : undefined}>
                <div class="cdhead"><b>{t(v.word)}</b>{line ? <span class="hint">{line}</span> : null}</div>
                <p class="cdnum" aria-hidden="true" data-idle={parts ? '' : undefined}>{parts ? parts.map(x => <span key={x}>{x}</span>) : digits}</p>
                {idle ? null : <div class="track" aria-hidden="true"><span style={{ '--p': `${frac}%` }} /></div>}
                <p class="vh" role="timer">{t(idle ? 'cd_sr_idle' : 'cd_sr', t(v.word), digits)}</p>
              </div>
              <div class="segrow">
                <Seg class="wide" role="group" aria-label={t('cd_dur_e')}>
                  {PRESETS.map(s => (
                    <button key={s} type="button" aria-pressed={pc.pwr.countdown_s === s} disabled={!idle} onClick={() => preset(s)}>{presetName(s)}</button>
                  ))}
                </Seg>
              </div>
              <div class="btns">
                {p.countdown_ctl === 1
                  ? <button class="btn sm primary" type="button" disabled={C.busy.cd} onClick={() => { void C.run('cd', 'countdown_pause'); }}><Icon i={timer} /><span>{t('cd_pause')}</span></button>
                  : (
                    <button class="btn sm primary" type="button" disabled={C.busy.cd || gated} aria-describedby={gated ? 'cdGateH' : undefined} onClick={() => { void C.run('cd', 'countdown_start'); }}>
                      <Icon i={timer} /><span>{t(idle ? 'cd_start' : 'cd_resume')}</span>
                    </button>
                  )}
                {idle ? null : <button class="btn sm" type="button" disabled={C.busy.cdx} onClick={() => { void C.run('cdx', 'countdown_cancel'); }}><Icon i={xIc} /><span>{t('cd_cancel')}</span></button>}
                {gated ? <span class="hint" id="cdGateH">{t('cd_gate_h')}</span> : null}
              </div>
            </>
          )}
        <Msg l={C.line.cd} />
        <Msg l={C.line.cdx} />
        <Msg l={sl} />
        {/* The limits that the Panda Touch checks before it starts the countdown; they are set on the Touch. */}
        {touch
          ? (
            <div class="row topline">
              <Icon i={tablet} />
              <div class="grow">
                <b>{t('ao_touch')}</b>
                <small>{[t('ao_lim_v', t('ao_bed'), limText(p.touch_limits.bed)), t('ao_lim_v', t('ao_noz'), limText(p.touch_limits.nozzle))].join(' · ')}</small>
              </div>
            </div>
          )
          : null}
      </div>
    </div>
  );
}
