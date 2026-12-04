// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Tests of the product family resolution and the route guard in capabilities.ts.
 * Contract: resolveCaps returns light, power, or heater only for the family flag of /api/info with the documents of
 * that family, and allowedScreen keeps each family on its own routes. Exactly one of light, power, and heater is true,
 * every present family key is a boolean, touch needs power, and missing features resolve as light. resolveFamily reads
 * the light, power, or heater documents, waits for /api/info when power or heater documents arrive before it, and keeps
 * the light fallback for a light document without an identity. The heater family needs heater true with settings and
 * state documents that carry the core, heater, and printer members and no light or power member.
 * Defect: a heater identity that resolves as bad, so setup does not open; a document with light or pwr members that
 * resolves as heater; a light or power identity that sets the heater flag or changes when the heater family is added; a
 * failed heater identity that shows the light fallback; or a heater route that opens a light or power screen.
 * Why no stronger test: the browser UI has no test runner, and no other file imports capabilities.ts, so this case set is
 * the only coverage of resolveCaps, resolveFamily, and allowedScreen. */
import { expect, test } from 'bun:test';
import { allowedScreen, resolveCaps, resolveFamily } from './capabilities';

const lightCfg = { device: {}, wifi: {}, ha: {}, printer: {}, light: {}, source: 'none' };
const lightSt = { wifi: {}, ha: {}, printer: {}, light: {} };
/* The power settings of the firmware: GET /api/settings has no pwr.touch member (products/pwr/API.md). */
const powerCfg = { device: {}, wifi: {}, ha: {}, pwr: { protect: {} } };
const powerSt = { wifi: {}, ha: {}, power: { meter: {}, touch: {}, protect: {} } };
/* The documents of the heater firmware: the core members plus the heater and printer objects (products/breath/API.md). */
const heaterCfg = { version: 1, device: {}, wifi: {}, ha: {}, source: 'none', printer: {}, heater: {} };
const heaterSt = { uptime_s: 1, wifi: {}, ha: {}, printer: {}, heater: {}, setup_done: false, log_seq: 0 };
/* The /api/info features of the heater firmware. */
const heaterF = { audio: false, logo: false, ring: false, diagnostics: false, light: false, power: false, touch: false, heater: true };
const lightCaps = { light: true, power: false, heater: false, touch: false };
const powerCaps = { light: false, power: true, heater: false, touch: true };

test('missing features and missing family keys resolve to light', () => {
  expect(resolveCaps(undefined)).toEqual(lightCaps);
  expect(resolveCaps({ audio: false, logo: true, ring: true, diagnostics: false })).toEqual(lightCaps);
});

/* Contract: the family keys of the features object are authoritative. Exactly one of light, power, and heater is true,
 * every present family key is a boolean, and touch is allowed only with power.
 * Defect: a contradictory or ill-typed set that resolves as a family, a heater identity that resolves to null, or a
 * light or power identity that sets the heater flag. */
test('explicit family keys are authoritative; contradictions are rejected', () => {
  expect(resolveCaps({ light: false, power: true, touch: true })).toEqual(powerCaps);
  expect(resolveCaps({ light: false, power: true, touch: false })).toEqual({ ...powerCaps, touch: false });
  expect(resolveCaps(heaterF)).toEqual({ light: false, power: false, heater: true, touch: false });
  expect(resolveCaps({ heater: true })).toEqual({ light: false, power: false, heater: true, touch: false });
  /* Each row names its contradiction; every one resolves to null, never to a family. */
  const contradictions = [
    ['two family flags', { light: true, power: true }],
    ['no family flag', { light: false, power: false }],
    ['touch without power', { light: true, touch: true }],
    ['non-boolean family key', { power: 'yes' }],
    ['heater with light', { ...heaterF, light: true }],
    ['heater with power', { ...heaterF, power: true }],
    ['heater with touch', { ...heaterF, touch: true }],
    ['non-boolean heater key', { ...heaterF, heater: 'yes' }],
    ['heater key without a family flag', { ...heaterF, heater: false }],
  ];
  for (const [name, f] of contradictions) expect([name, resolveCaps(f)]).toEqual([name, null]);
});

