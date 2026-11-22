// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Tests of the product family resolution and the route guard in capabilities.ts.
 * Contract: resolveCaps and resolveFamily return light, power, or heater only for the family flag of /api/info with the documents of
 * that family, and allowedScreen keeps each family on its own routes. The heater family needs heater true with settings and state
 * documents that carry the core, heater, and printer members and no light or power member, and the light and power results stay
 * the same.
 * Defect: a heater identity that resolves as bad, so setup does not open; a document with light or pwr members that resolves as
 * heater; or a light or power result that changes when the heater family is added.
 * Why no stronger test: the browser UI has no test runner, and the existing cases covered only the light and power families. */
import { expect, test } from 'bun:test';
import { allowedScreen, resolveCaps, resolveFamily } from './capabilities';

const lightCfg = { device: {}, wifi: {}, ha: {}, printer: {}, light: {}, source: 'none' };
const lightSt = { wifi: {}, ha: {}, printer: {}, light: {} };
const powerCfg = { device: {}, wifi: {}, ha: {}, pwr: { protect: {}, touch: {} } };
const powerSt = { wifi: {}, ha: {}, power: { meter: {}, touch: {}, protect: {} } };
/* The documents of the heater firmware: the core members plus the heater and printer objects (products/breath/API.md). */
const heaterCfg = { version: 1, device: {}, wifi: {}, ha: {}, source: 'none', printer: {}, heater: {} };
const heaterSt = { uptime_s: 1, wifi: {}, ha: {}, setup_done: false, log_seq: 0, heater: {}, printer: {} };
/* The /api/info features of the heater firmware. */
const heaterF = { audio: false, logo: false, ring: false, diagnostics: false, light: false, power: false, touch: false, heater: true, probe: true };

/* The light and power expectations below carry heater: false since Caps gained the heater flag. Defect: a light or power identity
 * that sets the heater flag. These cases were the only resolveCaps checks before the heater family. */
test('missing features and missing family keys resolve to light', () => {
  expect(resolveCaps(undefined)).toEqual({ light: true, power: false, heater: false, touch: false });
  expect(resolveCaps({ audio: false, logo: true, ring: true, diagnostics: false })).toEqual({ light: true, power: false, heater: false, touch: false });
});

test('explicit family keys are authoritative; contradictions are rejected', () => {
  expect(resolveCaps({ light: false, power: true, touch: true })).toEqual({ light: false, power: true, heater: false, touch: true });
  expect(resolveCaps({ light: false, power: true, touch: false })?.touch).toBe(false);
  expect(resolveCaps({ light: true, power: true })).toBeNull();
  expect(resolveCaps({ light: false, power: false })).toBeNull();
  expect(resolveCaps({ light: true, touch: true })).toBeNull();
  expect(resolveCaps({ power: 'yes' })).toBeNull();
});

test('family needs matching documents', () => {
  const pf = { light: false, power: true, touch: true };
  expect(resolveFamily(pf, true, powerCfg, powerSt)).toBe('power');
  expect(resolveFamily(pf, true, lightCfg, lightSt)).toBe('bad');
  expect(resolveFamily(undefined, true, lightCfg, lightSt)).toBe('light');
  expect(resolveFamily(undefined, true, powerCfg, powerSt)).toBe('bad');
});

test('a failed identity waits for power documents and keeps the light fallback', () => {
  expect(resolveFamily(undefined, false, powerCfg, powerSt)).toBe('loading');
  expect(resolveFamily(undefined, false, lightCfg, lightSt)).toBe('light');
  expect(resolveFamily(undefined, false, null, null)).toBe('loading');
});

test('route guard sends foreign routes to the family home', () => {
  for (const id of ['status', 'lights', 'plights', 'x', '']) expect(allowedScreen(id, 'power')).toBe('power');
  for (const id of ['power', 'x', '']) expect(allowedScreen(id, 'light')).toBe('status');
  expect(allowedScreen('plights', 'light')).toBe('plights');
  expect(allowedScreen('ha', 'power')).toBe('ha');
  expect(allowedScreen('status', 'bad')).toBe('device');
});

