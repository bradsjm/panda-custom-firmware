// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Power page helpers: value formats, field parsing, the local draft hook, and the command runner with state reconciliation. */
import { useEffect, useState } from 'preact/hooks';
import { t } from '../i18n';
import { cmd, loadState, refreshCfg } from '../api/http';
import type { PowerSnap, PwrIndicator } from '../api/types';

/* Formats a nullable reading with fixed digits and a unit. Null is unavailable, never zero. */
export const fmtVal = (v: number | null, d: number, u: string): string => (v === null ? t('unavail') : `${v.toFixed(d)} ${u}`);

/* Returns the name of a protection alert word: the known alerts by name, any other word inside the generic alert name. */
export function alertName(a: string): string {
  return a === 'welded_relay' || a === 'meter_fail' ? t(`al_${a}`) : t('al_other', a);
}

/* Returns the words of the status light for an indicator word, or '' when the Power page states the light elsewhere: the AC
 * output node states on and off, the trip and alert notices name a trip and an alert, and the Panda Touch row states pairing and a
 * lost link. Only a firmware update and the hotspot have no other text on the page. */
export function indLabel(k: PwrIndicator): string {
  return k === 'ota' || k === 'hotspot' ? t(`ind_${k}`) : '';
}

/* Returns the status light that the page shows: the reported light, or the firmware update pulse while this page runs an update. The
 * device sends no state document during the upload and restarts after it, so the page shows the update pulse itself, even without a
 * state. Only a trip and an alert outrank the update in the firmware priority (pwr_indicator_logic.c), so they stay. up: true while
 * this page runs a firmware update. A firmware without power.indicator gives undefined. */
export const indShown = (ind: PwrIndicator | undefined, up: boolean): PwrIndicator | undefined => (up && ind !== 'trip' && ind !== 'alert' ? 'ota' : ind);

/* The drawn state of one wire of the Power energy flow map: dark, lit (energized), or lit with moving current (the metered load). */
export type Wire = 'off' | 'on' | 'flow';

/* Returns the wire states of the energy flow map. mains: the wire from Mains to the hub and the bus from the hub to the outputs;
 * ac and usb1: the wires to those outputs. USB2 is always energized, so mains is never off. Only the AC output is metered, so only a
 * valid reading of 1 W or more on a switched-on AC output makes the wires flow. */
export function flowWires(relay: boolean, usb1: boolean, valid: boolean, w: number | null): { mains: Wire; ac: Wire; usb1: Wire } {
  /* flow: the AC output carries a measured load. */
  const flow = relay && valid && w !== null && w >= 1;
  return { mains: flow ? 'flow' : 'on', ac: relay ? (flow ? 'flow' : 'on') : 'off', usb1: usb1 ? 'on' : 'off' };
}

/* The countdown display of Auto power-off: the state word key, whether the digits dim (the countdown does not tick), whether they
 * take the warning color (the last minute of a ticking countdown), and the line beside the state word: the end time ('end'), the
 * Auto power-off gate hint, or none. */
export interface CdView {
  word: 'cd_idle' | 'cd_running' | 'cd_paused';
  dim: boolean;
  warn: boolean;
  line: 'end' | 'cd_gate_h' | null;
}

/* Returns the countdown display for the raw control (0 stop, 1 run, 2 or 3 pause), the Auto power-off gate, the ticking flag, and the
 * shown seconds left. A control-1 countdown that does not tick is held by the gate, which gets its hint, or by the firmware-update
 * freeze, which the update notice explains. Only a ticking countdown with a known time left shows an end time. */
export function cdView(ctl: number, autoOff: boolean, ticking: boolean, left: number | null): CdView {
  if (ctl === 1 && ticking) return { word: 'cd_running', dim: false, warn: left !== null && left < 60, line: left === null ? null : 'end' };
  if (ctl === 1) return { word: 'cd_running', dim: true, warn: false, line: autoOff ? null : 'cd_gate_h' };
  if (ctl === 2 || ctl === 3) return { word: 'cd_paused', dim: true, warn: false, line: null };
  return { word: 'cd_idle', dim: true, warn: false, line: null };
}

