// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The thermostat card of the Heater page, a dark stage with three parts. The ring is a chamber thermometer from 15 to 60 °C with both
 * ends named: the fill is the chamber reading in the chamber color, whatever the state is, and the knob is the target. The ring holds
 * only the chamber reading and its direction. The state color marks the state word and the glow. The state column beside the ring
 * holds the state word and the page content for the state (detail line, target, action, drying time); the On target stepper and the
 * Heater and Filter fan chips sit under it, or in a full-width row below 360px. The four round mode keys, Off, Auto, On, and Dry, take a row under both on a
 * phone and a 2 by 2 block at the right from 720px. Heater build only.
 * Contract: the stepper shows only in On and edits the On target (heater.target_c), saved 800 ms after the last press. Auto heats to
 * the material temperatures and has no stepper. A mode key sends heater_mode: auto, on, and dry select the mode and switch the unit
 * on; off is the Off path, which also clears a latched fault (products/breath/API.md). The keys show only the reported mode. While
 * the filter fan cools the heater after Off, the pressed Off key breathes and a ring around it drains with cool_left_s. */
import type { ComponentChildren, JSX } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import { t } from '../i18n';
import { saveCfg } from '../api/http';
import type { HeaterSettings, HeaterSnap } from '../api/types';
import { disc3, fan, flame, gauge, power } from '../icons';
import { reach } from '../store';
import { modeName } from './HeaterBits';
import { Icon } from './Icon';
import { toast } from './Toast';

/* The ring radius and its circumference in viewBox units, and the 270° length of the scale arc. */
const R = 54, C0 = 2 * Math.PI * R, ARC = C0 * 0.75;
/* The radius and circumference of the cooldown ring around the Off key. */
const RK = 27, CK = 2 * Math.PI * RK;
/* The dial scale in °C: the lowest shown value, and the highest target (breath_board.h BREATH_TARGET_MAX_C). */
const LO = 15, HI = 60;
/* The lowest On target of the stepper in °C. The firmware accepts 0, but On with 0 °C does nothing, so the stepper stops at the
 * lowest material temperature (breath_board.h BREATH_CLASS_TARGET_MIN_C). */
const TMIN = 30;
/* The fixed filter fan run after the heater stops, in seconds (breath_board.h BREATH_BLOWER_POSTRUN_US). */
const COOL_S = 60;
/* The modes of the mode keys: Off, then the panel keys of the unit in their order. */
const MODES = ['off', 'auto', 'on', 'dry'] as const;
/* One mode of the mode keys. */
type DialMode = typeof MODES[number];
/* The icon of each mode key. */
const KEY_ICON: Record<DialMode, string> = { off: power, auto: gauge, on: flame, dry: disc3 };
/* Returns the position of a temperature on the dial scale, 0 to 1, clamped. */
const frac = (c: number): number => Math.max(0, Math.min(1, (c - LO) / (HI - LO)));

/* The arrow and the name key of each chamber direction. */
const TREND = { '1': ['↑', 'ht_tr_up'], '0': ['→', 'ht_tr_flat'], '-1': ['↓', 'ht_tr_down'] } as const;

/* The state color of the card: heating, filtering, waiting in Auto, a hold, a fault, drying, or idle. */
export type DialTone = 'heat' | 'filt' | 'auto' | 'hold' | 'bad' | 'dry' | 'idle';

/* The thermostat card. h, C: the heater state and settings; title: the state word, with the last-known prefix while the device does
 * not answer; tone: the state color; trend: the chamber direction, or null while it is unknown; off: true while the controls are unavailable (no answer or an update); fault: true while a
 * fault is latched, so only Off stays available; busy: true while a mode command runs; onMode: sends a mode; children: the state
 * content under the state word. */
