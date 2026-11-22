// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Contract: api() rejects a 2xx reply that is not a JSON object (L-19), and saveCfg schedules one settings retry 3 s after a
 * failed reload so the UI shows the saved values (F-11).
 * Defects that fail these tests: api() resolves null for an HTML 200 reply; saveCfg ignores the failed reload and deviceCfg
 * keeps the old value.
 * Why no stronger test exists: no other test imports ui/src/api/, so neither path has any coverage. */
import { afterAll, afterEach, beforeEach, expect, jest, test } from 'bun:test';
/* http.ts reaches the store, which reads matchMedia at load; a stub replaces the browser API. */
const realMatchMedia = globalThis.matchMedia;
globalThis.matchMedia ??= () => ({ matches: false, addEventListener() {} });
/* A static import would load the store, which reads matchMedia at load, before the stub above exists. */
const { get, saveCfg } = await import('../api/http');
const { deviceCfg } = await import('../store');

/* The shared settings document before any test, restored after the file's tests. */
const initialCfg = deviceCfg.value;
const realFetch = globalThis.fetch;
const realImmediate = globalThis.setImmediate;

/* Lets pending promises and native body reads settle without the fake clock. */
async function settle() {
  for (let i = 0; i < 20; i++) await new Promise(r => realImmediate(r));
}

beforeEach(() => {
  jest.useFakeTimers();
});
afterEach(() => {
  jest.useRealTimers();
  globalThis.fetch = realFetch;
  deviceCfg.value = initialCfg;
});
afterAll(() => {
  if (realMatchMedia === undefined) delete globalThis.matchMedia;
  else globalThis.matchMedia = realMatchMedia;
});

test('a 2xx reply that is not JSON rejects', async () => {
  globalThis.fetch = async () => new Response('<html></html>', { status: 200 });
  let failed = false;
  await get('/api/state').catch(() => {
    failed = true;
  });
  expect(failed).toBe(true);
});

test('a failed reload after a save retries once after 3 s', async () => {
  const fresh = { marker: 'saved-values' };
  let settingsGets = 0;
  globalThis.fetch = async (path, opt) => {
    if (opt && opt.method === 'POST') return new Response('{"ok":true}', { status: 200 });
    settingsGets++;
    if (settingsGets === 1) throw new Error('down');
    return new Response(JSON.stringify(fresh), { status: 200 });
  };
  deviceCfg.value = { marker: 'old-values' };
  await saveCfg({ x: 1 });
  await settle();
  expect(deviceCfg.value).not.toEqual(fresh);
  jest.advanceTimersByTime(2900);
  await settle();
  expect(deviceCfg.value).not.toEqual(fresh);
  jest.advanceTimersByTime(100);
  await settle();
  expect(deviceCfg.value).toEqual(fresh);
});
