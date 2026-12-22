// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Tests of the pure heater-page helpers in heater.ts.
 * Contract: statusKeys gives the title, line, and action of UI contract table 3.3, with no session-cap reason, and no line and no
 * action for a latched fault, because the fault notice carries the text and the header carries Turn off; a state or hold reason whose title and facts carry the message has a null line, so a line never repeats the
 * visible title, target, or action; notices orders the stack of table 7.1, shows at most 3, always shows a fault, and folds the rest,
 * with no fault-persistence notice for RAM-only faults; addPoint and mergeHist keep a contiguous, gap-marked history of at most 600
 * points per boot (section 4.5); yAxis keeps the 20 to 60 °C floor (4.4); duty reports each output's share of the
 * received seconds, with heater flag bit 0 and blower flag bit 1; missRuns marks only the seconds that never arrived; chamberTrend
 * names a direction only from 31 complete seconds of the current boot that end at the newest state; gapPath closes the area between
 * two lines per run where both have a value; spreadLabels keeps the names of close line ends apart, in order, and inside the plot;
 * CLASS_DEFAULTS equals system contract 2.2.
 * Defect: a hold reason that shows the waiting line or no Re-arm action; a bed or material reason line that repeats the Auto chain; a fault status line or action that repeats the fault
 * notice or the header Turn off; a rising or ready-to-dry line that repeats the visible
 * title or target; a removed session-cap line still shown; a driver fault
 * folded below lower notices; a RAM-only fault shown as a persistence failure; a missed second drawn as a joined line, a backfill
 * that drops older points, or a boot change that mixes two boots; a y-axis that jumps in normal use; a duty that reads the
 * heater and blower flag bits swapped, or counts seconds that never arrived as off; a sensor fault marked as missing data; a
 * direction from old, foreign, or incomplete history; an area that spans a gap; line names that overlap, swap, or leave the plot; a
 * class default that heats PLA.
 * Why no stronger test: the UI has no component test runner, and these rules are new with the heater screens. */
import { expect, test } from 'bun:test';
import { addPoint, chamberTrend, CLASS_DEFAULTS, duty, gapPath, mergeHist, missRuns, notices, spreadLabels, statusKeys, yAxis } from './heater';

/* Returns one point. */
const pt = (s, c = 40) => ({ s, c, e: 60, t: 45, f: 3 });
/* The gap point of a sequence. */
const gp = s => ({ s, c: null, e: null, t: null, f: 0, missing: true });

test('status keys follow table 3.3', () => {
  /* A live printer can omit bed updates while still sending other reports. */
  expect(statusKeys('filter', 'stale', true).line).toBe('ht_r_bed_stale');
  expect(statusKeys('hold', 'stale', true).line).toBe('ht_r_bed_stale');
  expect(statusKeys('hold', 'stale', false).line).toBe('ht_r_hold_stale');
  expect(statusKeys('hold', 'link')).toEqual({ title: 'ht_op_hold', line: 'ht_r_hold_link', line2: null, act: null });
  expect(statusKeys('hold', 'rearm')).toEqual({ title: 'ht_op_hold', line: 'ht_r_rearm', line2: null, act: 'rearm' });
  expect(statusKeys('hold', 'dry_ready')).toEqual({ title: 'ht_op_dry_ready', line: null, line2: null, act: 'dry' });
  expect(statusKeys('auto_wait', 'no_printer')).toEqual({ title: 'ht_op_wait', line: 'ht_r_no_printer', line2: null, act: 'connect' });
  expect(statusKeys('filter', 'old_relay')).toEqual({ title: 'ht_op_filter', line: null, line2: null, act: null });
  expect(statusKeys('auto_wait', 'idle')).toEqual({ title: 'ht_op_wait', line: null, line2: null, act: null });
  expect(statusKeys('purge', 'purge')).toEqual({ title: 'ht_op_purge', line: 'ht_r_cool', line2: null, act: null });
  expect(statusKeys('cooldown', 'dry_done')).toEqual({ title: 'ht_op_cool', line: 'ht_r_dry_done', line2: 'ht_r_cool', act: null });
  expect(statusKeys('fault', 'driver')).toEqual({ title: 'ht_op_fault', line: null, line2: null, act: null });
  expect(statusKeys('heating', 'rising')).toEqual({ title: 'ht_op_heat', line: null, line2: null, act: null });
  expect(statusKeys('heating', 'nonsense')).toEqual({ title: 'ht_op_heat', line: null, line2: null, act: null });
  expect(statusKeys('nonsense', 'idle').title).toBe('unknown');
});

/* The inputs of a quiet device. */
const quiet = { fault: null, inhibit: null, reach: true, ota: false, link: 'live', oldRelay: false, filterPersist: true, filterDue: false, dismissed: new Set() };

test('notice stack keeps priority, shows 3, and folds the rest', () => {
  expect(notices(quiet)).toEqual({ show: [], more: 0 });
  expect(notices({ ...quiet, fault: 'driver', reach: false, filterDue: true, filterPersist: false, oldRelay: true }))
    .toEqual({ show: ['fault', 'offline', 'old_relay'], more: 2 });
  expect(notices({ ...quiet, filterDue: true, inhibit: 'pause' })).toEqual({ show: ['info', 'filter_due'], more: 0 });
  expect(notices({ ...quiet, filterDue: true, dismissed: new Set(['filter_due']) })).toEqual({ show: [], more: 0 });
  expect(notices({ ...quiet, inhibit: 'sensor', link: 'stale' })).toEqual({ show: ['inhibit', 'link'], more: 0 });
});