export function HeaterDial({ h, C, title, tone, trend, off, fault, busy, onMode, children }: {
  h: HeaterSnap;
  C: HeaterSettings;
  title: string;
  tone: DialTone;
  trend: -1 | 0 | 1 | null;
  off: boolean;
  fault: boolean;
  busy: boolean;
  onMode: (m: DialMode) => void;
  children?: ComponentChildren;
}): JSX.Element {
  /* tgt: the shown On target; st: the target save status; timer: the save delay, or 0. */
  const [tgt, setTgt] = useState(C.heater.target_c);
  const [st, setSt] = useState<'' | 'saving' | 'saved' | 'bad'>('');
  const timer = useRef(0);
  useEffect(() => () => clearTimeout(timer.current), []);
  /* Follows a target saved elsewhere, such as Home Assistant, unless a save runs or waits. */
  useEffect(() => {
    if (st !== 'saving' && !timer.current) setTgt(C.heater.target_c);
  }, [C.heater.target_c]);
  /* Changes the On target by d, from TMIN to 60 °C, and saves it 800 ms after the last press. */
  const step = (d: number): void => {
    /* n: the new target. */
    const n = Math.max(TMIN, Math.min(HI, tgt + d));
    setTgt(n);
    clearTimeout(timer.current);
    timer.current = window.setTimeout(async () => {
      timer.current = 0;
      setSt('saving');
      try {
        await saveCfg({ heater: { target_c: n } });
        setSt('saved');
        setTimeout(() => setSt(s => (s === 'saved' ? '' : s)), 2000);
      } catch (e) {
        setSt('bad');
        toast((e as Error).message);
      }
    }, 800);
  };
  /* chOk: the chamber reading is valid; fc: its dial position; ft: the target position, or null without a target; a: the knob
   * angle in radians, clockwise from the positive x axis (Off has no target, so no knob); cool: the share of the cooldown left after Off, or null. */
  const chOk = h.chamber.valid && h.chamber.c !== null;
  const fc = chOk ? frac(h.chamber.c!) : 0;
  const ft = h.mode === 'off' || h.target.eff_c === null ? null : frac(h.target.eff_c);
  const a = ft === null ? 0 : ((135 + 270 * ft) * Math.PI) / 180;
  /* tr: the arrow and the name of the direction, only beside a valid reading. */
  const tr = chOk && trend !== null ? TREND[`${trend}`] : null;
  const cool = h.mode === 'off' && h.op === 'cooldown' && h.cool_left_s !== null ? Math.max(0, Math.min(1, h.cool_left_s / COOL_S)) : null;
  return (
    <div class="hstage" data-tone={tone} data-stale={reach.value ? undefined : ''}>
      <div class="hdial">
        {/* The ring repeats the reading and the target for the eye only. */}
        <svg viewBox="0 0 132 132" aria-hidden="true">
          <circle class="dt" cx="66" cy="66" r={R} stroke-dasharray={`${ARC.toFixed(2)} ${C0.toFixed(2)}`} transform="rotate(135 66 66)" />
          {chOk && fc > 0
            ? <circle class="df" cx="66" cy="66" r={R} stroke-dasharray={`${(ARC * fc).toFixed(2)} ${C0.toFixed(2)}`} transform="rotate(135 66 66)" />
            : null}
          {ft === null ? null : <circle class="dk" cx={(66 + R * Math.cos(a)).toFixed(2)} cy={(66 + R * Math.sin(a)).toFixed(2)} r="6.5" />}
        </svg>
        <span class="pct"><span>{chOk ? <>{h.chamber.c!.toFixed(1)}<small>°C</small></> : '--'}</span></span>
        {tr ? <span class="htr"><span aria-hidden="true">{tr[0]}</span><span class="vh">{t(tr[1])}</span></span> : null}
        <span class="hdcap">{t('hg_ch')}</span>
        <span class="hend" aria-hidden="true"><i>{LO}</i><i>{HI}</i></span>
      </div>
      <div class="hstat">
        <h2 class="hst">{title}</h2>
        {children}
      </div>
      <div class="hctl">
        {h.mode === 'on'
          ? (
            <div class="hset">
              <span class="stepper" role="group" aria-label={t('ht_target_l')}>
                <button type="button" aria-label={t('ht_dec')} disabled={off || tgt <= TMIN} onClick={() => step(-1)}>−</button>
                <output>{`${tgt} °C`}</output>
                <button type="button" aria-label={t('ht_inc')} disabled={off || tgt >= HI} onClick={() => step(1)}>+</button>
              </span>
              <span class="msg" role="status">{st === 'saving' ? t('saving') : st === 'saved' ? t('saved') : st === 'bad' ? t('ht_not_saved') : ''}</span>
            </div>
          )
          : null}
        {/* The outputs light up only while they run; the heater shows its own temperature. */}
        <div class="hchips">
          <span class="hout" data-k="heat" data-on={h.heater_on ? '' : undefined}>
            <Icon i={flame} />{t('ht_f_heater')}{h.element.valid && h.element.c !== null ? <b>{`${h.element.c.toFixed(0)} °C`}</b> : null}
            <span class="vh">{t(h.heater_on ? 'on' : 'off')}</span>
          </span>
          <span class="hout" data-k="air" data-on={h.blower_on ? '' : undefined}>
            <Icon i={fan} />{t('ht_f_air')}<span class="vh">{t(h.blower_on ? 'on' : 'off')}</span>
          </span>
        </div>
      </div>
      <div class="hkeys" role="group" aria-label={t('hm_group')}>
        {MODES.map(m => {
          /* no: a press does nothing: the controls are unavailable, a mode command runs, or a fault blocks every mode but Off;
           * go: the press changes the state: another mode, or Off while a fault is latched, which the Off path clears; cd: the
           * cooldown ring of the Off key. */
          const no = off || busy || (fault && m !== 'off');
          const go = h.mode !== m || (fault && m === 'off');
          const cd = m === 'off' && cool !== null;
          return (
            <button key={m} type="button" class="hkey" data-m={m} data-cool={cd ? '' : undefined} aria-pressed={h.mode === m}
              aria-disabled={no ? 'true' : undefined} aria-busy={busy ? 'true' : undefined} onClick={() => { if (!no && go) onMode(m); }}>
              <i>
                <Icon i={KEY_ICON[m]} />
                {cd
                  ? <svg class="cd" viewBox="0 0 60 60" aria-hidden="true"><circle cx="30" cy="30" r={RK} stroke-dasharray={`${(CK * cool!).toFixed(2)} ${CK.toFixed(2)}`} /></svg>
                  : null}
              </i>
              <span>{modeName(m)}</span>
            </button>
          );
        })}
      </div>
    </div>
  );
}
