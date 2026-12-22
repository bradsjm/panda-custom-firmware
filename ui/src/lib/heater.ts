// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Pure heater-page helpers: the status text keys of each operating state and reason, the notice stack order, the graph history
 * buffer, the chamber trend, the graph geometry, and the material class defaults. No store, i18n, or DOM access, so bun test covers
 * them directly. */
import type { HeaterPoint, HeaterSnap, MatCls } from '../api/types';

/* The status title key, the line key or null, and the action id or null of one operating state and reason (UI contract 3.3). */
export interface StatusKeys {
  title: string;
  line: string | null;
  /* The second line after the first one, for a cooldown that names why it cools. */
  line2: string | null;
  act: 'connect' | 'rearm' | 'dry' | null;
}

/* The line key and the action of each auto_wait, filter, heating, and hold reason. The bed and material reasons (idle, bed_low,
 * below_heat, material_off, material_unknown, old_relay, unconfirmed, job_lock) have no line: the Auto chain shows the bed scale
 * and what Auto does with the material, and the old relay has its own notice. */
const LINES: Record<string, [string, StatusKeys['act']]> = {
  no_printer: ['ht_r_no_printer', 'connect'], link: ['ht_r_link', null], reconnect: ['ht_r_reconnect', null],
  rearm: ['ht_r_rearm', 'rearm'], target_zero: ['ht_r_target_zero', null], pause: ['ht_r_pause', null],
};
/* The hold reasons whose display differs from the waiting line of the same reason. A null line leaves the line to the title. */
const HOLD: Record<string, [string | null, StatusKeys['act']]> = {
  link: ['ht_r_hold_link', null], stale: ['ht_r_hold_stale', null], reconnect: ['ht_r_hold_reconnect', null], error: ['ht_r_hold_error', null],
  dry_ready: [null, 'dry'], dry_done: [null, 'dry'],
};
/* The title key of each operating state. */
const TITLES: Record<string, string> = {
  off: 'ht_op_off', auto_wait: 'ht_op_wait', filter: 'ht_op_filter', heating: 'ht_op_heat', hold: 'ht_op_hold',
  purge: 'ht_op_purge', cooldown: 'ht_op_cool', fault: 'ht_op_fault', update: 'ht_op_update',
};

/* Returns the status keys of an operating state and reason. An unknown reason gives the title and no line; an unknown state gives
 * the unknown title. */
export function statusKeys(op: string, reason: string, printerLive = false): StatusKeys {
  /* k: the result without a line. */
  const k: StatusKeys = { title: TITLES[op] ?? 'unknown', line: null, line2: null, act: null };
  /* A live printer can still leave Auto without a current bed measurement. */
  if (printerLive && reason === 'stale' && (op === 'hold' || op === 'filter')) return { ...k, line: 'ht_r_bed_stale' };
  /* pick: the line and action from a table. */
  const pick = (r: [string | null, StatusKeys['act']] | undefined): StatusKeys => (r ? { ...k, line: r[0], act: r[1] } : k);
  switch (op) {
    case 'hold':
      if (reason === 'dry_ready') return { ...pick(HOLD[reason]), title: 'ht_op_dry_ready' };
      if (reason === 'dry_done') return { ...pick(HOLD[reason]), title: 'ht_op_dry_done' };
      return pick(HOLD[reason] ?? LINES[reason]);
    case 'purge':
      /* The purge and the cooldown both end with the filter fan stop. */
      return reason === 'purge' ? { ...k, line: 'ht_r_cool' } : k;
    case 'cooldown':
      if (reason === 'dry_done') return { ...k, line: 'ht_r_dry_done', line2: 'ht_r_cool' };
      return reason === 'cooldown' ? { ...k, line: 'ht_r_cool' } : k;
    case 'fault':
      /* The fault notice carries the fault text and the header carries Turn off, so the status shows the title only. */
      return k;
    case 'update':
      /* The update notice states that heating is off and the mode resumes. */
      return k;
    case 'auto_wait': case 'filter': case 'heating':
      return pick(LINES[reason]);
    default:
      return k;
  }
}

