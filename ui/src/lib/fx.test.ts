// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Tests of the preview effect engine in fx.ts.
 * Contract: the preview uses the firmware animation period for every effect, so x counts firmware periods. Breathing, strobe, wave,
 * marquee, color_cycle, and rainbow follow the pd_fx.c formulas, and the progress fill uses the firmware Q8 boundary: fully lit
 * pixels, one blended boundary pixel, then the rest color.
 * Defect: the preview runs breathing, wave, marquee, color_cycle, and rainbow at a separate capped rate, so the drawn bar moves at a
 * different speed from the strip; the fill shows a hard edge one pixel early or late instead of the firmware boundary.
 * Why no stronger test: no host suite renders the browser preview, and the C effect tests use the firmware implementation, so only
 * this file can compare the TS preview against the firmware's documented formulas. */
import { afterAll, expect, test } from 'bun:test';
import type { Profile } from '../api/types';

/* The module registers a reduced-motion query and an animation loop at load; the test provides inert browser globals and restores
 * the originals after the file, so a later test file that loads the store gets its own stub. */
const realMatchMedia = globalThis.matchMedia;
const realRaf = globalThis.requestAnimationFrame;
globalThis.matchMedia = () => ({ matches: false });
globalThis.requestAnimationFrame = () => 0;
const { fxFrame, fxRate } = await import('./fx');
afterAll(() => {
  if (realMatchMedia === undefined) delete globalThis.matchMedia;
  else globalThis.matchMedia = realMatchMedia;
  if (realRaf === undefined) delete globalThis.requestAnimationFrame;
  else globalThis.requestAnimationFrame = realRaf;
});

/* Returns a full-brightness static profile with the given effect and overrides. */
const prof = (effect: Profile['effect'], extra: Partial<Profile> = {}): Profile => ({
  effect, color: '#ffffff', brightness: 100, speed: 50, speed_fan: false, fill: false, rest: '#000000', ...extra,
});

test('every effect advances one firmware period per lap', () => {
  /* Speed 1 is 8000 ms per period, so one lap per 8 s. */
  expect(fxRate('breathing', 1)).toBe(0.125);
  expect(fxRate('chase', 1)).toBe(0.125);
  /* Speed 100 is 500 ms per period. */
  expect(fxRate('rainbow', 100)).toBe(2);
});

test('wave spreads one firmware wavelength over four pixels', () => {
  /* At x 0 the raised sine is 128 at pixels 0 and 2, 255 at pixel 1, and 0 at pixel 3: the full swing over the bar. */
  expect(fxFrame(prof('wave'), 0, 4, -1, 0)).toEqual([
    [128, 128, 128], [255, 255, 255], [128, 128, 128], [0, 0, 0],
  ]);
  /* A quarter period moves the pattern by one pixel: pixel 0 is dark, pixel 1 the mid level, pixel 2 the peak. */
  expect(fxFrame(prof('wave'), 0, 4, -1, 0.25)).toEqual([
    [0, 0, 0], [128, 128, 128], [255, 255, 255], [128, 128, 128],
  ]);
});

test('strobe uses the firmware flash period and 60 ms lit time', () => {
  /* Speed 100 has a 500 ms period and a 334 ms flash period: x 0.1 is 50 ms into a flash, x 0.2 is 100 ms in. */
  expect(fxFrame(prof('strobe', { speed: 100 }), 0, 1, -1, 0.1)).toEqual([[255, 255, 255]]);
  expect(fxFrame(prof('strobe', { speed: 100 }), 0, 1, -1, 0.2)).toEqual([[0, 0, 0]]);
  /* 60 ms into the flash is dark: the comparison is strict. */
  expect(fxFrame(prof('strobe', { speed: 100 }), 0, 1, -1, 0.12)).toEqual([[0, 0, 0]]);
  /* 333 ms is the last dark millisecond before the flash repeats, 375 ms is 41 ms into the second flash and lit, 400 ms is
   * 66 ms into it and dark again. The flash repeats instead of staying dark after the first one. */
  expect(fxFrame(prof('strobe', { speed: 100 }), 0, 1, -1, 0.666)).toEqual([[0, 0, 0]]);
  expect(fxFrame(prof('strobe', { speed: 100 }), 0, 1, -1, 0.75)).toEqual([[255, 255, 255]]);
  expect(fxFrame(prof('strobe', { speed: 100 }), 0, 1, -1, 0.8)).toEqual([[0, 0, 0]]);
});

test('fill blends the Q8 boundary pixel with the rest color', () => {
  /* n 10 at 25 percent is 640 Q8 units: two full pixels, a half boundary pixel, and rest above. */
  expect(fxFrame(prof('static', { color: '#ff0000', fill: true }), 0, 10, 25, 0)).toEqual([
    [255, 0, 0], [255, 0, 0], [128, 0, 0], [0, 0, 0], [0, 0, 0],
    [0, 0, 0], [0, 0, 0], [0, 0, 0], [0, 0, 0], [0, 0, 0],
  ]);
});
