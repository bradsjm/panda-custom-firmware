// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The thermostat of the Heater page, the dark stage of its console: the dial and the controls. The dial is a 270° ring from 15 to
 * 60 °C that fills to the chamber reading, a knob at the effective target, an inner ring for the drying time, and the chamber
 * reading, the operation word, and the effective target in the center. The controls are the Off | Auto | On | Dry mode control and,
 * in Auto and On, the temperature stepper. From 640px the controls sit beside the dial; below it they stack under the dial.
 * Heater build only.
 * Contract: the stepper edits the shared target (heater.target_c), the chamber temperature limit in Auto and the target in On, and
 * saves 800 ms after the last press; in Dry the preset sets the target, and Off has no target. A mode segment sends heater_mode:
 * auto, on, and dry select the mode and switch it on, off is the Off path that also clears a latched fault (products/breath/API.md).
 * The segments show only the reported mode. */
import type { JSX } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import { t, type Key } from '../i18n';
import { saveCfg } from '../api/http';
import type { HeaterSettings, HeaterSnap } from '../api/types';
import { reach } from '../store';
import { modeName } from './HeaterBits';
import { Seg } from './Seg';
import { toast } from './Toast';

/* The ring radius and its circumference in viewBox units, and the 270° length of the scale arc. */
const R = 86, C0 = 2 * Math.PI * R, ARC = C0 * 0.75;
/* The inner drying ring radius and its circumference. */
const RD = 70, CD = 2 * Math.PI * RD;
/* The dial scale in °C: the lowest shown value, and the highest target (breath_board.h BREATH_TARGET_MAX_C). */
const LO = 15, HI = 60;
/* The modes of the mode control: Off, then the panel keys of the unit in their order. */
const MODES = ['off', 'auto', 'on', 'dry'] as const;
/* One mode of the mode control. */
type DialMode = typeof MODES[number];
/* The label and hint keys of the stepper in the modes that have one. */
const SET: Partial<Record<string, [Key, Key]>> = { auto: ['ht_lim_l', 'ht_lim_h'], on: ['ht_target_l', 'ht_target_h'] };
/* Returns the position of a temperature on the dial scale, 0 to 1, clamped. */
const frac = (c: number): number => Math.max(0, Math.min(1, (c - LO) / (HI - LO)));

/* The thermostat. h, C: the heater state and settings; title: the operation word, with the last-known prefix while the device does
 * not answer; off: true while the controls are unavailable (no answer or an update); fault: true while a fault is latched, so the
 * firmware keeps heat off until the Off path and only Off stays available; busy: true while a mode command runs; onMode: sends a
 * mode. */
