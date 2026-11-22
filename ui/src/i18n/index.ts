// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* String lookup for the current UI language, and the language switch. */
import { signal } from '@preact/signals';
import { en } from './en';
import { zh } from './zh';
import { deviceCfg, family, features, prefs } from '../store';
import { saveCfg } from '../api/http';
import { toast } from '../parts/Toast';

/* Every string key. The type check on t() replaces the run-time key check of the old build script. */
export type Key = keyof typeof en;

/* Returns true when the key has an English text, so a caller can leave out a hint that no product needs. */
export function hasText(k: Key): boolean {
  return k in en;
}

/* Current UI language code. Components that call t() re-render when it changes. */
export const lang = signal<'en' | 'zh'>('en');

/* Returns the string for a key in the current language, with {0}, {1} replaced by the arguments.
 * On a power product the key's `_power` variant replaces it when that variant exists, so shared screens name the device, not a
 * light. On a heater product the key's `_heater` variant replaces it, else its `_power` variant: every `_power` text that names
 * power hardware (the relay, the outputs, the meter) has a `_heater` variant, so the fallback reads only texts that name "the
 * device". Otherwise, on a product without audio the key's `_noaudio` variant replaces it when that variant exists, and on a ring
 * product the key's `_ring` variant does. Product copy thus needs no call-site choice.
 * A key whose `_ring` variant already names no music has no `_noaudio` variant, because the only light product without audio is
 * a ring. The power product has no audio either, but the `_noaudio` keys belong to light screens that never mount on it. */
export function t(k: Key, ...a: (string | number)[]): string {
  /* f: the product capabilities; fam: the resolved family; hk, pk, nk, rk: the heater, power, no-audio, and ring variants of the key. */
  const f = features.value, fam = family.value, hk = `${k}_heater`, pk = `${k}_power`, nk = `${k}_noaudio`, rk = `${k}_ring`;
  /* key: the key to look up: the heater variant on a heater product, the power variant on a power or heater product, then the
   * no-audio variant, then the ring variant, then the key itself. */
  const key: Key = fam === 'heater' && hk in en ? (hk as Key)
    : (fam === 'power' || fam === 'heater') && pk in en ? (pk as Key)
    : !f.audio && nk in en ? (nk as Key) : f.ring && rk in en ? (rk as Key) : k;
  /* s: the template, English when the current language has no entry. */
  const s = (lang.value === 'zh' ? zh[key] : undefined) ?? en[key] ?? key;
  return a.length ? s.replace(/\{(\d)\}/g, (_, i: string) => String(a[+i] ?? '')) : s;
}

/* Switches the UI language and stores it in the browser. With save set, also stores it on the device. */
export function setLang(l: string, save?: boolean): void {
  lang.value = l === 'zh' ? 'zh' : 'en';
  prefs.set('lang', lang.value);
  if (save && deviceCfg.value && deviceCfg.value.device.lang !== lang.value) {
    saveCfg({ device: { lang: lang.value } }).catch(e => toast((e as Error).message));
  }
}
