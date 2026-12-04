// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The settings-file rules: the accepted fields and the checks for an imported document. */
import { t } from '../i18n';
import { FXS, MODES, MUSIC_FXS, MUSIC_PALS, ORDERS, SOURCES, STATES } from '../api/types';
import { IPV4 } from './format';
import { CLASSES } from './heater';

/* A spec that lists the allowed values or a numeric range. */
type ListSpec = readonly (string | number)[];
/* A spec of named settings fields. */
type Fields = { readonly [k: string]: Spec };
/* One settings-field rule: a type tag, a choice list, a number range, or named fields. */
export type Spec = string | ListSpec | Fields;

/* Tells a list spec from a fields spec. */
const isList = (s: Spec): s is ListSpec => typeof s === 'object' && Array.isArray(s);

/* The settings fields that every family shares. */
const CORE: Fields = {
  device: { hostname: 'host', lang: ['en', 'zh'], setup_done: 'b' },
  wifi: { ssid: 's', password: 's', ap_mode: ['auto', 'always', 'off'], ap_ssid: 's', ap_password: 's', ap_ip: 'ip', password_set: 'x', ap_password_set: 'x' },
  ha: { enabled: 'b', host: 's', port: [1, 65535], user: 's', password: 's', discovery: 'b', password_set: 'x' },
};

/* The printer section of the light and heater families (pd_printer_settings.c). */
const PRINTER: Fields = { name: 's', serial: 's', ip: 'ip0', access_code: 's', model: 's', auto_address: 'b', access_code_set: 'x' };

/* Accepted light settings fields. A string is a type, an array of strings is a choice list, an array of two numbers is a range. */
export const SCHEMA: Fields = {
  ...CORE,
  /* The light data sources, including the DDP receiver. */
  source: SOURCES,
  printer: PRINTER,
  /* The light section, with the music mode, the idle music switch, the music profile with its palette, and the logo light. */
  light: {
    power: 'b', mode: MODES, idle_music: 'b', brightness: [0, 100], reverse: 'b', standby_min: 'standby', finish_hold_min: [0, 240], led_count: [1, 100], color_order: ORDERS, current_ma: [100, 1200], manual: 'prof',
    music: { effect: MUSIC_FXS, palette: MUSIC_PALS, color: 'col', brightness: [0, 100], speed: [1, 100], sensitivity: [1, 100] },
    logo: { power: 'b', effect: FXS, color: 'col', brightness: [0, 100], speed: [1, 100] },
    states: 'states',
  },
};

/* Accepted power settings fields from products/pwr/API.md. 'w' is a power limit: null, or a finite number from 10 to 3000 W. */
export const PSCHEMA: Fields = {
  ...CORE,
  pwr: {
    relay_boot: ['off', 'on', 'last'], usb1_follow: 'b', auto_off: 'b', countdown_s: [0, 4294967295],
    /* The bed and nozzle limits of older files: the firmware no longer has them, and the check drops them so the file still imports. */
    auto_off_bed_c: 'x', auto_off_nozzle_c: 'x',
    /* The Touch channel preference of older files: the firmware ignores it, so the check drops it and the file still imports. */
    touch: 'x',
    /* The meter failure delay is fixed at 30 s in the firmware: the check drops the old file member so the file still imports. */
    protect: { limit_w: 'w', limit_s: [5, 600], sustained_w: 'w', sustained_min: [1, 240], meter_fail_off: 'b', meter_fail_min: 'x' },
  },
};

/* The policy fields of one material class: heating on or off, and the class target from 30 to 60 °C. */
const CLS: Fields = { heat: 'b', target_c: [30, 60] };

/* Accepted heater settings fields from products/breath/API.md, "Native settings member". 'off' is a sensor offset: a finite number
 * from -5 to 5 °C. The heater version is reported, never chosen, so the check drops it. */
export const HSCHEMA: Fields = {
  ...CORE,
  /* The heater accepts a printer source or none. */
  source: ['bambu', 'none'],
  printer: PRINTER,
  heater: {
    version: 'x', target_c: [0, 60], filter_trig_c: [0, 120], heat_trig_c: [0, 120],
    dry: { preset: ['pla', 'petg', 'custom'], custom_c: [40, 60], custom_h: [0, 99] },
    classes: Object.fromEntries(CLASSES.map(c => [c, CLS])),
    purge_s: [0, 1800], filter_life_h: [1, 5000], off_chamber_c: 'off', off_element_c: 'off',
  },
};