/* The round tops of the protection scale without a limit, in W. */
const SCALE_TOPS = [100, 200, 500, 1000, 2000, 3000];

/* Returns the top of the protection scale in W: 1.15 times the highest enabled limit or the peak, whichever is higher, rounded up to
 * 10 W, so every limit tick and the peak tick sit inside the scale; without a limit, the first round top at or above 1.2 times the
 * peak, at most 3000 W. limits: the overpower and sustained-load limits, null or 0 when off; peak: the peak power of the profile, or
 * null. */
export function scaleTop(limits: (number | null)[], peak: number | null): number {
  /* on: the enabled limits; p: the peak with headroom. */
  const on = limits.filter((l): l is number => l !== null && l > 0);
  if (on.length) return Math.ceil((Math.max(...on, peak ?? 0) * 1.15) / 10) * 10;
  const p = (peak ?? 0) * 1.2;
  return SCALE_TOPS.find(n => n >= p) ?? 3000;
}

/* Formats a power reading for the Power hero readout: one decimal below 100 W, whole watts from 100 W. The unit is separate. */
export function wattsText(w: number): string {
  /* r: the reading rounded to one decimal, which decides the format, so 99.96 W reads 100 and not 100.0. */
  const r = Math.round(w * 10) / 10;
  return r < 100 ? r.toFixed(1) : String(Math.round(w));
}

/* The longest age of a meter reading in milliseconds that still counts as fresh (products/pwr/API.md, "power.meter"). */
const METER_FRESH_MS = 3000;

/* Returns the AC load in W while the reading is still fresh, else null. m: the meter of the newest state document; seen: its arrival
 * time, 0 before the first document; now: the current time, both in wall milliseconds. The reading ages after the document arrives,
 * so a silent connection cannot keep an old zero alive: the age in the document plus the time since its arrival must stay below the
 * freshness limit. A clock that went backwards gives null. */
export function freshWatts(m: PowerSnap['meter'], seen: number, now: number): number | null {
  if (!m.valid || m.power_w === null || m.age_s === null || m.age_s < 0 || seen <= 0 || now < seen) return null;
  return m.age_s * 1000 + now - seen < METER_FRESH_MS ? m.power_w : null;
}

/* The load bar of the Power hero against the lowest configured limit: the limit in W, the load in percent of it, the bar fill in
 * percent (the bar ends at the limit, so an overload fills it), and the tone (warn from 80%, bad from 100%). */
export interface Load {
  ref: number;
  pct: number;
  fill: number;
  tone: '' | 'warn' | 'bad';
}

/* Returns the lowest positive limit in W, which trips first, or null without one. */
export function lowLimit(limits: (number | null)[]): number | null {
  /* on: the positive configured limits. */
  const on = limits.filter((l): l is number => l !== null && l > 0);
  return on.length ? Math.min(...on) : null;
}

/* Returns the load bar for a power reading and the configured limits, or null without a reading or without a positive limit. */
export function loadLevel(w: number | null, limits: (number | null)[]): Load | null {
  /* ref: the lowest limit. */
  const ref = lowLimit(limits);
  if (w === null || ref === null) return null;
  return { ref, pct: Math.round((w * 100) / ref), fill: Math.max(0, Math.min(100, (w * 100) / ref)), tone: w >= ref ? 'bad' : w >= ref * 0.8 ? 'warn' : '' };
}

/* Formats whole seconds as h:mm:ss or m:ss. */
export function fmtDur(s: number): string {
  /* h, m: whole hours and minutes; x: the seconds with two digits. */
  const h = Math.floor(s / 3600), m = Math.floor(s / 60) % 60, x = String(s % 60).padStart(2, '0');
  return h ? `${h}:${String(m).padStart(2, '0')}:${x}` : `${m}:${x}`;
}

