// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Device API access from docs/API.md. Every failure becomes an Error with plain words. */
import { t } from '../i18n';
import { deviceCfg, deviceState, info, log, seenAt } from '../store';
import type { CommandAnswer, DeviceSettings, DeviceState, Info, LogDocument, SaveAnswer, SettingsPatch } from './types';

/* Calls one device endpoint and returns its JSON.
 * Every call ends within 8 s, body included, so a lost hotspot or a restarting device never leaves a spinner running. */
async function api<T>(path: string, opt: RequestInit = {}): Promise<T> {
  /* ctl: aborts the request; timer: the 8 s deadline, cleared when the call ends; r: the HTTP response; j: its JSON body, or null. */
  const ctl = new AbortController();
  const timer = setTimeout(() => ctl.abort(), 8000);
  let r: Response;
  let j: unknown = null;
  try {
    try {
      r = await fetch(path, { cache: 'no-store', signal: ctl.signal, ...opt });
    } catch {
      throw new Error(t('err_net'));
    }
    try {
      j = await r.json();
    } catch {
      if (ctl.signal.aborted) throw new Error(t('err_net')); /* else empty or not JSON */
    }
    /* body: the answer object, when the body is one. */
    const body = j as { ok?: boolean; error?: string } | null;
    if (!r.ok || (body && body.ok === false)) throw new Error((body && body.error) || t('err_http', r.status));
    /* A 2xx reply that is not a JSON object, such as a captive portal page, is not a device answer. */
    if (typeof j !== 'object' || j === null || Array.isArray(j)) throw new Error(t('err_http', r.status));
    return j as T;
  } finally {
    clearTimeout(timer);
  }
}

/* Sends GET to a device endpoint. */
export const get = <T,>(p: string): Promise<T> => api<T>(p);
/* Sends a JSON POST to a device endpoint. */
export const post = <T,>(p: string, b: unknown): Promise<T> =>
  api<T>(p, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(b) });
/* Sends one command to /api/command. A 202 answer resolves with pending true: the command continues. */
export const cmd = (c: string, x: Record<string, unknown> = {}): Promise<CommandAnswer> => post('/api/command', { cmd: c, ...x });

/* The number of state commits so far. A state read commits only when no newer state arrived during the read. */
let stateGen = 0;
/* The number of state reads started so far. Only the newest read may commit, so an older read cannot discard a newer one. */
let stateReq = 0;
/* The number of settings loads started so far. Only the newest load commits its document. */
let cfgGen = 0;
/* The settings sequence (cfg_seq) of the newest state document when the newest settings load started, so the shown settings are at
 * least that new. undefined before the first load, after a failed load, and on a firmware without cfg_seq. */
let cfgSeen: number | undefined;

/* Commits a new state document, records its arrival time, and marks every older state read as stale. A cfg_seq that differs from the
 * one of the shown settings reloads them, because Home Assistant, the Touch, a panel button, or another page changed them. The
 * check is "not equal", because the counter starts again at 0 after a restart. Without cfg_seq (older firmware) only the reconnect
 * reloads the settings (live.ts setReach). Before the first settings load (start-up) the start-up load covers it. */
export function commitState(s: DeviceState): void {
  stateGen++;
  deviceState.value = s;
  seenAt.value = Date.now();
  if (s.cfg_seq !== undefined && s.cfg_seq !== cfgSeen && deviceCfg.peek()) {
    refreshCfg().catch(() => {
      /* the next state document or the reconnect reloads it */
    });
  }
}

/* Reads the settings document for the newest load. Returns null when a newer load started meanwhile, so the caller commits nothing.
 * The load records the settings sequence of the shown state at its start; a failure clears it, so the next state document retries. */
async function readCfg(): Promise<DeviceSettings | null> {
  /* gen: the number of this load; n: the loaded settings document. */
  const gen = ++cfgGen;
  cfgSeen = deviceState.peek()?.cfg_seq;
  try {
    const n = await get<DeviceSettings>('/api/settings');
    return gen === cfgGen ? n : null;
  } catch (e) {
    if (gen === cfgGen) cfgSeen = undefined;
    throw e;
  }
}
/* Loads the settings document. A load that a newer load overtook does not replace the newer document. */
export async function loadCfg(): Promise<void> {
  /* n: the loaded settings document, or null when a newer load overtook it. */
  const n = await readCfg();
  if (n) deviceCfg.value = n;
}
/* Reloads the settings document and replaces it only when it changed, so open forms and drafts see no new object without a change. */
export async function refreshCfg(): Promise<void> {
  /* n: the new settings document, or null when a newer load overtook it. */
  const n = await readCfg();
  if (n && JSON.stringify(n) !== JSON.stringify(deviceCfg.peek())) deviceCfg.value = n;
}
/* Reads the state document once and commits it, unless a newer state arrived or a newer read started while it ran. Returns the
 * committed document, or null when it was stale. Command results and the poll without a WebSocket use it. */
export async function loadState(): Promise<DeviceState | null> {
  /* gen: the state commit count before the read; req: the number of this read; s: the read state document. */
  const gen = stateGen;
  const req = ++stateReq;
  const s = await get<DeviceState>('/api/state');
  if (req !== stateReq || gen !== stateGen) return null;
  commitState(s);
  return s;
}
/* Saves a partial settings document, then reloads the settings. Returns the device answer. */
export async function saveCfg(patch: SettingsPatch): Promise<SaveAnswer> {
  /* r: the device answer with the changed groups. */
  const r = await post<SaveAnswer>('/api/settings', patch);
  await loadCfg().catch(() => {
    /* The save worked but the reload failed, so one retry after 3 s shows the saved values. */
    setTimeout(() => refreshCfg().catch(() => {}), 3000);
  });
  return r;
}
/* Loads the firmware identity. */
export async function loadInfo(): Promise<void> {
  info.value = await get<Info>('/api/info');
}
/* Orders HTTP requests at start and socket messages and local clears on arrival. */
let logOrder = 0;
/* Last successful update. A failed or slow request does not block earlier results. */
let logShown = 0;

/* Commits a log update only if nothing newer won, even when a clear reused the sequence. */
export function commitLog(next: typeof log.value, order = ++logOrder): void {
  if (order <= logShown) return;
  logShown = order;
  log.value = next;
}

/* Loads the whole event log. */
export async function loadLog(): Promise<void> {
  const order = ++logOrder; /**< Position of this request among all log updates. */
  const j = await get<LogDocument>('/api/log'); /**< Full log at the time of the request. */
  commitLog({ seq: j.seq, ev: j.events || [] }, order);
}
