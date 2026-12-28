// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Contract: failed or silent sockets fall back to serial polls with socket retry backoff. New live state and logs win.
 * Defects: a stuck handshake disables fallback, overlapping reads starve updates, or old callbacks undo recovery or log clears.
 * No other suite drives WebSocket events alongside delayed HTTP responses. */
import { setImmediate } from 'node:timers/promises';
import { afterAll, afterEach, beforeEach, expect, jest, test } from 'bun:test';
/* live.ts reaches the store, which reads matchMedia at load; a stub replaces the browser API. */
const realMatchMedia = globalThis.matchMedia;
globalThis.matchMedia ??= () => ({ matches: false, addEventListener() {} });
/* A static import would load the store, which reads matchMedia at load, before the stub above exists. */
const { deviceCfg, deviceState, info, log, logAdd, reach, seenAt } = await import('../store');

/* saved: the shared signals before any test. The live callbacks and the reconnect loads change all of them, and every state
 * commit writes seenAt too. */
const saved = {
  cfg: deviceCfg.value,
  state: deviceState.value,
  info: info.value,
  log: log.value,
  logAdd: logAdd.value,
  reach: reach.value,
  seenAt: seenAt.value,
};

const realFetch = globalThis.fetch;
const realWebSocket = globalThis.WebSocket;
const realLocation = globalThis.location;

/* socks: every fake socket that startLive opened, in order. */
let socks = [];
/* Fake socket. close() does nothing and never calls onclose, like a link that lost power. */
class FakeSocket {
  constructor() {
    socks.push(this);
  }
  close() {}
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
  seenAt.value = saved.seenAt;
});
afterAll(() => {
  if (realMatchMedia === undefined) delete globalThis.matchMedia;
  else globalThis.matchMedia = realMatchMedia;
});

test('constructor failure starts polling and a slow state reply survives the next tick', async () => {
  globalThis.WebSocket = class { constructor() { throw new Error(); } };
  const reply = Promise.withResolvers();
  let reads = 0;
  globalThis.fetch = path => {
    if (path === '/api/state') reads++;
    return reply.promise;
  };
  const { startLive } = await import('../api/live?constructor');
  startLive();
  expect(reads).toBe(1);
  jest.advanceTimersByTime(6100);
  expect(reads).toBe(1);
  reply.resolve(new Response('{"marker":"slow","log_seq":0}'));
  await until(deviceState, v => v?.marker === 'slow');
});

test('a stalled handshake starts polling and its callbacks cannot take over the next connection', async () => {
  globalThis.fetch = async () => new Response('{"marker":"fallback","log_seq":0}');
  const { startLive } = await import('../api/live?connecting');
  startLive();
  jest.advanceTimersByTime(17300);
  expect(socks.length).toBe(2);
  await until(deviceState, v => v?.marker === 'fallback');
  socks[1].onopen();
  socks[1].onmessage({ data: '{"type":"state","marker":"new"}' });
  socks[0].onopen();
  socks[0].onmessage({ data: '{"type":"state","marker":"old"}' });
  expect(deviceState.value.marker).toBe('new');
});

test('consecutive failed handshakes back off even after a long previous session', async () => {
  let reads = 0;
  globalThis.fetch = async path => new Response(JSON.stringify(
    path === '/api/state' ? { log_seq: 0, marker: ++reads } : {},
  ));
  const { startLive } = await import('../api/live?backoff');
  startLive();
  socks[0].onopen();
  jest.advanceTimersByTime(10500);
  socks[0].onclose();
  await until(deviceState, v => v?.marker === 1);
  /* The store updates before pollState clears its pending read. Finish that turn before the next poll tick. */
  await setImmediate();
  jest.advanceTimersByTime(1300);
  socks[1].onclose();
  /* The first retry takes 800 to 1200 ms, the second 1600 to 2400 ms. */
  jest.advanceTimersByTime(1300);
  expect(socks.length).toBe(2);
  jest.advanceTimersByTime(1100);
  expect(socks.length).toBe(3);
  await until(deviceState, v => v?.marker === 2);
});

