/* Device API access from docs/API.md. Every failure becomes an Error with plain words. */
import { t } from '../i18n';
import { cfg, info, log } from '../store';
import type { Info, LogDocument, SaveAnswer, Settings } from './types';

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
/* Sends one command to /api/command. */
export const cmd = (c: string, x: Record<string, unknown> = {}): Promise<{ ok: boolean }> => post('/api/command', { cmd: c, ...x });

/* Loads the settings document. */
export async function loadCfg(): Promise<Settings> {
  cfg.value = await get<Settings>('/api/settings');
  return cfg.value;
}
/* Reloads the settings document and replaces it only when it changed, so open forms and drafts see no new object without a change.
 * The Lights pages call it on a timer, because the state document does not report settings changes from Home Assistant. */
export async function refreshCfg(): Promise<void> {
  /* n: the new settings document. */
  const n = await get<Settings>('/api/settings');
  if (JSON.stringify(n) !== JSON.stringify(cfg.value)) cfg.value = n;
}
/* Saves a partial settings document, then reloads the settings. Returns the device answer. */
export async function saveCfg(patch: object): Promise<SaveAnswer> {
  /* r: the device answer with the changed groups. */
  const r = await post<SaveAnswer>('/api/settings', patch);
  await loadCfg().catch(() => {
    /* the next state update or reconnect reloads it */
  });
  return r;
}
/* Loads the firmware identity. */
export async function loadInfo(): Promise<void> {
  info.value = await get<Info>('/api/info');
}
/* Loads the whole event log. */
export async function loadLog(): Promise<void> {
  /* j: the log document. */
  const j = await get<LogDocument>('/api/log');
  log.value = { seq: j.seq, ev: j.events || [] };
}
