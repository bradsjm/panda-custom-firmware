// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Contract: api() rejects a 2xx reply that is not a JSON object (L-19), saveCfg schedules one settings retry 3 s after a
 * failed reload so the UI shows the saved values (F-11), and a committed state document reloads the settings exactly when its
 * cfg_seq differs from the one the shown settings follow, also when it drops to 0 after a restart, and never without cfg_seq.
 * Defects that fail these tests: api() accepts HTML or arrays as device objects; saveCfg ignores the failed reload and deviceCfg
 * keeps the old value; commitState reloads on every state document, never reloads, compares with "greater than" so a restart
 * keeps stale settings, or reloads for an older firmware that sends no cfg_seq.
 * Why no stronger test exists: the live transport tests do not exercise malformed HTTP bodies, save retries or cfg_seq. */
import { afterAll, afterEach, beforeEach, expect, jest, test } from 'bun:test';
/* http.ts reaches the store, which reads matchMedia at load; a stub replaces the browser API. */
const realMatchMedia = globalThis.matchMedia;
globalThis.matchMedia ??= () => ({ matches: false, addEventListener() {} });
/* A static import would load the store, which reads matchMedia at load, before the stub above exists. */
const { commitState, get, saveCfg } = await import('../api/http');
const { deviceCfg, deviceState } = await import('../store');

/* The shared settings and state documents before any test, restored after each test. */
const initialCfg = deviceCfg.value;
const initialState = deviceState.value;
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
  deviceState.value = initialState;
  if (stopWatch) {
    stopWatch();
    stopWatch = undefined;
  }
});
afterAll(() => {
  if (realMatchMedia === undefined) delete globalThis.matchMedia;
  else globalThis.matchMedia = realMatchMedia;
});

test('a 2xx reply that is not a JSON object rejects', async () => {
  for (const body of ['<html></html>', '[]']) {
    globalThis.fetch = async () => new Response(body, { status: 200 });
    await expect(get('/api/state')).rejects.toBeInstanceOf(Error);
  }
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

test('a state document reloads the settings only when cfg_seq differs', async () => {
  /* gets: the settings requests, in order; n: the number of each answer, so each reload commits a new document. */
  const gets = [];
  let n = 0;
  globalThis.fetch = async path => {
    if (path === '/api/settings') gets.push(path);
    return new Response(JSON.stringify({ marker: `cfg-${++n}` }), { status: 200 });
  };
  deviceCfg.value = { marker: 'old' };
  /* A first sequence differs from none seen yet, so it reloads; the store write of the answer ends the wait. */
  let committed = changeOf(deviceCfg);
  commitState({ cfg_seq: 41 });
  expect(gets.length).toBe(1);
  await committed;
  expect(deviceCfg.value).toEqual({ marker: 'cfg-1' });
  /* The same sequence again reloads nothing. */
  commitState({ cfg_seq: 41 });
  expect(gets.length).toBe(1);
  /* A restart starts the counter again at 0: lower, but different, so it reloads. */
  committed = changeOf(deviceCfg);
  commitState({ cfg_seq: 0 });
  expect(gets.length).toBe(2);
  await committed;
  expect(deviceCfg.value).toEqual({ marker: 'cfg-2' });
  /* An older firmware sends no cfg_seq, and its state documents reload nothing. */
  commitState({ uptime_s: 5 });
  commitState({ uptime_s: 6 });
  expect(gets.length).toBe(2);
});

/* Resolves at the next write of a store signal, so a test waits for the commit, not for time. */
function changeOf(sig) {
  /* first: true for the subscribe call, which reports the current value. */
  let first = true;
  return new Promise(res => {
    stopWatch = sig.subscribe(() => {
      if (first) {
        first = false;
        return;
      }
      stopWatch();
      stopWatch = undefined;
      res();
    });
  });
}