/* One notice of the heater notice stack (UI contract 7.1), N1 first. */
export type NoticeId = 'fault' | 'owner' | 'inhibit' | 'offline' | 'update' | 'error' | 'link' | 'info'
  | 'old_relay' | 'filter_persist' | 'filter_due';
/* The inputs of the notice stack. */
export interface NoticeIn {
  fault: string | null;
  inhibit: string | null;
  reach: boolean;
  ota: boolean;
  /* The printer link of a bound printer, or null without a binding. */
  link: string | null;
  /* True when the printer data comes from an older relay without material data. */
  oldRelay: boolean;
  filterPersist: boolean;
  filterDue: boolean;
  /* The dismissed notices. */
  dismissed: ReadonlySet<NoticeId>;
}
/* The inhibits that show the safety notice N5. */
const SAFETY = ['sensor', 'strap', 'timer'];
/* The inhibits of the printer error notice N8 and the printer info notice N10. */
const PR_ERR = ['error', 'rearm'];
const PR_INFO = ['pause', 'reconnect'];

/* Returns the notices to show, in priority order, and the count of folded lower notices. At most 3 show. */
export function notices(n: NoticeIn): { show: NoticeId[]; more: number } {
  /* all: every applicable notice in priority order. */
  const all: NoticeId[] = [];
  if (n.fault === 'owner') all.push('owner');
  else if (n.fault) all.push('fault');
  if (n.inhibit && SAFETY.includes(n.inhibit)) all.push('inhibit');
  if (!n.reach) all.push('offline');
  if (n.ota || n.inhibit === 'update') all.push('update');
  if (n.inhibit && PR_ERR.includes(n.inhibit)) all.push('error');
  if (n.link && ['offline', 'auth_failed', 'stale'].includes(n.link)) all.push('link');
  else if (n.inhibit === 'stale' || n.inhibit === 'link') all.push('link');
  if (n.inhibit && PR_INFO.includes(n.inhibit)) all.push('info');
  if (n.oldRelay && !n.dismissed.has('old_relay')) all.push('old_relay');
  if (!n.filterPersist) all.push('filter_persist');
  if (n.filterDue && !n.dismissed.has('filter_due')) all.push('filter_due');
  /* Reorders N4 (owner) after N3, as the stack lists it. */
  all.sort((a, b) => ORDER.indexOf(a) - ORDER.indexOf(b));
  return { show: all.slice(0, 3), more: Math.max(0, all.length - 3) };
}
/* The stack priority, N1 to N13. */
const ORDER: NoticeId[] = ['fault', 'owner', 'inhibit', 'offline', 'update', 'error', 'link', 'info', 'old_relay',
  'filter_persist', 'filter_due'];

/* One held second. missing marks a second that the page never received. The device reports a failed sensor as null temperatures in a
 * real point, so null alone does not mean missing. */
export interface HistPoint extends HeaterPoint {
  missing?: true;
}
/* The graph history held in memory: the boot id and the points by contiguous sequence, oldest first. */
export interface Hist {
  boot: number | null;
  pts: HistPoint[];
}
/* The points that the graph holds at most. */
export const HIST_MAX = 600;
/* Returns a gap point for a sequence. */
const gap = (s: number): HistPoint => ({ s, c: null, e: null, t: null, f: 0, missing: true });

/* Adds the newest point of a state document. The next sequence appends; a later one appends gap points for the missing seconds,
 * then the point, and asks for a backfill; an older or equal one changes nothing. A boot id change clears the history first and asks
 * for a reload. Returns the new history and whether a backfill from the old last sequence is needed. */
