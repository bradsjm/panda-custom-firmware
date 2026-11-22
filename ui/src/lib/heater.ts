/* Pure heater-page helpers: the status text keys of each operating state and reason, the notice stack order, the graph history
 * buffer, the graph y-axis, and the material class defaults. No store, i18n, or DOM access, so bun test covers them directly. */
import type { HeaterPoint, MatCls } from '../api/types';

/* The status title key, the line key or null, and the action id or null of one operating state and reason (UI contract 3.3). */
export interface StatusKeys {
  title: string;
  line: string | null;
  /* The second line after the first one, for a cooldown that names why it cools. */
  line2: string | null;
  act: 'connect' | 'material' | 'relay' | 'rearm' | 'dry' | 'clear' | null;
}

/* The line key and the action of each auto_wait, filter, prerun, heating, and hold reason. */
const LINES: Record<string, [string, StatusKeys['act']]> = {
  no_printer: ['ht_r_no_printer', 'connect'], link: ['ht_r_link', null], reconnect: ['ht_r_reconnect', null],
  idle: ['ht_r_idle', null], bed_low: ['ht_r_bed_low', null], rearm: ['ht_r_rearm', 'rearm'], cap: ['ht_r_cap', 'rearm'],
  below_heat: ['ht_r_below_heat', null], material_off: ['ht_r_material_off', 'material'], material_unknown: ['ht_r_material_unknown', null],
  old_relay: ['ht_r_old_relay', 'relay'], unconfirmed: ['ht_r_unconfirmed', null], job_lock: ['ht_r_job_lock', null],
  target_zero: ['ht_r_target_zero', null], prerun: ['ht_r_prerun', null], rising: ['ht_r_rising', null], at_target: ['ht_r_at_target', null],
  foldback: ['ht_r_foldback', null], pause: ['ht_r_pause', null],
};
/* The hold reasons whose line differs from the waiting line of the same reason. */
const HOLD: Record<string, [string, StatusKeys['act']]> = {
  link: ['ht_r_hold_link', null], stale: ['ht_r_hold_stale', null], reconnect: ['ht_r_hold_reconnect', null], error: ['ht_r_hold_error', null],
  unbound: ['ht_r_unbound', null], dry_ready: ['ht_r_dry_ready', 'dry'], dry_done: ['ht_r_dry_done', 'dry'],
};
/* The title key of each operating state. */
const TITLES: Record<string, string> = {
  off: 'ht_op_off', auto_wait: 'ht_op_wait', filter: 'ht_op_filter', prerun: 'ht_op_prerun', heating: 'ht_op_heat', hold: 'ht_op_hold',
  purge: 'ht_op_purge', cooldown: 'ht_op_cool', fault: 'ht_op_fault', update: 'ht_op_update',
};

/* Returns the status keys of an operating state and reason. An unknown reason gives the title and no line; an unknown state gives
 * the unknown title. */
export function statusKeys(op: string, reason: string): StatusKeys {
  /* k: the result without a line. */
  const k: StatusKeys = { title: TITLES[op] ?? 'unknown', line: null, line2: null, act: null };
  /* pick: the line and action from a table. */
  const pick = (r: [string, StatusKeys['act']] | undefined): StatusKeys => (r ? { ...k, line: r[0], act: r[1] } : k);
  switch (op) {
    case 'off':
      return reason === 'update_failed' ? { ...k, line: 'ht_r_update_failed' } : reason === 'user' ? { ...k, line: 'ht_r_off' } : k;
    case 'hold':
      if (reason === 'dry_ready') return { ...pick(HOLD[reason]), title: 'ht_op_dry_ready' };
      if (reason === 'dry_done') return { ...pick(HOLD[reason]), title: 'ht_op_dry_done' };
      return pick(HOLD[reason] ?? LINES[reason]);
    case 'purge':
      return reason === 'purge' ? { ...k, line: 'ht_r_purge' } : k;
    case 'cooldown':
      if (reason === 'dry_done') return { ...k, line: 'ht_r_dry_done', line2: 'ht_r_cool' };
      if (reason === 'cap') return { ...k, line: 'ht_r_cap', line2: 'ht_r_cool' };
      return reason === 'cooldown' ? { ...k, line: 'ht_r_cool' } : k;
    case 'fault':
      return { ...k, line: 'ht_r_fault', act: 'clear' };
    case 'update':
      return { ...k, line: 'ht_r_update' };
    case 'auto_wait': case 'filter': case 'prerun': case 'heating':
      return pick(LINES[reason]);
    default:
      return k;
  }
}

/* One notice of the heater notice stack (UI contract 7.1), N1 first. */
export type NoticeId = 'welded' | 'fault' | 'fault_persist' | 'owner' | 'inhibit' | 'offline' | 'update' | 'error' | 'link' | 'info'
  | 'old_relay' | 'filter_persist' | 'filter_due';