/* Returns whole seconds as localized parts, such as "1 h" and "30 min", without the zero parts. Zero seconds gives one part. */
export function durParts(s: number): string[] {
  /* h, m, x: whole hours, minutes, and seconds. */
  const h = Math.floor(s / 3600), m = Math.floor(s / 60) % 60, x = s % 60;
  return [h ? t('cd_hr', h) : '', m ? t('min', m) : '', x || !s ? t('cd_sec', x) : ''].filter(Boolean);
}

/* Returns the countdown seconds to display. Only a ticking countdown loses the whole seconds since the state was captured;
 * a frozen one keeps its stored value. The result never drops below zero and is never raised to 1. */
export function cdLeft(stored: number | null, ticking: boolean, elapsedS: number): number | null {
  if (stored === null) return null;
  return ticking ? Math.max(0, stored - Math.max(0, Math.floor(elapsedS))) : stored;
}

/* Parses a typed field: a number from lo to hi, whole unless frac is set. Returns null when the text is not such a number. */
export function num(v: string, lo: number, hi: number, frac?: boolean): number | null {
  /* n: the parsed number, NaN for empty text. */
  const n = v.trim() ? Number(v) : NaN;
  return Number.isFinite(n) && n >= lo && n <= hi && (frac || Number.isInteger(n)) ? n : null;
}

/* Returns the range error of a field: whole numbers or any number. */
export const rangeErr = (lo: number, hi: number, frac?: boolean): string => t(frac ? 'err_num' : 'err_int', lo, hi);

/* One inline result line of a command or a save. */
export interface Line {
  text: string;
  tone: '' | 'bad';
}

/* Command runner of one panel: busy keys, result lines, and run. snap is the power state as text: a pending line clears when it changes.
 * Each key is independent, so one running command never blocks another control, such as Emergency off. */
export function useCommands(snap: string): {
  busy: Record<string, boolean>;
  line: Record<string, Line>;
  run: (key: string, name: string, body?: Record<string, unknown>, withCfg?: boolean, ok?: string) => Promise<boolean>;
} {
  /* busy: the keys with a request in flight; line: the result line per key; pend: the snapshot at each 202 answer. */
  const [busy, setBusy] = useState<Record<string, boolean>>({});
  const [line, setLine] = useState<Record<string, Line>>({});
  const [pend, setPend] = useState<Record<string, string>>({});
  useEffect(() => {
    /* done: the pending keys whose state changed since the 202 answer. */
    const done = Object.keys(pend).filter(x => pend[x] !== snap);
    if (!done.length) return;
    setPend(p => Object.fromEntries(Object.entries(p).filter(([x]) => !done.includes(x))));
    setLine(l => Object.fromEntries(Object.entries(l).filter(([x]) => !done.includes(x))));
  }, [snap]);
  /* Sends one command. The state is read again after an answer or a failure, because an output can already have changed.
   * A 202 answer is accepted, not complete: it reads nothing and waits for the next state. Nothing is retried. */
  const run = async (key: string, name: string, body?: Record<string, unknown>, withCfg?: boolean, ok?: string): Promise<boolean> => {
    /* sync: reads the state, and the settings with withCfg. */
    const sync = (): Promise<unknown> => Promise.all([loadState(), withCfg ? refreshCfg() : 0]).catch(() => 0);
    setBusy(b => ({ ...b, [key]: true }));
    setLine(l => ({ ...l, [key]: { text: '', tone: '' } }));
    try {
      /* r: the command answer. */
      const r = await cmd(name, body);
      if (r.pending) {
        setPend(p => ({ ...p, [key]: snap }));
        setLine(l => ({ ...l, [key]: { text: t('cmd_pending'), tone: '' } }));
      } else {
        if (ok) setLine(l => ({ ...l, [key]: { text: ok, tone: '' } }));
        await sync();
      }
      return true;
    } catch (e) {
      setLine(l => ({ ...l, [key]: { text: (e as Error).message, tone: 'bad' } }));
      await sync();
      return false;
    } finally {
      setBusy(b => ({ ...b, [key]: false }));
    }
  };
  return { busy, line, run };
}
