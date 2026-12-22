// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Contract: num() accepts a field value only when it is a plain integer inside the inclusive bounds, or a plain decimal when
 * the field allows one, and rejects a blank, a space, a fraction on an integer field, a value outside the bounds, and
 * non-finite text; fmtDur() renders whole seconds as m:ss below one hour and h:mm:ss above it, with the minutes zero-padded;
 * cdLeft() subtracts elapsed seconds only from a ticking countdown, never goes below zero, never raises a value to 1, and
 * keeps the stored value while the countdown is frozen; cdView() shows a ticking control-1 countdown at full emphasis with its end
 * time and the warning color only under 60 s, dims a countdown that the Auto power-off gate or the update freeze holds and names only
 * the gate, and dims the paused and idle controls; flowWires() lights an energized output, flows only a valid AC load of 1 W or more,
 * and never darkens the mains wire, because USB2 is always on; scaleTop() tops the protection scale above the highest enabled limit
 * and the peak, or at a round value above the peak without a limit; wattsText() shows one decimal below 100 W after rounding and whole watts from
 * there; loadLevel() draws no bar without a reading or without a positive limit, measures against the lowest limit, which is the end
 * of the bar, keeps the percentage of an overload, and turns warn at 80% and bad at 100% of it; freshWatts() gives a load only while
 * the reading age plus the time since the document arrived is under 3 s; durParts() splits a duration into its nonzero units.
 * Defect: a field that silently accepts a blank, an out-of-range value, Infinity, or a fraction on an integer field, so a save
 * sends a value the device refuses; a duration that drops the hours or misplaces the seconds; a frozen control-1 countdown
 * that visually counts down with auto power-off off, or an active display clamped up to 1; a gated countdown drawn as ticking, a
 * frozen countdown with an end time, or a last-minute warning at 60 s or on a paused countdown; a flowing wire on an unmetered or
 * switched-off output, or a dark mains wire; a scale top below an enabled limit or the peak; a readout of 100.0 W; a load bar without a
 * configured limit, against the higher limit, with a fill that disagrees with the percentage, or with its warning tone at the wrong
 * threshold; an old zero reading of a silent connection that lets the AC output switch off without the second press; a duration that
 * drops its seconds or shows no text for zero.
 * Why no stronger test: these helpers have no other test, and there is no component runner for the power screens that call
 * them, so these literal inputs and outputs are the written contract of the helpers. */
import { afterAll, expect, test } from 'bun:test';
/* power.ts reaches the store, which reads matchMedia at load; a stub replaces the browser API. */
const realMatchMedia = globalThis.matchMedia;
globalThis.matchMedia ??= () => ({ matches: false, addEventListener() {} });
/* A static import would load the store, which reads matchMedia at load, before the stub above exists. */
const { cdLeft, cdView, durParts, flowWires, fmtDur, freshWatts, loadLevel, num, scaleTop, wattsText } = await import('./power');

afterAll(() => {
  if (realMatchMedia === undefined) delete globalThis.matchMedia;
  else globalThis.matchMedia = realMatchMedia;
});

/* Contract: the integer bounds are inclusive, a decimal field keeps one supported fraction, and every other input is null.
 * Defect: a bounds check with a strict or shifted edge, a fraction accepted on an integer field, or a blank or non-finite
 * value accepted.
 * Why no stronger test: no power screen test exists; this is the only coverage of the parser. */
test('number fields: integer and fractional ranges with boundaries', () => {
  expect(num('5', 5, 600)).toBe(5);
  expect(num('600', 5, 600)).toBe(600);
  expect(num('4', 5, 600)).toBeNull();
  expect(num('601', 5, 600)).toBeNull();
  expect(num('30.5', 5, 600)).toBeNull();
  expect(num('10.5', 10, 3000, true)).toBe(10.5);
  expect(num('9.99', 10, 3000, true)).toBeNull();
  expect(num('', 1, 86400)).toBeNull();
  expect(num(' ', 1, 86400)).toBeNull();
  expect(num('Infinity', 10, 3000, true)).toBeNull();
  expect(num('86400', 1, 86400)).toBe(86400);
});