test('a later point appends gap points and asks for a backfill', () => {
  /* h: a held history of seq 10 and 11. */
  const h = { boot: 1, pts: [pt(10), pt(11)] };
  expect(addPoint(h, 1, pt(12))).toEqual({ h: { boot: 1, pts: [pt(10), pt(11), pt(12)] }, fill: null });
  expect(addPoint(h, 1, pt(14))).toEqual({ h: { boot: 1, pts: [pt(10), pt(11), gp(12), gp(13), pt(14)] }, fill: 11 });
  expect(addPoint(h, 1, pt(11)).h).toBe(h);
  expect(addPoint(h, 2, pt(3))).toEqual({ h: { boot: 2, pts: [pt(3)] }, fill: -1 });
});

test('a backfill fills gaps, keeps older points, and a boot change replaces', () => {
  /* h: a history with one live point after a boot. */
  const h = { boot: 1, pts: [pt(20), gp(21), pt(22)] };
  expect(mergeHist(h, 1, [pt(18), pt(21, 41)])).toEqual({ boot: 1, pts: [pt(18), gp(19), pt(20), pt(21, 41), pt(22)] });
  expect(mergeHist(h, 2, [pt(5), pt(7)])).toEqual({ boot: 2, pts: [pt(5), gp(6), pt(7)] });
  /* long: 700 returned points keep only the newest 600. */
  const long = mergeHist({ boot: null, pts: [] }, 1, Array.from({ length: 700 }, (_, i) => pt(i + 1)));
  expect([long.pts.length, long.pts[0].s, long.pts[599].s]).toEqual([600, 101, 700]);
});

test('y axis keeps the 20 to 60 floor and grows in 10 degree steps', () => {
  expect(yAxis([])).toEqual([20, 60]);
  expect(yAxis([24, 55])).toEqual([20, 60]);
  expect(yAxis([15, 66])).toEqual([10, 70]);
  expect(yAxis([30, 58.5])).toEqual([20, 70]);
});

/* Contract: each output's duty is its share of the received points, in whole percent: heater flag bit 0 and blower flag
 * bit 1. A received second with the outputs off counts; a second that never arrived does not. Without a received second the share is
 * unknown.
 * Defect: swapped flag bits, which report the blower share as the heater share (and the reverse), or a divisor other
 * than the received point count, which reports a gap as off time. */
test('duty reports the heater and blower share of the received seconds', () => {
  expect(duty([{ f: 3 }, { f: 2 }, { f: 0 }, { f: 2 }])).toEqual([25, 75]);
  expect(duty([{ f: 3 }, gp(2), gp(3), { f: 2 }])).toEqual([50, 100]);
  expect(duty([])).toBeNull();
  expect(duty([gp(1), gp(2)])).toBeNull();
});

test('only seconds that never arrived are missing', () => {
  /* The null reading at index 1 is a sensor fault that the device reported. */
  expect(missRuns([pt(1), pt(2, null), gp(3), gp(4), pt(5), gp(6)])).toEqual([[2, 2], [5, 1]]);
});

/* Returns a history of 40 seconds, 1 to 40, whose chamber moves by d tenths of a °C over the last 30 s. */
const ramp = d => ({ boot: 7, pts: Array.from({ length: 40 }, (_, i) => pt(i + 1, i < 10 ? 40 : 40 + ((i - 9) * d) / 300)) });
/* The matching heater state. */
const now = { boot_id: 7, seq: 40, chamber: { valid: true } };

test('the chamber trend needs 0.3 °C in 30 s and 31 complete seconds of this boot', () => {
  expect([3, 2, 0, -2, -3].map(d => chamberTrend(ramp(d), now))).toEqual([1, 0, 0, 0, -1]);
  /* h: a rising history. */
  const h = ramp(10);
  expect(chamberTrend({ ...h, pts: h.pts.slice(9) }, now)).toBe(1);
  expect(chamberTrend({ ...h, pts: h.pts.slice(10) }, now)).toBeNull();
  expect(chamberTrend(h, { ...now, boot_id: 8 })).toBeNull();
  expect(chamberTrend(h, { ...now, seq: 41 })).toBeNull();
  expect(chamberTrend(h, { ...now, chamber: { valid: false } })).toBeNull();
  expect(chamberTrend({ ...h, pts: h.pts.map(p => (p.s === 20 ? gp(20) : p)) }, now)).toBeNull();
  expect(chamberTrend({ ...h, pts: h.pts.filter(p => p.s !== 20) }, now)).toBeNull();
  /* A gap before the last 31 seconds does not matter. */
  expect(chamberTrend({ ...h, pts: h.pts.map(p => (p.s === 9 ? gp(9) : p)) }, now)).toBe(1);
});

test('the area between two lines closes at each gap', () => {
  expect(gapPath([20, 30, null, 40, 50, 60], [40, 40, 40, null, 40, 40], 5, 60, 20)).toBe('M5 100L6 75L6 50L5 50ZM9 25L10 0L10 50L9 50Z');
  expect(gapPath([20, null, 30], [40, 40, null], 0, 60, 20)).toBe('');
});

test('close line names spread in order inside the plot', () => {
  expect(spreadLabels([80, 20], 10)).toEqual([80, 20]);
  expect(spreadLabels([50, 50, 50], 10)).toEqual([50, 60, 70]);
  expect(spreadLabels([100, 99, 98], 10)).toEqual([95, 85, 75]);
  expect(spreadLabels([0, 1], 10)).toEqual([5, 15]);
});

test('class defaults equal system contract 2.2', () => {
  expect(CLASS_DEFAULTS).toEqual({
    pla: { heat: false, target_c: 35 }, petg: { heat: false, target_c: 40 }, tpu: { heat: false, target_c: 35 }, abs: { heat: true, target_c: 45 },
    asa: { heat: true, target_c: 45 }, pc: { heat: true, target_c: 55 }, pa: { heat: true, target_c: 50 }, other: { heat: false, target_c: 40 },
  });
});
