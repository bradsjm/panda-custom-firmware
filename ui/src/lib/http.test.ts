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
/* The unsubscribe of the settings watcher that a test leaves open, so it cannot fire in a later test. */
let stopWatch;

beforeEach(() => {
  jest.useFakeTimers();
});
afterEach(() => {
  jest.useRealTimers();
  globalThis.fetch = realFetch;
  deviceCfg.value = initialCfg;
  if (stopWatch) {
    stopWatch();
    stopWatch = undefined;
  }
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
  /* fresh: the settings document that the retry loads; calls: the method and path of every request, in order. */
  const fresh = { marker: 'saved-values' };
  const calls = [];
  globalThis.fetch = async (path, opt) => {
    /* method: the HTTP method of this request. */
    const method = (opt && opt.method) || 'GET';
    calls.push(`${method} ${path}`);
    if (method === 'POST') return new Response('{"ok":true}', { status: 200 });
    /* The first settings reload fails, so the scheduled retry is what answers with the saved document. */
    if (calls.filter(c => c === 'GET /api/settings').length === 1) throw new Error('down');
    return new Response(JSON.stringify(fresh), { status: 200 });
  };
  deviceCfg.value = { marker: 'old-values' };
  /* committed: resolves when the settings store takes the retried document, so the test waits for the commit, not for time. */
  const committed = new Promise(res => {
    stopWatch = deviceCfg.subscribe(v => {
      if (!v || v.marker !== 'saved-values') return;
      stopWatch();
      stopWatch = undefined;
      res();
    });
  });
  await saveCfg({ x: 1 });
  /* The save worked but its reload failed, so the old document stays and no retry has run. */
  expect(calls).toEqual(['POST /api/settings', 'GET /api/settings']);
  expect(deviceCfg.value).toEqual({ marker: 'old-values' });
  jest.advanceTimersByTime(2900);
  expect(calls).toEqual(['POST /api/settings', 'GET /api/settings']);
  jest.advanceTimersByTime(100);
  await committed;
  expect(deviceCfg.value).toEqual(fresh);
  /* One retry, and the success of that retry schedules no further one. */
  jest.advanceTimersByTime(3000);
  expect(calls).toEqual(['POST /api/settings', 'GET /api/settings', 'GET /api/settings']);
});