/* The inputs of the notice stack. */
export interface NoticeIn {
  fault: string | null;
  faultPersist: boolean;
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
const SAFETY = ['sensor', 'strap', 'timer', 'watchdog'];
/* The inhibits of the printer error notice N8 and the printer info notice N10. */
const PR_ERR = ['error', 'rearm'];
const PR_INFO = ['pause', 'reconnect', 'cap'];

/* Returns the notices to show, in priority order, and the count of folded lower notices. At most 3 show; the welded fault always
 * shows. */
export function notices(n: NoticeIn): { show: NoticeId[]; more: number } {
  /* all: every applicable notice in priority order. */
  const all: NoticeId[] = [];
  if (n.fault === 'welded') all.push('welded');
  else if (n.fault === 'owner') all.push('owner');
  else if (n.fault) all.push('fault');
  if (n.fault && !n.faultPersist) all.push('fault_persist');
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
const ORDER: NoticeId[] = ['welded', 'fault', 'fault_persist', 'owner', 'inhibit', 'offline', 'update', 'error', 'link', 'info', 'old_relay',
  'filter_persist', 'filter_due'];

/* The graph history held in memory: the boot id and the points by contiguous sequence, oldest first. */
export interface Hist {
  boot: number | null;
  pts: HeaterPoint[];
}
/* The points that the graph holds at most. */
export const HIST_MAX = 600;
/* Returns a gap point for a sequence. */
const gap = (s: number): HeaterPoint => ({ s, c: null, e: null, t: null, f: 0 });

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
  const add: HeaterPoint[] = [];
  for (let s = p.s - miss; s < p.s; s++) add.push(gap(s));
  add.push(p);
  return { h: { boot, pts: [...h.pts, ...add].slice(-HIST_MAX) }, fill: miss ? last : null };
}

/* Merges history points: a returned point replaces the held point of its sequence, older and newer points join the held range, and
 * every missing sequence between the oldest and the newest point is a gap point. A different boot id replaces the history with the
 * returned points. At most HIST_MAX newest points stay. */
export function mergeHist(h: Hist, boot: number, pts: HeaterPoint[]): Hist {
  /* by: every point by sequence, the held points first so that a returned point replaces them. */
  const by = new Map<number, HeaterPoint>();
  for (const p of h.boot === boot ? h.pts : []) by.set(p.s, p);
  for (const p of pts) by.set(p.s, p);
  if (!by.size) return { boot, pts: [] };
  /* top: the newest sequence; lo: the oldest kept sequence. */
  const top = Math.max(...by.keys());
  const lo = Math.max(Math.min(...by.keys()), top - HIST_MAX + 1);
  /* out: the contiguous range with gap points. */
  const out: HeaterPoint[] = [];
  for (let s = lo; s <= top; s++) out.push(by.get(s) ?? gap(s));
  return { boot, pts: out };
}

/* Returns the y-axis bottom and top of the visible values: bottom at most 20, top at least 60, on 10 °C steps with 2 °C headroom. */
export function yAxis(vals: number[]): [number, number] {
  if (!vals.length) return [20, 60];
  return [Math.min(20, Math.floor(Math.min(...vals) / 10) * 10), Math.max(60, Math.ceil((Math.max(...vals) + 2) / 10) * 10)];
}

/* Returns the heater and blower share of the points in whole percent. */
export function duty(pts: HeaterPoint[]): [number, number] {
  if (!pts.length) return [0, 0];
  /* h, b: the seconds with the heater and the blower applied. */
  let h = 0, b = 0;
  for (const p of pts) {
    if (p.f & 1) h++;
    if (p.f & 2) b++;
  }
  return [Math.round((h * 100) / pts.length), Math.round((b * 100) / pts.length)];
}

/* The material classes in table order. */
export const CLASSES: MatCls[] = ['pla', 'petg', 'tpu', 'abs', 'asa', 'pc', 'pa', 'other'];
/* The default policy of each class (system contract 2.2). */
export const CLASS_DEFAULTS: Record<MatCls, { heat: boolean; target_c: number }> = {
  pla: { heat: false, target_c: 35 }, petg: { heat: false, target_c: 40 }, tpu: { heat: false, target_c: 35 }, abs: { heat: true, target_c: 45 },
  asa: { heat: true, target_c: 45 }, pc: { heat: true, target_c: 55 }, pa: { heat: true, target_c: 50 }, other: { heat: false, target_c: 40 },
};
/* Returns the shown class name: the upper-case code, or null for Other, which has a translated name. */
export const clsName = (c: string): string | null => (c === 'other' ? null : c.toUpperCase());

/* The first unmet fault clear precondition for a block code of fault.clear.block, as the index into the precondition list off,
 * valid, cool, trend; -1 when none is unmet. */
export function preIndex(block: string | null): number {
  return block === null ? -1 : ['off', 'valid', 'cool', 'trend'].indexOf(block);
}
