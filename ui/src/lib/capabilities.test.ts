// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
import { expect, test } from 'bun:test';
import { allowedScreen, resolveCaps, resolveFamily } from './capabilities';

const lightCfg = { device: {}, wifi: {}, ha: {}, printer: {}, light: {}, source: 'none' };
const lightSt = { wifi: {}, ha: {}, printer: {}, light: {} };
const powerCfg = { device: {}, wifi: {}, ha: {}, pwr: { protect: {}, touch: {} } };
const powerSt = { wifi: {}, ha: {}, power: { meter: {}, touch: {}, protect: {} } };

test('missing features and missing family keys resolve to light', () => {
  expect(resolveCaps(undefined)).toEqual({ light: true, power: false, touch: false });
  expect(resolveCaps({ audio: false, logo: true, ring: true, diagnostics: false })).toEqual({ light: true, power: false, touch: false });
});

test('explicit family keys are authoritative; contradictions are rejected', () => {
  expect(resolveCaps({ light: false, power: true, touch: true })).toEqual({ light: false, power: true, touch: true });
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