export function HeaterDial({ h, C, title, off, fault, busy, onMode }: {
  h: HeaterSnap;
  C: HeaterSettings;
  title: string;
  off: boolean;
  fault: boolean;
  busy: boolean;
  onMode: (m: DialMode) => void;
}): JSX.Element {
  /* tgt: the shown target; st: the target save status; timer: the save delay, or 0. */
  const [tgt, setTgt] = useState(C.heater.target_c);
  const [st, setSt] = useState<'' | 'saving' | 'saved' | 'bad'>('');
  const timer = useRef(0);
  useEffect(() => () => clearTimeout(timer.current), []);
  /* Follows a target saved elsewhere, unless a save runs or waits. */
  useEffect(() => {
    if (st !== 'saving' && !timer.current) setTgt(C.heater.target_c);
  }, [C.heater.target_c]);
  /* Changes the target by d, from 0 to 60 °C, and saves it 800 ms after the last press. */
  const step = (d: number): void => {
    /* n: the new target. */
    const n = Math.max(0, Math.min(60, tgt + d));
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
  /* chOk: the chamber reading is valid; fc: its dial position; ft: the effective target position, or null without a target; fd: the
   * elapsed share of a running drying timer, or null; set: the stepper label and hint keys of the mode, or undefined. */
  const chOk = h.chamber.valid && h.chamber.c !== null;
  const fc = chOk ? frac(h.chamber.c!) : 0;
  const ft = h.target.eff_c === null ? null : frac(h.target.eff_c);
  const fd = h.dry.running && h.dry.total_s ? (h.dry.total_s - (h.dry.left_s ?? 0)) / h.dry.total_s : null;
  const set = SET[h.mode];
  /* a: the knob angle in radians, clockwise from the positive x axis. */
  const a = ft === null ? 0 : ((135 + 270 * ft) * Math.PI) / 180;
  return (
    <div class="hstage" data-stale={reach.value ? undefined : ''}>
      <div class="hdial">
        {/* The rings repeat the readout and the target for the eye only: the fill in --heat while the unit heats, else in --data. */}
        <svg viewBox="0 0 200 200" aria-hidden="true">
          <circle class="dt" cx="100" cy="100" r={R} stroke-dasharray={`${ARC.toFixed(2)} ${C0.toFixed(2)}`} transform="rotate(135 100 100)" />
          {chOk && fc > 0
            ? <circle class="df" data-heat={h.op === 'heating' ? '' : undefined} cx="100" cy="100" r={R} stroke-dasharray={`${(ARC * fc).toFixed(2)} ${C0.toFixed(2)}`} transform="rotate(135 100 100)" />
            : null}
          {fd === null
            ? null
            : (
              <>
                <circle class="dr" cx="100" cy="100" r={RD} />
                <circle class="drf" cx="100" cy="100" r={RD} stroke-dasharray={`${(CD * fd).toFixed(2)} ${CD.toFixed(2)}`} transform="rotate(-90 100 100)" />
              </>
            )}
          {ft === null ? null : <circle class="dk" cx={(100 + R * Math.cos(a)).toFixed(2)} cy={(100 + R * Math.sin(a)).toFixed(2)} r="9" />}
        </svg>
        <div class="hdmid">
          <span class="pct" aria-describedby="htLine">{chOk ? <>{h.chamber.c!.toFixed(1)}<small>°C</small></> : '--'}</span>
          <h2>{title}</h2>
          {/* The effective target names the knob: the material temperature up to the limit in Auto, the target in On, the preset in Dry. */}
          {h.target.eff_c === null ? null : <span class="hdlbl">{t('ht_tgt_v', h.target.eff_c)}</span>}
        </div>
        <div class="hdends" aria-hidden="true"><span>{`${LO} °C`}</span><span>{`${HI} °C`}</span></div>
      </div>
      <div class="hctl">
        <Seg class="wide" role="group" aria-label={t('hm_group')} data-fault={fault ? '' : undefined}>
          {MODES.map(m => {
            /* no: a press does nothing: the controls are unavailable, a mode command runs, or a fault blocks every mode but Off;
             * go: the press changes the state: another mode, or Off while a fault is latched, which the Off path clears. */
            const no = off || busy || (fault && m !== 'off');
            const go = h.mode !== m || (fault && m === 'off');
            return (
              <button key={m} type="button" aria-pressed={h.mode === m} aria-disabled={no ? 'true' : undefined} aria-busy={busy ? 'true' : undefined}
                onClick={() => { if (!no && go) onMode(m); }}>
                {modeName(m)}
              </button>
            );
          })}
        </Seg>
        {set
          ? (
            <div class="hset">
              <div class="hsetl">
                <span id="htSetL">{t(set[0])}</span>
                <span class="msg" role="status">{st === 'saving' ? t('saving') : st === 'saved' ? t('saved') : st === 'bad' ? t('ht_not_saved') : ''}</span>
              </div>
              <span class="stepper" role="group" aria-labelledby="htSetL" aria-describedby="htSetH">
                <button type="button" aria-label={t('ht_dec')} disabled={off || tgt <= 0} onClick={() => step(-1)}>−</button>
                <output>{`${tgt} °C`}</output>
                <button type="button" aria-label={t('ht_inc')} disabled={off || tgt >= 60} onClick={() => step(1)}>+</button>
              </span>
              <p class="hdhint" id="htSetH">{t(set[1])}</p>
            </div>
          )
          : null}
      </div>
    </div>
  );
}