/* Returns true when a value from a file differs from the saved value at the same path. Objects compare only the keys of the file value. */
export function differs(a: unknown, b: unknown): boolean {
  if (a && typeof a === 'object' && !Array.isArray(a)) {
    return Object.keys(a).some(k => differs((a as Record<string, unknown>)[k], b && typeof b === 'object' ? (b as Record<string, unknown>)[k] : undefined));
  }
  return a !== b;
}

/* Profile fields. speed_fan is optional, like every field of an imported profile. */
export const PROF: Fields = { effect: FXS, color: 'col', brightness: [0, 100], speed: [1, 100], speed_fan: 'b', fill: 'b', rest: 'col' };

/* Checks one value against a spec. Returns the cleaned value, or undefined to drop it. Throws with the field path. */
export function checkVal(path: string, spec: Spec, v: unknown): unknown {
  /* Throws the error for this field. */
  function bad(): never {
    throw new Error(t('imp_field', path));
  }
  if (spec === 'x') return undefined;
  if (isList(spec)) {
    if (typeof spec[0] === 'number') {
      /* lo, hi: the allowed range. */
      const lo = spec[0], hi = Number(spec[1]);
      if (typeof v !== 'number' || !Number.isInteger(v) || v < lo || v > hi) bad();
      return v;
    }
    if (!spec.some(x => x === v)) bad();
    return v;
  }
  if (spec === 'b') {
    if (typeof v !== 'boolean') bad();
    return v;
  }
  if (spec === 'w') {
    if (v !== null && (typeof v !== 'number' || !Number.isFinite(v) || v < 10 || v > 3000)) bad();
    return v;
  }
  if (spec === 'off') {
    if (typeof v !== 'number' || !Number.isFinite(v) || v < -5 || v > 5) bad();
    return v;
  }
  if (spec === 's') {
    if (typeof v !== 'string' || v.length > 64) bad();
    return v;
  }
  if (spec === 'host') {
    if (typeof v !== 'string' || !/^[a-z0-9]([a-z0-9-]{0,29}[a-z0-9])?$/i.test(v)) bad();
    return v;
  }
  if (spec === 'ip' || spec === 'ip0') {
    if (typeof v !== 'string' || !(IPV4.test(v) || (spec === 'ip0' && v === ''))) bad();
    return v;
  }
  if (spec === 'col') {
    if (typeof v !== 'string' || !/^#[0-9a-f]{6}$/i.test(v)) throw new Error(t('imp_field', path));
    return v.toLowerCase();
  }
  if (spec === 'standby') {
    if (typeof v !== 'number' || !Number.isInteger(v) || !(v === 0 || (v >= 5 && v <= 240))) bad();
    return v;
  }
  if (spec === 'prof') return checkObj(path, PROF, v);
  if (spec === 'states') {
    if (!v || typeof v !== 'object' || Array.isArray(v)) throw new Error(t('imp_field', path));
    /* fields: the untyped state profiles; o: the cleaned states. */
    const fields = v as Record<string, unknown>;
    const o: Record<string, unknown> = {};
    Object.keys(v).forEach(k => {
      if (!STATES.some(s => s === k)) throw new Error(t('imp_field', path + '.' + k));
      o[k] = checkObj(path + '.' + k, PROF, fields[k]);
    });
    return o;
  }
  return checkObj(path, spec, v);
}

/* Checks an object against a spec of fields. Unknown fields are errors. */
export function checkObj(path: string, spec: Spec, v: unknown): Record<string, unknown> {
  if (!v || typeof v !== 'object' || Array.isArray(v)) throw new Error(t('imp_field', path));
  if (typeof spec !== 'object' || isList(spec)) throw new Error(t('imp_field', path));
  /* fields: the untyped object's values; o: the cleaned object. */
  const fields = v as Record<string, unknown>;
  const o: Record<string, unknown> = {};
  Object.keys(v).forEach(k => {
    if (!(k in spec)) throw new Error(t('imp_field', path ? path + '.' + k : k));
    /* c: the cleaned field value. */
    const c = checkVal(path ? path + '.' + k : k, spec[k], fields[k]);
    if (c !== undefined) o[k] = c;
  });
  return o;
}