/* Contract: resolveCaps returns the heater flag only for heater true with light and power false, and rejects a set with two
 * family flags, touch without power, a heater flag that is not a boolean, or a heater key with no family flag true.
 * Defect: the heater identity resolves to null (family bad, so setup does not open), or a contradictory set resolves as heater.
 * Why: the existing cases cover only the light and power flags. */
test('heater flag resolves alone; contradictions with it are rejected', () => {
  expect(resolveCaps(heaterF)).toEqual({ light: false, power: false, heater: true, touch: false });
  expect(resolveCaps({ heater: true })).toEqual({ light: false, power: false, heater: true, touch: false });
  expect(resolveCaps({ ...heaterF, light: true })).toBeNull();
  expect(resolveCaps({ ...heaterF, power: true })).toBeNull();
  expect(resolveCaps({ ...heaterF, touch: true })).toBeNull();
  expect(resolveCaps({ ...heaterF, heater: 'yes' })).toBeNull();
  expect(resolveCaps({ ...heaterF, heater: false })).toBeNull();
});

/* Contract: resolveFamily returns heater for the heater identity with heater documents, and bad when a settings or state document
 * carries a light, pwr, or power member or lacks the heater or printer object; the light and power identities stay bad with heater
 * documents, and a light document with a heater member is not a light document.
 * Defect: a heater identity resolves as bad, so the heater screens do not open, or a document with light or pwr members resolves as
 * heater, so the heater page reads a foreign document. Why: the existing cases cover only light and power documents. */
test('heater family needs heater documents', () => {
  expect(resolveFamily(heaterF, true, heaterCfg, heaterSt)).toBe('heater');
  expect(resolveFamily(heaterF, true, lightCfg, lightSt)).toBe('bad');
  expect(resolveFamily(heaterF, true, powerCfg, powerSt)).toBe('bad');
  for (const k of ['light', 'pwr', 'power']) {
    expect(resolveFamily(heaterF, true, { ...heaterCfg, [k]: {} }, heaterSt)).toBe('bad');
    expect(resolveFamily(heaterF, true, heaterCfg, { ...heaterSt, [k]: {} })).toBe('bad');
  }
  for (const k of ['heater', 'printer']) {
    const { [k]: _c, ...c } = heaterCfg;
    const { [k]: _s, ...s } = heaterSt;
    expect(resolveFamily(heaterF, true, c, heaterSt)).toBe('bad');
    expect(resolveFamily(heaterF, true, heaterCfg, s)).toBe('bad');
  }
  expect(resolveFamily(undefined, true, { ...lightCfg, heater: {} }, { ...lightSt, heater: {} })).toBe('bad');
  expect(resolveFamily(undefined, true, heaterCfg, heaterSt)).toBe('bad');
  expect(resolveFamily({ light: false, power: true, touch: true }, true, heaterCfg, heaterSt)).toBe('bad');
});

/* Contract: without an identity, heater documents wait for /api/info (loading) instead of the light fallback or bad.
 * Defect: a heater whose first /api/info request failed shows the unsupported product page, or mounts light screens.
 * Why: the existing failed-identity case covers only light and power documents. */
test('a failed identity waits for heater documents', () => {
  expect(resolveFamily(undefined, false, heaterCfg, heaterSt)).toBe('loading');
});

/* Contract: the heater routes are heater, printer, ha, device, and setup, and the home is heater (UI contract 1.1). Defect: a
 * heater page that opens a light or power route, or a heater route that falls back to the home. Why: the existing route cases cover
 * only light, power, and bad. */
test('heater routes and home heater', () => {
  for (const id of ['heater', 'printer', 'ha', 'device', 'setup']) expect(allowedScreen(id, 'heater')).toBe(id);
  for (const id of ['status', 'lights', 'plights', 'power', 'x', '']) expect(allowedScreen(id, 'heater')).toBe('heater');
  expect(allowedScreen('heater', 'light')).toBe('status');
  expect(allowedScreen('printer', 'power')).toBe('power');
});