/* Contract: each family resolves only with its own settings and state documents. A document that carries another
 * family's member, or lacks a member of its own family, is bad.
 * Defect: a light or power document that resolves as heater, a heater document that resolves as light or power, or a
 * valid document of either family that resolves as bad. */
test('family needs matching documents', () => {
  const pf = { light: false, power: true, touch: true };
  expect(resolveFamily(pf, true, powerCfg, powerSt)).toBe('power');
  expect(resolveFamily(pf, true, lightCfg, lightSt)).toBe('bad');
  expect(resolveFamily(undefined, true, lightCfg, lightSt)).toBe('light');
  expect(resolveFamily(undefined, true, powerCfg, powerSt)).toBe('bad');
  expect(resolveFamily(heaterF, true, heaterCfg, heaterSt)).toBe('heater');
  expect(resolveFamily(heaterF, true, lightCfg, lightSt)).toBe('bad');
  expect(resolveFamily(heaterF, true, powerCfg, powerSt)).toBe('bad');
  /* A foreign member in either heater document rejects it, and the row names the member. */
  for (const k of ['light', 'pwr', 'power']) {
    expect([k, resolveFamily(heaterF, true, { ...heaterCfg, [k]: {} }, heaterSt)]).toEqual([k, 'bad']);
    expect([k, resolveFamily(heaterF, true, heaterCfg, { ...heaterSt, [k]: {} })]).toEqual([k, 'bad']);
  }
  /* A missing heater or printer member rejects the document, and the row names the member. */
  for (const k of ['heater', 'printer']) {
    const { [k]: _c, ...c } = heaterCfg;
    const { [k]: _s, ...s } = heaterSt;
    expect([k, resolveFamily(heaterF, true, c, heaterSt)]).toEqual([k, 'bad']);
    expect([k, resolveFamily(heaterF, true, heaterCfg, s)]).toEqual([k, 'bad']);
  }
  /* A light document with a heater member is not a light document, and a family needs its own identity. */
  expect(resolveFamily(undefined, true, { ...lightCfg, heater: {} }, { ...lightSt, heater: {} })).toBe('bad');
  expect(resolveFamily(undefined, true, heaterCfg, heaterSt)).toBe('bad');
  expect(resolveFamily({ light: false, power: true, touch: true }, true, heaterCfg, heaterSt)).toBe('bad');
});

/* Contract: without an identity, power and heater documents wait for /api/info (loading) instead of the light fallback
 * or bad.
 * Defect: a power or heater whose first /api/info request failed shows the unsupported product page, or mounts light
 * screens. */
test('a failed identity waits for power or heater documents and keeps the light fallback', () => {
  expect(resolveFamily(undefined, false, powerCfg, powerSt)).toBe('loading');
  expect(resolveFamily(undefined, false, heaterCfg, heaterSt)).toBe('loading');
  expect(resolveFamily(undefined, false, lightCfg, lightSt)).toBe('light');
  expect(resolveFamily(undefined, false, null, null)).toBe('loading');
});

/* Contract: the heater routes are heater, printer, ha, device, and setup, and the home is heater (UI contract 1.1).
 * Foreign ids go to the home of the requested family; the light and power routes stay unchanged.
 * Defect: a heater page that opens a light or power route, a light or power id that reaches a heater page, or a home
 * that is not the family's first route. */
test('route guard sends each foreign route to the family home', () => {
  for (const id of ['status', 'lights', 'plights', 'x', '']) expect(allowedScreen(id, 'power')).toBe('power');
  for (const id of ['power', 'x', '']) expect(allowedScreen(id, 'light')).toBe('status');
  expect(allowedScreen('plights', 'light')).toBe('plights');
  expect(allowedScreen('ha', 'power')).toBe('ha');
  expect(allowedScreen('status', 'bad')).toBe('device');
  for (const id of ['heater', 'printer', 'ha', 'device', 'setup']) expect(allowedScreen(id, 'heater')).toBe(id);
  for (const id of ['status', 'lights', 'plights', 'power', 'x', '']) expect(allowedScreen(id, 'heater')).toBe('heater');
  expect(allowedScreen('heater', 'light')).toBe('status');
  expect(allowedScreen('printer', 'power')).toBe('power');
});
