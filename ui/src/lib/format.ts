// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Small formatters for distances, times, signal strength, and printer model names. */
import { t } from '../i18n';
import type { Fx, Signal } from '../api/types';

/* Matches a dotted IPv4 address. */
export const IPV4 = /^((25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)\.){3}(25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)$/;

/* Formats minutes as "1 h 23 min" or "23 min". */
export const fmtLeft = (m: number): string => (m >= 60 ? t('h_min', Math.floor(m / 60), m % 60) : t('min', m));

/* Formats an age in seconds in plain words. */
export function fmtAgo(s: number | null | undefined): string {
  if (s === null || s === undefined) return t('age_none');
  if (s < 60) return t('age_s', s);
  if (s < 3600) return t('age_m', Math.round(s / 60));
  return t('age_h', Math.round(s / 3600));
}

/* Returns "last update 5 s ago", or "no update yet" when nothing arrived. start: capitalized for the start of a sentence. */
export function lastUpdate(s: number | null | undefined, start = false): string {
  /* text: the phrase in sentence-middle case. */
  const text = s === null || s === undefined ? t('age_none') : t('last_status', fmtAgo(s));
  return start ? text.charAt(0).toUpperCase() + text.slice(1) : text;
}

/* Formats seconds since start as h:mm:ss for the log. */
export const fmtClock = (s: number): string =>
  `${Math.floor(s / 3600)}:${String(Math.floor(s / 60) % 60).padStart(2, '0')}:${String(s % 60).padStart(2, '0')}`;

/* Formats an up time in days, hours, and minutes. */
export function fmtUp(s: number): string {
  /* d, h, m: whole days, hours, and minutes. */
  const d = Math.floor(s / 86400), h = Math.floor(s / 3600) % 24, m = Math.floor(s / 60) % 60;
  return d ? t('up_dh', d, h) : h ? t('up_hm', h, m) : t('min', m);
}

/* Returns 1 to 4 signal bars for an RSSI in dBm. */
export const bars = (r: number): Signal => (r > -55 ? 4 : r > -65 ? 3 : r > -75 ? 2 : 1);

/* Returns the display name of an effect. */
export const fxName = (k: Fx): string => t(`fx_${k}`);

/* Bambu Lab model codes that the printer reports, mapped to the names that people know. */
const MODELS: Record<string, string> = {
  'BL-P001': 'X1 Carbon',
  '3DPrinter-X1-Carbon': 'X1 Carbon',
  'BL-P002': 'X1',
  C11: 'P1P',
  C12: 'P1S',
  C13: 'X1E',
  N1: 'A1 mini',
  N2S: 'A1',
};

/* Returns the known name of a Bambu Lab model code, or the code itself when it is unknown. An empty code stays empty. */
export const modelName = (code: string): string => (Object.prototype.hasOwnProperty.call(MODELS, code) ? MODELS[code] : code);
