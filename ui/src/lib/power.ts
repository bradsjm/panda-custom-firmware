// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Power page helpers: value formats, field parsing, the local draft hook, and the command runner with state reconciliation. */
import { useEffect, useState } from 'preact/hooks';
import { t } from '../i18n';
import { cmd, loadState, refreshCfg } from '../api/http';
import type { PwrIndicator } from '../api/types';

/* Formats a nullable reading with fixed digits and a unit. Null is unavailable, never zero. */
export const fmtVal = (v: number | null, d: number, u: string): string => (v === null ? t('unavail') : `${v.toFixed(d)} ${u}`);

/* Returns the name of a protection alert word: the known alerts by name, any other word inside the generic alert name. */
export function alertName(a: string): string {
  return a === 'welded_relay' || a === 'meter_fail' ? t(`al_${a}`) : t('al_other', a);
}

/* Returns the tooltip and accessible name of the header status light for an indicator word. An alert names the first alert. */
export function indLabel(k: PwrIndicator, alerts: string[]): string {
  return k === 'alert' ? t('ind_alert', alertName(alerts[0] ?? '')) : t(`ind_${k}`);
}

/* Formats a power reading for the Power hero readout: one decimal below 100 W, whole watts from 100 W. The unit is separate. */
export function wattsText(w: number): string {
  /* r: the reading rounded to one decimal, which decides the format, so 99.96 W reads 100 and not 100.0. */
  const r = Math.round(w * 10) / 10;
  return r < 100 ? r.toFixed(1) : String(Math.round(w));
}

/* The load bar of the Power hero against the lowest configured limit: the limit in W, the load in percent of it, the bar fill in
 * percent of its scale (1.25 times the limit, so the limit tick sits at 80%), and the tone (warn from 80%, bad from 100%). */
export interface Load {
  ref: number;
  pct: number;
  fill: number;
  tone: '' | 'warn' | 'bad';
}

/* Returns the load bar for a power reading and the configured limits, or null without a reading or without a positive limit. */
export function loadLevel(w: number | null, limits: (number | null)[]): Load | null {
  /* on: the positive configured limits. */
  const on = limits.filter((l): l is number => l !== null && l > 0);
  if (w === null || !on.length) return null;
  /* ref: the lowest limit, which trips first. */
  const ref = Math.min(...on);
  return { ref, pct: Math.round((w * 100) / ref), fill: Math.min(100, (w * 100) / (ref * 1.25)), tone: w >= ref ? 'bad' : w >= ref * 0.8 ? 'warn' : '' };
}

/* Formats whole seconds as h:mm:ss or m:ss. */
export function fmtDur(s: number): string {
  /* h, m: whole hours and minutes; x: the seconds with two digits. */
  const h = Math.floor(s / 3600), m = Math.floor(s / 60) % 60, x = String(s % 60).padStart(2, '0');
  return h ? `${h}:${String(m).padStart(2, '0')}:${x}` : `${m}:${x}`;
}

/* The copy key of the countdown hint. The paused and update-frozen states have no hint, because the row shows them. */
export type CdHint = 'cd_h' | 'cd_gate_h' | 'cd_idle_h';

/* Returns the countdown seconds to display. Only a ticking countdown loses the whole seconds since the state was captured;
 * a frozen one keeps its stored value. The result never drops below zero and is never raised to 1. */
export function cdLeft(stored: number | null, ticking: boolean, elapsedS: number): number | null {
  if (stored === null) return null;
  return ticking ? Math.max(0, stored - Math.max(0, Math.floor(elapsedS))) : stored;
}

/* Returns the hint key of the countdown row, or null. A control-1 countdown that does not tick is held either by the auto
 * power-off gate or by the firmware-update freeze. Only the gate gets a hint, because the reader can change it. */
export function cdHint(ctl: number, autoOff: boolean, ticking: boolean): CdHint | null {
  if (ctl === 1) return ticking ? 'cd_h' : autoOff ? null : 'cd_gate_h';
  return ctl === 0 ? 'cd_idle_h' : null;
}

/* Parses a typed field: a number from lo to hi, whole unless frac is set. Returns null when the text is not such a number. */
export function num(v: string, lo: number, hi: number, frac?: boolean): number | null {
  /* n: the parsed number, NaN for empty text. */
  const n = v.trim() ? Number(v) : NaN;
  return Number.isFinite(n) && n >= lo && n <= hi && (frac || Number.isInteger(n)) ? n : null;
}

/* Returns the range error of a field: whole numbers or any number. */
export const rangeErr = (lo: number, hi: number, frac?: boolean): string => t(frac ? 'err_num' : 'err_int', lo, hi);

/* A local draft of saved values: the edited values, its flags, and its actions. */
export interface Draft<T> {
  /* The edited values. */
  d: T;
  /* True when the edited values differ from the saved values that the draft started from. */
  dirty: boolean;
  /* True when the saved values changed elsewhere during an edit. */
  moved: boolean;
  /* Changes some edited values. */
  set: (p: Partial<T>) => void;
  /* Starts again from the current saved values. */
  reset: () => void;
  /* Takes the saved values after a successful save, which already reloaded them. */
  done: () => void;
}

/* Keeps a local draft of saved values. A settings refresh does not overwrite a dirty draft; it marks it moved instead. */
export function useDraft<T extends object>(saved: T): Draft<T> {
  /* k: the saved values as text; v: the draft base and the edited values. */
  const k = JSON.stringify(saved);
  const [v, setV] = useState({ b: k, d: saved });
  /* dirty: the edits differ from the base. */
  const dirty = JSON.stringify(v.d) !== v.b;
  useEffect(() => {
    if (!dirty || !v.b) setV({ b: k, d: saved });
  }, [k, v.b]);
  return {
    d: v.d,
    dirty,
    moved: dirty && !!v.b && v.b !== k,
    set: p => setV({ b: v.b, d: { ...v.d, ...p } }),
    reset: () => setV({ b: k, d: saved }),
    done: () => setV({ b: '', d: v.d }),
  };
}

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
