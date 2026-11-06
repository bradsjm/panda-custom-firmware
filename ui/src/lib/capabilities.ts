/* Product family resolution from /api/info features and the device documents, and the route guard. Pure, with no store access. */
import type { DeviceSettings, DeviceState, Features, PowerSettings, PowerState, Settings, State } from '../api/types';

/* The resolved product family: light, power, loading while the identity is unknown, or bad for an unsupported document. */
export type Family = 'light' | 'power' | 'loading' | 'bad';
/* The resolved family capabilities. */
export interface Caps {
  light: boolean;
  power: boolean;
  touch: boolean;
}

/* Returns true for a plain object. */
const isObj = (v: unknown): v is Record<string, unknown> => !!v && typeof v === 'object' && !Array.isArray(v);
/* Returns true when a document has every named member as an object, so a family view can read it. */
const has = (d: unknown, ...k: string[]): boolean => isObj(d) && k.every(n => isObj(d[n]));
/* Returns true when a document is a light settings document without a power section. */
export const isLightCfg = (d: DeviceSettings | null): d is Settings => has(d, 'device', 'wifi', 'ha', 'printer', 'light') && !('pwr' in d!);
/* Returns true when a document is a power settings document without light members. */
export const isPowerCfg = (d: DeviceSettings | null): d is PowerSettings =>
  has(d, 'device', 'wifi', 'ha', 'pwr') && has((d as PowerSettings).pwr, 'protect', 'touch') && !('light' in d!) && !('printer' in d!);
/* Returns true when a document is a light state document without a power member. */
export const isLightState = (d: DeviceState | null): d is State => has(d, 'wifi', 'ha', 'printer', 'light') && !('power' in d!);
/* Returns true when a document is a power state document without light members. */
export const isPowerState = (d: DeviceState | null): d is PowerState =>
  has(d, 'wifi', 'ha', 'power') && has((d as PowerState).power, 'meter', 'touch', 'protect') && !('light' in d!);

/* Resolves the family flags. No features object, or one without any family key, is a light product.
 * Explicit keys are authoritative. A contradictory or unknown set returns null. */
export function resolveCaps(f: Partial<Features> | null | undefined): Caps | null {
  if (!isObj(f) || !('light' in f || 'power' in f || 'touch' in f)) return { light: true, power: false, touch: false };
  /* b: true when every present family key is a boolean. */
  const b = (['light', 'power', 'touch'] as const).every(k => !(k in f) || typeof f[k] === 'boolean');
  /* l, p: the explicit family flags. */
  const l = f.light === true, p = f.power === true;
  if (!b || l === p || (f.touch === true && !p)) return null;
  return { light: l, power: p, touch: f.touch === true };
}

/* Resolves the family from the identity and the documents. Without an identity, power documents wait for it,
 * and light documents keep the old-firmware light fallback. A family needs its own documents. */
export function resolveFamily(f: Partial<Features> | null | undefined, known: boolean, c: DeviceSettings | null, s: DeviceState | null): Family {
  if (!c || !s) return 'loading';
  if (!known) return isLightCfg(c) && isLightState(s) ? 'light' : isPowerCfg(c) || isPowerState(s) ? 'loading' : 'bad';
  /* k: the capabilities. */
  const k = resolveCaps(f);
  if (k?.light) return isLightCfg(c) && isLightState(s) ? 'light' : 'bad';
  if (k?.power) return isPowerCfg(c) && isPowerState(s) ? 'power' : 'bad';
  return 'bad';
}

/* The routes of each family and its home. An unsupported product keeps only the common settings pages. */
const ROUTES: Record<Family, string[]> = {
  light: ['status', 'lights', 'plights', 'ha', 'device', 'setup'],
  power: ['power', 'ha', 'device', 'setup'],
  bad: ['device', 'ha'],
  loading: [],
};

/* Returns the permitted screen for a requested id: the id itself, or the home of the family. */
export function allowedScreen(id: string, fam: Family): string {
  return ROUTES[fam].includes(id) ? id : (ROUTES[fam][0] ?? id);
}
