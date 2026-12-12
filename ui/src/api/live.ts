// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Live connection: WebSocket with backoff, polling while it is down. */
import { log, logAdd, reach } from '../store';
import type { DeviceState, LogEvent } from './types';
import { commitLog, commitState, loadCfg, loadInfo, loadLog, loadState } from './http';

/* Tracks the socket, retry count, poll timer and pending state read, first log, last activity and watchdog. */
const LIVE = { ws: null as WebSocket | null, tries: 0, poll: 0, reading: false, fresh: false, seen: 0, watching: false };

/* One WebSocket message (docs/API.md): a state document or a log message, told apart by type. The device is trusted, and
 * resolveFamily checks the members of a state document before a family view reads them. */
type WsMessage = (DeviceState & { type: 'state' }) | { type: 'log'; seq: number; events?: LogEvent[] };

/* Takes a WebSocket log message. The first one after connect holds the whole log. So does one with a lower sequence number, which the device sends after the log was cleared. */
function takeLog(m: { seq: number; events?: LogEvent[] }): void {
  /* whole: true when the message replaces the whole log. */
  const whole = LIVE.fresh || m.seq < log.value.seq;
  /* add: the new events, or null when the message replaces the whole log. */
  const add = whole ? null : m.events || [];
  let ev: LogEvent[];
  if (whole) {
    ev = m.events || [];
    LIVE.fresh = false;
  } else ev = [...log.value.ev, ...add!];
  if (ev.length > 64) ev = ev.slice(ev.length - 64);
  commitLog({ seq: m.seq, ev });
  logAdd.value = { n: (logAdd.value?.n ?? 0) + 1, add };
}

/* Records whether the device answers. After an outage, reloads settings and identity, because it may have restarted. This reload
 * is the only settings refresh of a firmware without cfg_seq. */
export function setReach(v: boolean): void {
  if (reach.value === v) return;
  reach.value = v;
  if (v) {
    loadCfg().catch(() => {});
    loadInfo().catch(() => {});
  }
}

/* Opens the WebSocket. */
function wsOpen(): void {
  /* ws: the new socket. */
  let ws: WebSocket;
  try {
    ws = new WebSocket((location.protocol === 'https:' ? 'wss://' : 'ws://') + location.host + '/ws');
  } catch {
    wsRetry();
    return;
  }
  let opened: number | undefined; /**< Only this socket's open session can reset the retry delay. */
  LIVE.ws = ws;
  LIVE.seen = Date.now();
  ws.onopen = () => {
    if (LIVE.ws !== ws) return;
    opened = Date.now();
    LIVE.fresh = true;
    LIVE.seen = opened;
    pollStop();
    setReach(true);
  };
  ws.onmessage = e => {
    if (LIVE.ws !== ws) return;
    /* m: the parsed message. */
    let m: WsMessage;
    LIVE.seen = Date.now();
    try {
      m = JSON.parse(e.data as string);
    } catch {
      return;
    }
    if (m.type === 'state') {
      /* s: the state document without the message type. */
      const { type: _type, ...s } = m;
      commitState(s);
    } else if (m.type === 'log') takeLog(m);
  };
  ws.onclose = () => {
    if (LIVE.ws !== ws) return;
    if (opened !== undefined && Date.now() - opened >= 10000) LIVE.tries = 0;
    wsRetry();
  };
  ws.onerror = () => {
    if (LIVE.ws === ws) ws.close();
  };
}

/* Detaches the socket before close can fire, starts polling and retries with backoff from 1 s to 30 s. */
function wsRetry(): void {
  LIVE.ws = null;
  pollStart();
  setTimeout(wsOpen, Math.min(30000, 1000 * 2 ** LIVE.tries++) * (0.8 + Math.random() * 0.4));
}

/* Starts polling /api/state every 3 s. */
function pollStart(): void {
  if (!LIVE.poll) {
    LIVE.poll = setInterval(pollState, 3000);
    pollState();
  }
}

/* Stops polling. */
function pollStop(): void {
  clearInterval(LIVE.poll);
  LIVE.poll = 0;
}

/* Reads the state once while the WebSocket is down, through the read-order guard of loadState: a slow reply does not replace newer
 * state from a WebSocket that opened meanwhile. Without the socket no log message arrives, so a new log sequence reloads the log. */
async function pollState(): Promise<void> {
  if (LIVE.reading) return; /* A slow read must finish before another tick can supersede it. */
  LIVE.reading = true;
  const poll = LIVE.poll; /**< A reconnect retires this poll timer and its failures. */
  try {
    /* s: the committed state document, or null when it was stale. */
    const s = await loadState();
    if (s && poll === LIVE.poll && s.log_seq !== log.value.seq) {
      loadLog().catch(() => {
        /* retried with the next poll */
      });
    }
    setReach(true);
  } catch {
    if (poll === LIVE.poll) setReach(false);
  } finally {
    LIVE.reading = false;
  }
}

/* Opens the live connection and starts the silent-socket watchdog. */
export function startLive(): void {
  if (!LIVE.watching) {
    LIVE.watching = true;
    /* The server sends state at least every 5 s, so a 12 s silence means the socket is dead. */
    setInterval(() => {
      if (LIVE.ws && Date.now() - LIVE.seen > 12000) {
        const dead = LIVE.ws; /**< Includes a handshake that never finished. */
        wsRetry();
        dead.close();
      }
    }, 4000);
  }
  wsOpen();
}
