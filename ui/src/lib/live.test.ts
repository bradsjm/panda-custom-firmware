// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Contract: a silent WebSocket starts polling at once without waiting for onclose (F-12), and a slow poll reply never replaces
 * state that a newer WebSocket delivered (L-20).
 * Defects that fail these tests: the watchdog only calls close() and waits for onclose, so no poll starts; pollState writes
 * its reply after the socket opened, so the poll marker overwrites the WebSocket marker.
 * Why no stronger test exists: no other test imports ui/src/api/, so neither path has any coverage. */
import { afterAll, afterEach, beforeEach, expect, jest, test } from 'bun:test';
/* live.ts reaches the store, which reads matchMedia at load; a stub replaces the browser API. */
const realMatchMedia = globalThis.matchMedia;
globalThis.matchMedia ??= () => ({ matches: false, addEventListener() {} });
/* A static import would load the store, which reads matchMedia at load, before the stub above exists. */
const { deviceCfg, deviceState, info, log, logAdd, reach } = await import('../store');

/* saved: the shared signals before any test. The live callbacks and the reconnect loads change all of them. */
const saved = {
  cfg: deviceCfg.value,
  state: deviceState.value,
  info: info.value,
  log: log.value,
  logAdd: logAdd.value,
  reach: reach.value,
};

const realFetch = globalThis.fetch;
const realWebSocket = globalThis.WebSocket;
const realLocation = globalThis.location;
const realImmediate = globalThis.setImmediate;

/* socks: every fake socket that startLive opened, in order. */
let socks = [];
/* Fake socket. close() does nothing and never calls onclose, like a link that lost power. */
class FakeSocket {
  constructor() {
    socks.push(this);
  }
  close() {}
}

/* Lets pending promises and native body reads settle without the fake clock. */
async function settle() {
  for (let i = 0; i < 20; i++) await new Promise(r => realImmediate(r));
}

beforeEach(() => {
  socks = [];
  jest.useFakeTimers();
  globalThis.WebSocket = FakeSocket;
  globalThis.location = { protocol: 'http:', host: 'panda.local' };
});
afterEach(() => {
  jest.useRealTimers();
  globalThis.fetch = realFetch;
  globalThis.WebSocket = realWebSocket;
  globalThis.location = realLocation;
  deviceCfg.value = saved.cfg;
  deviceState.value = saved.state;
  info.value = saved.info;
  log.value = saved.log;
  logAdd.value = saved.logAdd;
  reach.value = saved.reach;
});
afterAll(() => {
  if (realMatchMedia === undefined) delete globalThis.matchMedia;
  else globalThis.matchMedia = realMatchMedia;
});

test('a silent socket starts polling without onclose', async () => {
  let stateGets = 0;
  globalThis.fetch = async path => {
    if (path === '/api/state') stateGets++;
    return new Response(JSON.stringify({ marker: 'poll', log_seq: 0 }), { status: 200 });
  };
  const { startLive } = await import('../api/live?f12');
  startLive();
  socks[0].onopen();
  socks[0].onmessage({ data: JSON.stringify({ type: 'state', marker: 'ws', log_seq: 0 }) });
  await settle();
  expect(stateGets).toBe(0);
  jest.advanceTimersByTime(16000);
  await settle();
  expect(stateGets).toBeGreaterThanOrEqual(1);
});

test('a slow poll reply does not replace WebSocket state', async () => {
  let release;
  const held = new Promise(r => {
    release = r;
  });
  globalThis.fetch = async path => {
    if (path === '/api/state') {
      await held;
      return new Response(JSON.stringify({ marker: 'poll-late', log_seq: 0 }), { status: 200 });
    }
    return new Response('{}', { status: 200 });
  };
  const { startLive } = await import('../api/live?l20');
  startLive();
  /* A close starts polling; the held reply stays pending. */
  socks[0].onclose();
  jest.advanceTimersByTime(1300);
  expect(socks.length).toBe(2);
  socks[1].onopen();
  socks[1].onmessage({ data: JSON.stringify({ type: 'state', marker: 'ws-new', log_seq: 0 }) });
  expect(deviceState.value.marker).toBe('ws-new');
  release();
  await settle();
  expect(deviceState.value.marker).toBe('ws-new');
});

/* Contract: a log message with a lower sequence number replaces the log (L-08). Defect: the events of a cleared log stay in a
 * second tab, because the empty message is appended. No other test delivers a log message. */
test('a log message with a lower sequence number replaces the log', async () => {
  globalThis.fetch = async () => new Response(JSON.stringify({ log_seq: 0 }), { status: 200 });
  const { startLive } = await import('../api/live?l08');
  startLive();
  const sock = socks[socks.length - 1];
  sock.onopen();
  sock.onmessage({ data: JSON.stringify({ type: 'log', seq: 7, events: [{ t: 1, level: 'info', msg: 'a' }] }) });
  sock.onmessage({ data: JSON.stringify({ type: 'log', seq: 8, events: [{ t: 2, level: 'info', msg: 'b' }] }) });
  expect(log.value.ev.length).toBe(2);
  sock.onmessage({ data: JSON.stringify({ type: 'log', seq: 0, events: [] }) });
  expect(log.value).toEqual({ seq: 0, ev: [] });
});
