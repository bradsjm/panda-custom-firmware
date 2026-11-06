/* Live connection: WebSocket with backoff, polling while it is down. */
import { deviceState, log, logAdd, reach } from '../store';
import type { DeviceState, LogEvent } from './types';
import { get, loadCfg, loadInfo, loadLog } from './http';

/* Connection state: socket, open flag, retry count, poll timer, first-log flag, last message time, watchdog started. */
const LIVE = { ws: null as WebSocket | null, up: false, tries: 0, poll: 0, fresh: false, seen: 0, watching: false };

/* Takes a new state document. */
function setState(s: DeviceState): void {
  deviceState.value = s;
  if (!LIVE.up && s.log_seq !== log.value.seq) {
    loadLog().catch(() => {
      /* retried with the next poll */
    });
  }
}

/* Takes a WebSocket log message. The first one after connect holds the whole log. */
function takeLog(m: { seq: number; events?: LogEvent[] }): void {
  /* add: the new events, or null when the message replaces the whole log. */
  const add = LIVE.fresh ? null : m.events || [];
  let ev: LogEvent[];
  if (LIVE.fresh) {
    ev = m.events || [];
    LIVE.fresh = false;
  } else ev = [...log.value.ev, ...add!];
  if (ev.length > 64) ev = ev.slice(ev.length - 64);
  log.value = { seq: m.seq, ev };
  logAdd.value = { n: (logAdd.value?.n ?? 0) + 1, add };
}

/* Records whether the device answers. After an outage, reloads settings and identity, because it may have restarted. */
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
  LIVE.ws = ws;
  ws.onopen = () => {
    LIVE.up = true;
    LIVE.tries = 0;
    LIVE.fresh = true;
    LIVE.seen = Date.now();
    pollStop();
    setReach(true);
  };
  ws.onmessage = e => {
    /* m: the parsed message. */
    let m: { type?: string } & Record<string, unknown>;
    LIVE.seen = Date.now();
    try {
      m = JSON.parse(e.data as string);
    } catch {
      return;
    }
    if (m.type === 'state') {
      delete m.type;
      setState(m as unknown as DeviceState);
    } else if (m.type === 'log') takeLog(m as unknown as { seq: number; events: LogEvent[] });
  };
  ws.onclose = () => {
    if (LIVE.ws !== ws) return;
    LIVE.ws = null;
    LIVE.up = false;
    pollStart();
    wsRetry();
  };
  ws.onerror = () => ws.close();
}

/* Schedules the next WebSocket attempt with backoff from 1 s to 30 s. */
function wsRetry(): void {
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

/* Reads the state once while the WebSocket is down. */
async function pollState(): Promise<void> {
  try {
    setState(await get<DeviceState>('/api/state'));
    setReach(true);
  } catch {
    setReach(false);
  }
}

/* Opens the live connection and starts the silent-socket watchdog. */
export function startLive(): void {
  if (!LIVE.watching) {
    LIVE.watching = true;
    /* The server sends state at least every 5 s, so a 12 s silence means the socket is dead. */
    setInterval(() => {
      if (LIVE.up && Date.now() - LIVE.seen > 12000) LIVE.ws?.close();
    }, 4000);
  }
  wsOpen();
}
