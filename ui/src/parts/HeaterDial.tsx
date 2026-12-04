// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The thermostat dial of the Heater page, the dark stage of its console: a 270° ring from 15 to 60 °C that fills to the chamber
 * reading, a knob at the effective target, an inner ring for the drying time, the chamber reading and the operation word in the
 * center, the target stepper, and the Auto | On | Dry mode control. Heater build only.
 * Contract: the stepper edits the shared target (heater.target_c), the maximum in Auto and the target in On, and saves 800 ms after
 * the last press; in Dry the preset sets the target, so the dial shows it without a stepper. A mode segment sends heater_mode, which
 * selects the mode and switches it on (products/breath/API.md); while the unit is off no segment is pressed, and Turn off is the
 * header stop. The segments show only the reported mode. */
import type { JSX } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import { t } from '../i18n';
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
/* The modes of the mode control, in the order of the panel keys of the unit. */
const MODES = ['auto', 'on', 'dry'] as const;
/* Returns the position of a temperature on the dial scale, 0 to 1, clamped. */
const frac = (c: number): number => Math.max(0, Math.min(1, (c - LO) / (HI - LO)));

/* The thermostat dial. h, C: the heater state and settings; title: the operation word, with the last-known prefix while the device
 * does not answer; off: true while the controls are unavailable (no answer or an update); fault: true while a fault is latched, so
 * the firmware keeps heat off until the fault clears and the mode buttons are disabled; busy: true while a mode command runs; onMode: sends a mode. */
export function HeaterDial({ h, C, title, off, fault, busy, onMode }: {
  h: HeaterSnap;
  C: HeaterSettings;
  title: string;
  off: boolean;
  fault: boolean;
  busy: boolean;
  onMode: (m: 'auto' | 'on' | 'dry') => void;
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
  /* chOk: the chamber reading is valid; fc: its dial position; ft: the effective target position, or null without a target; dry:
   * Dry is the mode or the selected mode while off; fd: the elapsed share of a running drying timer, or null. */
  const chOk = h.chamber.valid && h.chamber.c !== null;
  const fc = chOk ? frac(h.chamber.c!) : 0;
  const ft = h.target.eff_c === null ? null : frac(h.target.eff_c);
  const dry = h.mode === 'dry' || (h.selected === 'dry' && h.mode === 'off');
  const fd = h.dry.running && h.dry.total_s ? (h.dry.total_s - (h.dry.left_s ?? 0)) / h.dry.total_s : null;
  /* a: the knob angle in radians, clockwise from the positive x axis. */
  const a = ft === null ? 0 : ((135 + 270 * ft) * Math.PI) / 180;
  /* noMode: true while a mode press does nothing: the controls are unavailable, a fault is latched, or a mode command runs. */
  const noMode = off || fault || busy;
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
          {dry
            ? <span class="hdlbl">{t('hd_tgt_v', h.dry.target_c)}</span>
            : (
              <>
                <span class="stepper">
                  <button type="button" aria-label={t('ht_dec')} aria-describedby="htTgtH" disabled={off || tgt <= 0} onClick={() => step(-1)}>−</button>
                  <output>{`${tgt} °C`}</output>
                  <button type="button" aria-label={t('ht_inc')} aria-describedby="htTgtH" disabled={off || tgt >= 60} onClick={() => step(1)}>+</button>
                </span>
                <span class="hdlbl">{t(h.selected === 'on' ? 'ht_target_l' : 'ht_cap_l')}</span>
                <span class="msg" role="status">{st === 'saving' ? t('saving') : st === 'saved' ? t('saved') : st === 'bad' ? t('ht_not_saved') : ''}</span>
              </>
            )}
        </div>
        <div class="hdends" aria-hidden="true"><span>{`${LO} °C`}</span><span>{`${HI} °C`}</span></div>
      </div>
      {/* The hint of the stepper keeps the facts that 0 °C runs the blower only or turns heating off, and what the maximum caps. */}
      {dry ? null : <p class="hdhint" id="htTgtH">{t(h.selected === 'on' ? 'ht_target_h' : 'ht_cap_h')}</p>}
      <Seg role="group" aria-label={t('hm_group')} data-fault={fault ? '' : undefined}>
        {MODES.map(m => (
          <button key={m} type="button" aria-pressed={h.mode === m} aria-disabled={noMode ? 'true' : undefined} aria-busy={busy ? 'true' : undefined}
            onClick={() => { if (!noMode && h.mode !== m) onMode(m); }}>
            {modeName(m)}
          </button>
        ))}
      </Seg>
    </div>
  );
}