test('a silent socket starts polling without onclose', async () => {
  /* stateGets: the number of /api/state requests, so a test that never starts the poll cannot pass. */
  let stateGets = 0;
  globalThis.fetch = async path => {
    if (path === '/api/state') stateGets++;
    return new Response(JSON.stringify({ marker: 'poll', log_seq: 0 }), { status: 200 });
  };
  const { startLive } = await import('../api/live?f12');
  startLive();
  socks[0].onopen();
  socks[0].onmessage({ data: JSON.stringify({ type: 'state', marker: 'ws', log_seq: 0 }) });
  /* A live socket does not poll: the request starts only when the watchdog sees 12 s of silence, at its 16 s tick. */
  expect(stateGets).toBe(0);
  jest.advanceTimersByTime(16000);
  expect(stateGets).toBe(1);
  /* The reply, not the request, is the state the page shows; the store write is the event that ends the wait. */
  await until(deviceState, v => v !== null && v.marker === 'poll');
  expect(deviceState.value.marker).toBe('poll');
});

/* Resolves when one store signal holds a value that passes the check, so the tests wait for the store write itself. */
function until(sig, ok) {
  return new Promise(r => {
    /* stop: the subscription, released once the value arrives. */
    const stop = sig.subscribe(v => {
      if (ok(v)) {
        queueMicrotask(() => stop());
        r();
      }
    });
  });
}

test('a slow poll reply does not replace WebSocket state', async () => {
  /* pollHeld: the body of the poll reply, released by releasePoll; armed: set once the poll reply is released, so only the
   * reloads that the finished poll issues return the reload markers; stateGets: the number of /api/state requests, so a test
   * that never starts the poll cannot pass. */
  let releasePoll;
  const pollHeld = new Promise(r => {
    releasePoll = r;
  });
  let armed = false;
  let stateGets = 0;
  globalThis.fetch = async path => {
    if (path === '/api/state') {
      stateGets++;
      await pollHeld;
      return new Response(JSON.stringify({ marker: 'poll-late', log_seq: 0 }), { status: 200 });
    }
    /* The document reloads that the poll issues after its state guard, which only a finished poll reaches. */
    if (armed && path === '/api/info') return new Response(JSON.stringify({ reload: 'info' }), { status: 200 });
    if (armed && path === '/api/settings') return new Response(JSON.stringify({ reload: 'cfg' }), { status: 200 });
    return new Response('{}', { status: 200 });
  };
  const { setReach, startLive } = await import('../api/live?l20');
  startLive();
  /* A close starts polling; the poll reply stays held. */
  socks[0].onclose();
  expect(stateGets).toBe(1);
  jest.advanceTimersByTime(1300);
  expect(socks.length).toBe(2);
  socks[1].onopen();
  socks[1].onmessage({ data: JSON.stringify({ type: 'state', marker: 'ws-new', log_seq: 0 }) });
  expect(deviceState.value.marker).toBe('ws-new');
  /* An unreachable report makes the end of the poll reload both device documents; the test waits until the store holds both
   * reloads, which the poll writes only after its state guard. */
  setReach(false);
  const reloaded = Promise.all([
    until(info, v => v && v.reload === 'info'),
    until(deviceCfg, v => v && v.reload === 'cfg'),
  ]);
  armed = true;
  releasePoll();
  await reloaded;
  expect(deviceState.value.marker).toBe('ws-new');
});

test('the newest successful log read wins in either response order, including after a clear', async () => {
  const { loadLog } = await import('../api/http');
  for (const order of [[0, 1], [1, 0]]) {
    const responses = [Promise.withResolvers(), Promise.withResolvers()];
    let next = 0;
    globalThis.fetch = () => responses[next++].promise;
    const pending = [loadLog(), loadLog()];
    const docs = [{ seq: 8, events: [{}] }, { seq: 0, events: [] }];
    for (const i of order) {
      responses[i].resolve(Response.json(docs[i]));
      await pending[i];
    }
    expect(log.value).toEqual({ seq: 0, ev: [] });
  }
});

test('a failed poll and stale log read cannot undo a live reconnect and log clear', async () => {
  const state = Promise.withResolvers();
  const history = Promise.withResolvers();
  globalThis.fetch = path => path === '/api/state' ? state.promise : history.promise;
  const { startLive } = await import('../api/live?recovered');
  const { loadLog } = await import('../api/http');
  const pending = loadLog();
  startLive();
  socks[0].onclose();
  jest.advanceTimersByTime(1300);
  socks[1].onopen();
  socks[1].onmessage({ data: '{"type":"log","seq":8,"events":[{}]}' });
  socks[1].onmessage({ data: '{"type":"log","seq":0,"events":[]}' });
  state.reject(new Error());
  history.resolve(new Response('{"seq":7,"events":[{}]}'));
  await pending;
  expect(reach.value).toBe(true);
  expect(log.value).toEqual({ seq: 0, ev: [] });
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
