// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Contract: num() accepts a field value only when it is a plain integer inside the inclusive bounds, or a plain decimal when
 * the field allows one, and rejects a blank, a space, a fraction on an integer field, a value outside the bounds, and
 * non-finite text; fmtDur() renders whole seconds as m:ss below one hour and h:mm:ss above it, with the minutes zero-padded;
 * cdLeft() subtracts elapsed seconds only from a ticking countdown, never goes below zero, never raises a value to 1, and
 * keeps the stored value while the countdown is frozen; cdHint() names the running control, the auto power-off gate, and the
 * idle control, and returns null for the update freeze and the paused controls, which the row shows without a hint; wattsText()
 * shows one decimal below 100 W after rounding and whole watts from there; loadLevel() draws no bar without a reading or without a
 * positive limit, measures against the lowest limit, and turns warn at 80% and bad at 100% of it.
 * Defect: a field that silently accepts a blank, an out-of-range value, Infinity, or a fraction on an integer field, so a save
 * sends a value the device refuses; a duration that drops the hours or misplaces the seconds; a frozen control-1 countdown
 * that visually counts down with auto power-off off, or an active display clamped up to 1; a readout of 100.0 W; a load bar
 * without a configured limit, against the higher limit, or with its warning tone at the wrong threshold.
 * Why no stronger test: these helpers have no other test, and there is no component runner for the power screens that call
 * them, so these literal inputs and outputs are the written contract of the helpers. */
import { afterAll, expect, test } from 'bun:test';
/* power.ts reaches the store, which reads matchMedia at load; a stub replaces the browser API. */
const realMatchMedia = globalThis.matchMedia;
globalThis.matchMedia ??= () => ({ matches: false, addEventListener() {} });
/* A static import would load the store, which reads matchMedia at load, before the stub above exists. */
const { cdHint, cdLeft, fmtDur, loadLevel, num, wattsText } = await import('./power');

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

/* Contract: the hint names the condition that holds the stored value only when the row cannot show it: the auto power-off
 * gate, a running control, or the idle control. The update freeze and the paused controls (2 or 3) give no hint.
 * Defect: a hint that promises a decrement while the gate is off, a hint that repeats the visible paused or update state, or a
 * hint that treats control 2 as idle.
 * Why no stronger test: the page has no component test; these are the only assertions on the hint choice. */
test('countdown hint follows control, gate, and update freeze', () => {
  expect(cdHint(1, true, true)).toBe('cd_h');
  expect(cdHint(1, false, false)).toBe('cd_gate_h');
  expect(cdHint(1, true, false)).toBeNull();
  expect(cdHint(0, false, false)).toBe('cd_idle_h');
  expect(cdHint(2, false, false)).toBeNull();
  expect(cdHint(3, true, true)).toBeNull();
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
  expect(loadLevel(500, [2000, 1000])).toEqual({ ref: 1000, pct: 50, fill: 40, tone: '' });
  expect(loadLevel(3000, [null, 1000])!.fill).toBe(100);
});
