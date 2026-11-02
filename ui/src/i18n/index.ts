/* String lookup for the current UI language, and the language switch. */
import { signal } from '@preact/signals';
import { en } from './en';
import { zh } from './zh';
import { cfg, prefs } from '../store';
import { saveCfg } from '../api/http';
import { toast } from '../parts/Toast';

/* Every string key. The type check on t() replaces the run-time key check of the old build script. */
export type Key = keyof typeof en;

/* Current UI language code. Components that call t() re-render when it changes. */
export const lang = signal<'en' | 'zh'>('en');

/* Returns the string for a key in the current language, with {0}, {1} replaced by the arguments. */
export function t(k: Key, ...a: (string | number)[]): string {
  /* s: the template, English when the current language has no entry. */
  const s = (lang.value === 'zh' ? zh[k] : undefined) ?? en[k] ?? k;
  return a.length ? s.replace(/\{(\d)\}/g, (_, i: string) => String(a[+i] ?? '')) : s;
}

/* Switches the UI language and stores it in the browser. With save set, also stores it on the device. */
export function setLang(l: string, save?: boolean): void {
  lang.value = l === 'zh' ? 'zh' : 'en';
  prefs.set('lang', lang.value);
  if (save && cfg.value && cfg.value.device.lang !== lang.value) {
    saveCfg({ device: { lang: lang.value } }).catch(e => toast((e as Error).message));
  }
}