/* Contract: m:ss below an hour, h:mm:ss at and above it, with zero-padded minutes and seconds.
 * Defect: a duration one second off, a missing hour, or a missing zero pad.
 * Why no stronger test: no power screen test exists; this is the only coverage of the formatter. */
test('durations format as m:ss and h:mm:ss', () => {
  expect(fmtDur(59)).toBe('0:59');
  expect(fmtDur(61)).toBe('1:01');
  expect(fmtDur(3661)).toBe('1:01:01');
});

/* Contract: the local display subtracts whole seconds only while the countdown ticks, and the stored value is shown unchanged
 * while the auto-start gate or the update freeze holds it.
 * Defect: a display that counts down a control-1 countdown with auto power-off off, clamps an active zero up to 1, or treats
 * a null stored value as zero.
 * Why no stronger test: no component runner exists for the Power page; this is the only coverage of the display rule. */
test('countdown display ticks only while ticking and shows zero', () => {
  expect(cdLeft(60, false, 10)).toBe(60);
  expect(cdLeft(60, true, 10)).toBe(50);
  expect(cdLeft(0, true, 5)).toBe(0);
  expect(cdLeft(1, true, 5)).toBe(0);
  expect(cdLeft(60, true, -3)).toBe(60);
  expect(cdLeft(null, true, 5)).toBeNull();
});

/* Contract: only a ticking control-1 countdown shows at full emphasis, with an end time while its time left is known and the
 * warning color under 60 s; the Auto power-off gate dims it and names the gate; the update freeze dims it without a line; the
 * paused (2 or 3) and idle controls dim without a line.
 * Defect: a gated or frozen countdown drawn as ticking or with an end time, a warning at exactly 60 s or on a paused countdown,
 * or control 2 treated as idle.
 * Why no stronger test: the page has no component test; these are the only assertions on the countdown display. */
test('countdown view follows control, gate, update freeze, and the last minute', () => {
  expect(cdView(1, true, true, 3600)).toEqual({ word: 'cd_running', dim: false, warn: false, line: 'end' });
  expect(cdView(1, true, true, 59).warn).toBe(true);
  expect(cdView(1, true, true, 60).warn).toBe(false);
  expect(cdView(1, true, true, null)).toEqual({ word: 'cd_running', dim: false, warn: false, line: null });
  expect(cdView(1, false, false, 900)).toEqual({ word: 'cd_running', dim: true, warn: false, line: 'cd_gate_h' });
  expect(cdView(1, true, false, 30)).toEqual({ word: 'cd_running', dim: true, warn: false, line: null });
  expect(cdView(2, true, true, 900)).toEqual({ word: 'cd_paused', dim: true, warn: false, line: null });
  expect(cdView(3, false, false, 900)).toEqual({ word: 'cd_paused', dim: true, warn: false, line: null });
  expect(cdView(0, true, false, 900)).toEqual({ word: 'cd_idle', dim: true, warn: false, line: null });
});

/* Contract: a wire is lit while its output is energized, and the AC and mains wires flow only while the switched-on AC output
 * reports a valid reading of 1 W or more; the mains wire stays lit because USB2 is always on.
 * Defect: flow on an unmetered output, on an invalid or missing reading, or on a switched-off output; a dark mains wire.
 * Why no stronger test: the flow map has no component test; this is the only coverage of the wire rule. */
