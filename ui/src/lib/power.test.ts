// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Contract: num() accepts a field value only when it is a plain integer inside the inclusive bounds, or a plain decimal when
 * the field allows one, and rejects a blank, a space, a fraction on an integer field, a value outside the bounds, and
 * non-finite text; fmtDur() renders whole seconds as m:ss below one hour and h:mm:ss above it, with the minutes zero-padded.
 * Defect: a field that silently accepts a blank, an out-of-range value, Infinity, or a fraction on an integer field, so a save
 * sends a value the device refuses; a duration that drops the hours or misplaces the seconds.
 * Why no stronger test: these two helpers have no other test, and there is no component runner for the power screens that call
 * them, so these literal inputs and outputs are the written contract of the helpers. */
import { afterAll, expect, test } from 'bun:test';
/* power.ts reaches the store, which reads matchMedia at load; a stub replaces the browser API. */
const realMatchMedia = globalThis.matchMedia;
globalThis.matchMedia ??= () => ({ matches: false, addEventListener() {} });
/* A static import would load the store, which reads matchMedia at load, before the stub above exists. */
const { fmtDur, num } = await import('./power');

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
