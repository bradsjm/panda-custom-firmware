// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Product family resolution from /api/info features and the device documents, and the route guard. Pure, with no store access. */
import type { DeviceSettings, DeviceState, Features, HeaterSettings, HeaterState, PowerSettings, PowerState, Settings, State } from '../api/types';

/* The resolved product family: light, power, heater, loading while the identity is unknown, or bad for an unsupported document. */
export type Family = 'light' | 'power' | 'heater' | 'loading' | 'bad';
/* The resolved family capabilities. */
export interface Caps {
  light: boolean;
  power: boolean;
  heater: boolean;
  touch: boolean;
}

/* Returns true for a plain object. */
const isObj = (v: unknown): v is Record<string, unknown> => !!v && typeof v === 'object' && !Array.isArray(v);
/* Returns true when a document has every named member as an object, so a family view can read it. */
const has = (d: unknown, ...k: string[]): boolean => isObj(d) && k.every(n => isObj(d[n]));
/* Returns true when a document is a light settings document without a power or heater section. */
export const isLightCfg = (d: DeviceSettings | null): d is Settings =>
  has(d, 'device', 'wifi', 'ha', 'printer', 'light') && !('pwr' in d!) && !('heater' in d!);
/* Returns true when a document is a power settings document without light members. */
export const isPowerCfg = (d: DeviceSettings | null): d is PowerSettings =>
  has(d, 'device', 'wifi', 'ha', 'pwr') && has((d as PowerSettings).pwr, 'protect', 'touch') && !('light' in d!) && !('printer' in d!);
/* Returns true when a document is a light state document without a power or heater member. */
export const isLightState = (d: DeviceState | null): d is State =>
  has(d, 'wifi', 'ha', 'printer', 'light') && !('power' in d!) && !('heater' in d!);
/* Returns true when a document is a power state document without light members. */
export const isPowerState = (d: DeviceState | null): d is PowerState =>
  has(d, 'wifi', 'ha', 'power') && has((d as PowerState).power, 'meter', 'touch', 'protect') && !('light' in d!);
/* The root members of the light and power documents. A heater document has none of them. */
const FOREIGN = ['light', 'pwr', 'power'];
/* Returns true when a document is a heater settings document: the core members, the heater and printer objects, and no light or
 * power member. */
export const isHeaterCfg = (d: DeviceSettings | null): d is HeaterSettings =>
  has(d, 'device', 'wifi', 'ha', 'heater', 'printer') && FOREIGN.every(k => !(k in d!));
/* Returns true when a document is a heater state document: the core members, the heater and printer objects, and no light or power
 * member. */
export const isHeaterState = (d: DeviceState | null): d is HeaterState => has(d, 'wifi', 'ha', 'heater', 'printer') && FOREIGN.every(k => !(k in d!));

/* The family keys of the features object. touch is a power capability, not a family of its own. */
const FAMILY_KEYS = ['light', 'power', 'heater', 'touch'] as const;

/* Resolves the family flags. No features object, or one without any family key, is a light product.
 * Explicit keys are authoritative: exactly one of light, power, and heater is true, and touch needs power. A contradictory or
 * unknown set returns null. */
export function resolveCaps(f: Partial<Features> | null | undefined): Caps | null {
  if (!isObj(f) || !FAMILY_KEYS.some(k => k in f)) return { light: true, power: false, heater: false, touch: false };
  /* b: true when every present family key is a boolean. */
  const b = FAMILY_KEYS.every(k => !(k in f) || typeof f[k] === 'boolean');
  /* l, p, h: the explicit family flags. */
  const l = f.light === true, p = f.power === true, h = f.heater === true;
  if (!b || Number(l) + Number(p) + Number(h) !== 1 || (f.touch === true && !p)) return null;
  return { light: l, power: p, heater: h, touch: f.touch === true };
}

/* Resolves the family from the identity and the documents. Without an identity, power and heater documents wait for it,
 * and light documents keep the old-firmware light fallback. A family needs its own documents. */
export function resolveFamily(f: Partial<Features> | null | undefined, known: boolean, c: DeviceSettings | null, s: DeviceState | null): Family {
  if (!c || !s) return 'loading';
  if (!known) {
    if (isLightCfg(c) && isLightState(s)) return 'light';
    return isPowerCfg(c) || isPowerState(s) || (isHeaterCfg(c) && isHeaterState(s)) ? 'loading' : 'bad';
  }
  /* k: the capabilities. */
  const k = resolveCaps(f);
  if (k?.light) return isLightCfg(c) && isLightState(s) ? 'light' : 'bad';
  if (k?.power) return isPowerCfg(c) && isPowerState(s) ? 'power' : 'bad';
  if (k?.heater) return isHeaterCfg(c) && isHeaterState(s) ? 'heater' : 'bad';
  return 'bad';
}

/* The routes of each family and its home, the first entry. An unsupported product keeps only the common settings pages. */
const ROUTES: Record<Family, string[]> = {
  light: ['status', 'lights', 'plights', 'ha', 'device', 'setup'],
  power: ['power', 'ha', 'device', 'setup'],
  heater: ['heater', 'printer', 'ha', 'device', 'setup'],
  bad: ['device', 'ha'],
  loading: [],
};

/* Returns the permitted screen for a requested id: the id itself, or the home of the family. */
export function allowedScreen(id: string, fam: Family): string {
  return ROUTES[fam].includes(id) ? id : (ROUTES[fam][0] ?? id);
}
