// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Tests of the preview effect engine in fx.ts.
 * Contract: the preview uses the firmware animation period for every effect, so x counts firmware periods. Breathing, strobe, wave,
 * marquee, color_cycle, and rainbow follow the pd_fx.c formulas, and the progress fill uses the firmware Q8 boundary: fully lit
 * pixels, one blended boundary pixel, then the rest color. dual_heat shows ready only while both heaters have a reading and an active
 * target that they reached, and keeps the bed on the left. A theme effect follows its state and its known progress.
 * Defect: a missing or switched-off heater reads as ready, reverse swaps the heater sides, a print without progress looks empty, or the
 * one-shot Finished light repeats; the preview runs breathing, wave, marquee, color_cycle, and rainbow at a separate capped rate, so the drawn bar moves at a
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

/* The unlit heater LED, the unlit and lit ready marker, and the bottom divider of the ring, from the approved design. */
const OFF = [18, 25, 33], WAIT = [21, 28, 36], READY = [244, 255, 254], DIVIDER = [69, 83, 105];
/* The heater colors at target. */
const BED = [53, 181, 255], NOZZLE = [255, 135, 51];

test('dual_heat is ready only with both heaters at an active target', () => {
  /* center: the center marker of a 25-LED bar for four readings. */
  const center = (bed: number | null, bed_target: number | null, nozzle: number | null, nozzle_target: number | null) =>
    fxFrame(prof('dual_heat'), 0, 25, -1, 0, { bed, bed_target, nozzle, nozzle_target })[12];
  expect(center(60, 60, 220, 220)).toEqual(READY);
  expect(center(61, 60, 225, 220)).toEqual(READY);
  expect(center(59.9, 60, 220, 220)).toEqual(WAIT);
  expect(center(60, 60, 219, 220)).toEqual(WAIT);
  expect(center(60, 60, null, 220)).toEqual(WAIT);
  expect(center(60, 60, 220, null)).toEqual(WAIT);
  /* A target at the off point is a heater that is off: 25 deg C for the bed and 40 deg C for the nozzle. */
  expect(center(60, 25, 220, 220)).toEqual(WAIT);
  expect(center(60, 60, 220, 40)).toEqual(WAIT);
  /* No reading at all is a dark light, without a sample warm-up. */
  expect(fxFrame(prof('dual_heat'), 0, 3, -1, 0)).toEqual([OFF, WAIT, OFF]);
});

test('dual_heat keeps the bed left and the nozzle right on a reversed ring', () => {
  /* Only the bed is on, at target. The ring LED i of a reversed ring sits at position (12 - i) % 12 clockwise from the top. */
  const temp = { bed: 60, bed_target: 60, nozzle: 200, nozzle_target: 0 };
  const cw = fxFrame(prof('dual_heat'), 0, 12, -1, 0, temp, { ring: { reverse: false } });
  const ccw = fxFrame(prof('dual_heat'), 0, 12, -1, 0, temp, { ring: { reverse: true } });
  const front = [WAIT, OFF, OFF, OFF, OFF, OFF, DIVIDER, BED, BED, BED, BED, BED];
  expect(cw).toEqual(front);
  expect(front.map((_, i) => ccw[(12 - i) % 12])).toEqual(front);
  /* Both at target on a bar: the bed from the left end, the marker, the nozzle to the right end. */
  expect(fxFrame(prof('dual_heat'), 0, 5, -1, 0, { ...temp, nozzle: 220, nozzle_target: 220 })).toEqual([BED, BED, READY, NOZZLE, NOZZLE]);
});

test('a theme effect masks known progress and shows the whole light without it', () => {
  const p = prof('sunset', { fill: true });
  /* 19 percent of the magenta start color marks the part not done yet. */
  const track = [36, 10, 26];
  expect(fxFrame(p, 0, 4, 50, 0, undefined, { state: 'printing' }).slice(2)).toEqual([track, track]);
  /* Unknown progress, and the custom color without a state, show the plain gradient at its 88 percent low point: magenta to gold. */
  for (const f of [fxFrame(p, 0, 2, -1, 0, undefined, { state: 'printing' }), fxFrame(prof('sunset'), 0, 2, 50, 0)]) {
    expect(f).toEqual([[167, 46, 121], [224, 192, 124]]);
  }
  /* Paused keeps the progress in amber: 48 percent amber on the done part, dark amber on the rest. */
  expect(fxFrame(p, 0, 4, 50, 0, undefined, { state: 'paused' })).toEqual([[122, 80, 16], [122, 80, 16], [39, 29, 18], [39, 29, 18]]);
});

test('the Finished theme light flashes the palette once, then stays green', () => {
  /* at: the first LED of a ring s seconds after the state began. The flash center reaches it at 0.15 / 1.1 s. */
  const at = (s: number | undefined) => fxFrame(prof('lagoon'), 0, 12, -1, 0, undefined, { state: 'finished', ring: { reverse: false }, age: s })[0];
  const green = [24, 212, 117];
  expect(at(0.15 / 1.1)).not.toEqual(green);
  for (const s of [2, 4, 60, undefined]) expect(at(s)).toEqual(green);
});
