// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Contract: nowShowing names the light that the firmware shows (choose_plan in pd_light_logic.c, docs/API.md "State document"):
 * power off, standby, firmware update, color test, live printer error, preview, then the light of the settings; only a preview or a
 * color test that shows has a Stop; a DDP stream and its fallback are named only without an override.
 * Defect: a caption, a pill, or a Stop for a light that another one covers, such as a preview named while the LEDs show an error.
 * Why no stronger test: the firmware test covers the device order, and no other test reads the state document as the pages do. */
import { afterAll, expect, test } from 'bun:test';
/* now.ts reaches the store, which reads matchMedia at load; a stub replaces the browser API. */
const realMatchMedia = globalThis.matchMedia;
globalThis.matchMedia ??= () => ({ matches: false, addEventListener() {} });
const { nowShowing } = await import('./now');
const { deviceCfg, deviceState, otaRun } = await import('../store');

afterAll(() => {
  deviceState.value = null;
  deviceCfg.value = null;
  otaRun.value = false;
  if (realMatchMedia === undefined) delete globalThis.matchMedia;
  else globalThis.matchMedia = realMatchMedia;
});

/* Sets the documents and returns the kind and the Stop flag. light, printer, set: the changed members; ota: a running update. */
function show(light, printer = {}, set = {}, ota = false) {
  const p = { effect: 'static', color: '#ffffff', brightness: 100, speed: 50, fill: false, rest: '#000000' };
  const states = Object.fromEntries(['idle', 'preparing', 'heating', 'printing', 'paused', 'finished', 'error'].map(k => [k, p]));
  deviceState.value = null;
  deviceCfg.value = { device: {}, wifi: {}, ha: {}, source: 'bambu', printer: {}, light: { mode: 'printer', manual: p, states, finish_hold_min: 15, finish_until_next: false }, ...set };
  otaRun.value = ota;
  deviceState.value = {
    wifi: {}, ha: {},
    light: { power: true, standby: false, preview: null, color_test: false, stream: false, state: 'idle', ...light },
    printer: { link: 'live', phase: 'idle', error: false, ...printer },
  };
  const n = nowShowing.value;
  return [n.kind, n.stop];
}

const pv = { preview: { state: 'printing', left_s: 9 }, state: 'printing' };

test('the first override in the firmware order names the light', () => {
  const all = { ...pv, color_test: true };
  expect(show({ ...all, power: false, standby: true }, { error: true }, {}, true)).toEqual(['off', false]);
  expect(show({ ...all, standby: true }, { error: true }, {}, true)).toEqual(['standby', false]);
  expect(show(all, { error: true }, {}, true)).toEqual(['ota', false]);
  expect(show(all, { error: true })).toEqual(['test', true]);
  expect(show(pv, { error: true })).toEqual(['error', false]);
  expect(show(pv)).toEqual(['preview', true]);
});

test('an error counts only live and with a printer source', () => {
  expect(show(pv, { error: true, link: 'stale' })).toEqual(['preview', true]);
  expect(show({}, { error: true, link: 'stale' })).toEqual(['problem', false]);
  expect(show(pv, { error: true }, { source: 'ddp' })).toEqual(['preview', true]);
});

test('a DDP stream or its fallback shows only without an override', () => {
  const ddp = { source: 'ddp' };
  expect(show({ stream: true }, {}, ddp)).toEqual(['stream', false]);
  expect(show({ power: false }, {}, ddp)).toEqual(['off', false]);
  expect(show({ color_test: true }, {}, ddp)).toEqual(['test', true]);
  expect(show(pv, {}, ddp)).toEqual(['preview', true]);
  expect(show({}, {}, ddp)).toEqual(['manual', false]);
});