export function addPoint(h: Hist, boot: number, p: HeaterPoint): { h: Hist; fill: number | null } {
  if (h.boot !== boot) return { h: { boot, pts: [p] }, fill: -1 };
  /* last: the newest held sequence. */
  const last = h.pts.length ? h.pts[h.pts.length - 1].s : null;
  if (last === null) return { h: { boot, pts: [p] }, fill: null };
  if (p.s <= last) return { h, fill: null };
  /* miss: the missing sequences between the newest held point and this one, capped by the retention. */
  const miss = Math.min(p.s - last - 1, HIST_MAX);
  /* add: the gap points and the point. */
  const add: HistPoint[] = [];
  for (let s = p.s - miss; s < p.s; s++) add.push(gap(s));
  add.push(p);
  return { h: { boot, pts: [...h.pts, ...add].slice(-HIST_MAX) }, fill: miss ? last : null };
}

/* Merges history points: a returned point replaces the held point of its sequence, older and newer points join the held range, and
 * every missing sequence between the oldest and the newest point is a gap point. A different boot id replaces the history with the
 * returned points. At most HIST_MAX newest points stay. */
export function mergeHist(h: Hist, boot: number, pts: HeaterPoint[]): Hist {
  /* by: every point by sequence, the held points first so that a returned point replaces them. */
  const by = new Map<number, HistPoint>();
  for (const p of h.boot === boot ? h.pts : []) by.set(p.s, p);
  for (const p of pts) by.set(p.s, p);
  if (!by.size) return { boot, pts: [] };
  /* top: the newest sequence; lo: the oldest kept sequence. */
  const top = Math.max(...by.keys());
  const lo = Math.max(Math.min(...by.keys()), top - HIST_MAX + 1);
  /* out: the contiguous range with gap points. */
  const out: HistPoint[] = [];
  for (let s = lo; s <= top; s++) out.push(by.get(s) ?? gap(s));
  return { boot, pts: out };
}

/* Returns the y-axis bottom and top of the visible values: bottom at most 20, top at least 60, on 10 °C steps with 2 °C headroom. */
export function yAxis(vals: number[]): [number, number] {
  if (!vals.length) return [20, 60];
  return [Math.min(20, Math.floor(Math.min(...vals) / 10) * 10), Math.max(60, Math.ceil((Math.max(...vals) + 2) / 10) * 10)];
}

/* The points of the trend: 30 s between the first and the last one. */
const TREND_PTS = 31;
/* The smallest chamber change over the trend time that counts as a direction, in tenths of a °C. */
const TREND_MIN = 3;

/* Returns the direction of the chamber temperature over the last 30 s: 1 rising, -1 falling, 0 steady, or null when it is unknown. It
 * needs a valid chamber reading and a history of the same boot whose newest 31 points end at the newest state sequence, follow each
 * other second by second, and all hold a chamber reading. */
export function chamberTrend(hist: Hist, h: Pick<HeaterSnap, 'boot_id' | 'seq' | 'chamber'>): -1 | 0 | 1 | null {
  /* p: the newest points. */
  const p = hist.pts.slice(-TREND_PTS);
  if (hist.boot !== h.boot_id || !h.chamber.valid || p.length < TREND_PTS || p[TREND_PTS - 1].s !== h.seq) return null;
  if (p.some((x, i) => x.c === null || x.s !== p[0].s + i)) return null;
  /* d: the change in tenths of a °C, from the readings as the page shows them. */
  const d = Math.round(p[TREND_PTS - 1].c! * 10) - Math.round(p[0].c! * 10);
  return d >= TREND_MIN ? 1 : d <= -TREND_MIN ? -1 : 0;
}

/* Returns the heater and blower share of the received seconds in whole percent, or null when the page received none of them. */
export function duty(pts: HistPoint[]): [number, number] | null {
  /* n: the received seconds; h, b: the ones with the heater and the blower applied. */
  let n = 0, h = 0, b = 0;
  for (const p of pts) {
    if (p.missing) continue;
    n++;
    if (p.f & 1) h++;
    if (p.f & 2) b++;
  }
  return n ? [Math.round((h * 100) / n), Math.round((b * 100) / n)] : null;
}

/* Returns the runs of missing seconds as [start index, length]. */
export function missRuns(pts: HistPoint[]): [number, number][] {
  /* out: the runs. */
  const out: [number, number][] = [];
  pts.forEach((p, i) => {
    if (!p.missing) return;
    /* r: the newest run, which this second extends when it follows it. */
    const r = out[out.length - 1];
    if (r && r[0] + r[1] === i) r[1]++;
    else out.push([i, 1]);
  });
  return out;
}