test('the flow map lights energized wires and flows only on a metered AC load', () => {
  expect(flowWires(true, false, true, 118)).toEqual({ mains: 'flow', ac: 'flow', usb1: 'off' });
  expect(flowWires(true, true, true, 0.5)).toEqual({ mains: 'on', ac: 'on', usb1: 'on' });
  expect(flowWires(true, false, false, 118)).toEqual({ mains: 'on', ac: 'on', usb1: 'off' });
  expect(flowWires(false, false, true, 5)).toEqual({ mains: 'on', ac: 'off', usb1: 'off' });
  expect(flowWires(true, false, true, null)).toEqual({ mains: 'on', ac: 'on', usb1: 'off' });
});

/* Contract: with an enabled limit the scale top is 1.15 times the highest limit or the peak, whichever is higher, rounded up to
 * 10 W; without one it is the first of
 * 100, 200, 500, 1000, 2000, 3000 W at or above 1.2 times the peak, at most 3000 W; a limit of 0 counts as off.
 * Defect: a top below an enabled limit or a higher peak, which pins its tick to the end of the scale, or a top that ignores the
 * peak without limits.
 * Why no stronger test: the Protection scale has no component test; this is the only coverage of its range. */
test('the protection scale tops the highest limit or a round value above the peak', () => {
  expect(scaleTop([1200, 600], 352)).toBe(1380);
  expect(scaleTop([null, 600], null)).toBe(690);
  expect(scaleTop([null, 600], 1520.3)).toBe(1750);
  expect(scaleTop([null, null], 352)).toBe(500);
  expect(scaleTop([0, null], 80)).toBe(100);
  expect(scaleTop([null, null], null)).toBe(100);
  expect(scaleTop([null, null], 2600)).toBe(3000);
});

test('the power readout switches to whole watts at 100 W after rounding', () => {
  expect(wattsText(0)).toBe('0.0');
  expect(wattsText(99.94)).toBe('99.9');
  expect(wattsText(99.96)).toBe('100');
  expect(wattsText(1234.4)).toBe('1234');
});

test('the load bar needs a reading and a limit, uses the lowest limit, and warns from 80%', () => {
  expect(loadLevel(500, [null, null])).toBeNull();
  expect(loadLevel(500, [0, null])).toBeNull();
  expect(loadLevel(null, [1000])).toBeNull();
  expect(loadLevel(799, [1000, null])!.tone).toBe('');
  expect(loadLevel(800, [1000, null])!.tone).toBe('warn');
  expect(loadLevel(999, [1000, null])!.tone).toBe('warn');
  expect(loadLevel(1000, [1000, null])!.tone).toBe('bad');
  expect(loadLevel(500, [2000, 1000])).toEqual({ ref: 1000, pct: 50, fill: 50, tone: '' });
  expect(loadLevel(360, [300, null])).toEqual({ ref: 300, pct: 120, fill: 100, tone: 'bad' });
});

test('a load is fresh only while the reading and its document are together under 3 s old', () => {
  /* m: a valid zero reading that was 1 s old when its document arrived at 10000 ms. */
  const m = { valid: true, power_w: 0, age_s: 1 };
  expect(freshWatts(m, 10000, 11999)).toBe(0);
  expect(freshWatts(m, 10000, 12000)).toBeNull();
  expect(freshWatts({ ...m, power_w: 0.04 }, 10000, 10000)).toBe(0.04);
  expect(freshWatts({ ...m, valid: false }, 10000, 10000)).toBeNull();
  expect(freshWatts({ ...m, power_w: null }, 10000, 10000)).toBeNull();
  expect(freshWatts({ ...m, age_s: null }, 10000, 10000)).toBeNull();
  expect(freshWatts({ ...m, age_s: -1 }, 10000, 10000)).toBeNull();
  expect(freshWatts(m, 0, 1000)).toBeNull();
  expect(freshWatts(m, 10000, 9999)).toBeNull();
});

test('a duration keeps its nonzero units', () => {
  expect(durParts(0)).toHaveLength(1);
  expect(durParts(60)).toHaveLength(1);
  expect(durParts(5400)).toHaveLength(2);
  expect(durParts(4294967295).map(x => parseInt(x, 10))).toEqual([1193046, 28, 15]);
});
