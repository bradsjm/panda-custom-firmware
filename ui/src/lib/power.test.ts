// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
import { expect, test } from 'bun:test';
/* power.ts reaches the store, which reads matchMedia at load; a stub replaces the browser API. */
globalThis.matchMedia ??= () => ({ matches: false, addEventListener() {} });
const { fmtDur, num } = await import('./power');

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

test('durations format as m:ss and h:mm:ss', () => {
  expect(fmtDur(59)).toBe('0:59');
  expect(fmtDur(61)).toBe('1:01');
  expect(fmtDur(3661)).toBe('1:01:01');
});