/* Returns the y of a value in a plot 100 high, from bottom at 100 to top at 0. */
export const plotY = (v: number, top: number, bottom: number): number => +(100 - ((v - bottom) / (top - bottom || 1)) * 100).toFixed(2);

/* Returns the SVG path of the area between two series: one closed shape per run of seconds where both have a value, along a and back
 * along b. Lines that cross give a shape that crosses itself, so the caller fills it with the even-odd rule. Point i sits at x0 + i. */
export function gapPath(a: (number | null)[], b: (number | null)[], x0: number, top: number, bottom: number): string {
  /* d: the path; run: the index where the current run started, or -1 outside a run. */
  let d = '';
  let run = -1;
  for (let i = 0; i <= a.length; i++) {
    /* on: both series have a value; the index after the last point closes an open run. */
    const on = i < a.length && a[i] !== null && b[i] !== null;
    if (on && run < 0) run = i;
    if (on || run < 0) continue;
    if (i - run > 1) {
      /* fwd, back: the points along a, and along b in reverse. */
      const fwd: string[] = [], back: string[] = [];
      for (let j = run; j < i; j++) {
        fwd.push(`${x0 + j} ${plotY(a[j]!, top, bottom)}`);
        back.unshift(`${x0 + j} ${plotY(b[j]!, top, bottom)}`);
      }
      d += `M${fwd.join('L')}L${back.join('L')}Z`;
    }
    run = -1;
  }
  return d;
}

/* Returns the label positions for line ends at ys in a plot 100 high, in the same order: each label stays at its line end unless a
 * label above it is closer than min, which pushes it down; labels that pass the lower edge push back up. Every label keeps half of
 * min to both edges. */
export function spreadLabels(ys: number[], min: number): number[] {
  /* at: the label indexes from top to bottom; out: the positions. */
  const at = ys.map((_, i) => i).sort((i, j) => ys[i] - ys[j] || i - j);
  const out = [...ys];
  /* lim: the highest allowed position of the next label. */
  let lim = min / 2;
  for (const i of at) {
    out[i] = Math.max(lim, out[i]);
    lim = out[i] + min;
  }
  lim = 100 - min / 2;
  for (const i of at.reverse()) {
    out[i] = Math.min(lim, out[i]);
    lim = out[i] - min;
  }
  return out;
}

/* Returns the SVG path of one output band: one unit-high rectangle per run of seconds with the output bit set, starting at x0. */
export function bandPath(pts: HeaterPoint[], bit: number, x0: number): string {
  /* d: the path; run: the index where the current run started, or -1 outside a run. */
  let d = '';
  let run = -1;
  for (let i = 0; i <= pts.length; i++) {
    /* on: the bit is set at this second; the index after the last point closes an open run. */
    const on = i < pts.length && (pts[i].f & bit) !== 0;
    if (on && run < 0) run = i;
    if (!on && run >= 0) {
      d += `M${x0 + run} 0h${i - run}v1h${run - i}z`;
      run = -1;
    }
  }
  return d;
}

/* The material classes in table order. */
export const CLASSES: MatCls[] = ['pla', 'petg', 'tpu', 'abs', 'asa', 'pc', 'pa', 'other'];
/* The default heat setting and temperature of each material class (system contract 2.2). */
export const CLASS_DEFAULTS: Record<MatCls, { heat: boolean; target_c: number }> = {
  pla: { heat: false, target_c: 35 }, petg: { heat: false, target_c: 40 }, tpu: { heat: false, target_c: 35 }, abs: { heat: true, target_c: 45 },
  asa: { heat: true, target_c: 45 }, pc: { heat: true, target_c: 55 }, pa: { heat: true, target_c: 50 }, other: { heat: false, target_c: 40 },
};
/* Returns the shown class name: the upper-case code, or null for Other, which has a translated name. */
export const clsName = (c: string): string | null => (c === 'other' ? null : c.toUpperCase());
