// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Test of the heater copy gate of the en and zh dictionaries (UI contract 13.2 and 11).
 * Contract: every key the heater screens, parts, and helpers pass to t(), and every heater-prefixed key of the shipped
 * dictionaries, exists in the dictionary that the heater build produces and resolves through the shipped t(); every
 * heater-prefixed key also has a Chinese text. The heater build drops the light-only block, so a key that lands there renders
 * as its raw key name on the heater page.
 * Defect: a heater key placed in, or moved into, the light-only block, or a heater key with no Chinese entry.
 * Why no stronger test: the UI has no component runner, and tsc checks the Key type, which still contains the gated keys. This
 * test compiles the dictionaries and the lookup with the same Vite define that builds the heater page, and calls the shipped
 * t() on the compiled dictionary, instead of scanning source text. */
import { afterAll, expect, test } from 'bun:test';
import { fileURLToPath } from 'node:url';
import { en } from '../i18n/en';

/* matchMedia: the browser API that the store of the bundled i18n reads at load; it is not part of bun test. */
const realMatchMedia = globalThis.matchMedia;
globalThis.matchMedia ??= () => ({ matches: false, addEventListener() {} });

/* viteConfig: the shipped Vite setup, loaded by URL so tsc does not add the config outside src to its program. */
const viteConfig = (await import(new URL('../../vite.config.ts', import.meta.url).href)).default;

/* Returns the __PD_FAMILY__ define that the shipped Vite setup passes to the heater build. */
function heaterDefine(): string {
  /* c: the resolved config of the heater build; v: its family define. */
  const c = viteConfig({ command: 'build', mode: 'heater' });
  const v = c.define && c.define.__PD_FAMILY__;
  if (typeof v !== 'string') throw new Error('vite.config.ts passes no __PD_FAMILY__ define for --mode heater.');
  return v;
}

/* Returns the module of one source file compiled as the heater build does. */
async function heaterBuild(file: string) {
  /* r: the build result. The built text becomes a data URL module, so its specifier is runtime-selected and not a static import. */
  const r = await Bun.build({
    entrypoints: [fileURLToPath(new URL(file, import.meta.url))],
    define: { __PD_FAMILY__: heaterDefine() },
    format: 'esm',
    target: 'bun',
  });
  if (!r.success) throw new Error(`heater build of ${file} failed: ${r.logs.join('; ')}`);
  const text = await r.outputs[0].text();
  return await import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
}

/* i18n: the shipped lookup with the heater dictionary; heaterEn, heaterZh: the dictionaries of the heater build. */
const i18n = await heaterBuild('../i18n/index.ts');
const heaterEn = (await heaterBuild('../i18n/en.ts')).en;
const heaterZh = (await heaterBuild('../i18n/zh.ts')).zh;

afterAll(() => {
  if (realMatchMedia === undefined) delete globalThis.matchMedia;
  else globalThis.matchMedia = realMatchMedia;
});

/* A key of the heater copy, by the family prefix of the heater key names. */
const HEATER_KEY = /^(?:ht|hm|hx|hi|hd|hg|hf|hp|hs|hsu|he)_/;

/* The keys the heater files pass to t() whose names do not declare the heater family, so the prefix rule cannot find them.
 * This list is the call-site fixture of the heater screens, parts, and setup wizard; a new non-prefixed key belongs here. */
const SHARED_KEYS = [
  'auto_addr',
  'auto_addr_h',
  'bed',
  'change',
  'cmd_pending',
  'code',
  'code_help',
  'code_keep_h',
  'code_len',
  'code_need',
  'code_ph',
  'code_refused',
  'connect',
  'dismiss',
  'err_int',
  'err_num',
  'fw_ha_client',
  'fw_ha_closed',
  'fw_ha_conn',
  'fw_ha_id',
  'fw_ha_login',
  'fw_ha_noanswer',
  'fw_ha_nohost',
  'fw_ha_noset',
  'fw_ha_offline',
  'fw_ha_refused',
  'fw_ha_start',
  'fw_ha_sub',
  'fw_ha_unavail',
  'fw_ha_unreach',
  'ha_cant',
  'ha_line_bad',
  'ip_auto_b',
  'ip_auto_ph',
  'ip_bad',
  'ip_need',
  'last_known',
  'last_status',
  'min',
  'n_code_p',
  'n_code_t',
  'n_conn',
  'n_off_p',
  'n_off_t',
  'nav_heater',
  'nav_printer',
  'next',
  'now',
  'nozzle',
  'off',
  'on',
  'ph_attention',
  'pr_connecting',
  'pr_ip',
  'pr_manual',
  'pr_name',
  'pr_none_found',
  'pr_none_found_h',
  'pr_ok',
  'pr_scanning',
  'pr_scanning_h',
  'pr_serial',
  'pr_serial_ph',
  'pr_wait',
  'printer',
  'ps_ap_p',
  'ps_wifi_lead',
  'pw_keep',
  'retry',
  'saved',
  'saving',
  'scan_again',
  'skip',
  'sn_bad',
  'su1_title',
  'su2_title',
  'su3_title',
  'su4_open',
  'su4_title',
  'sum_bambu',
  'sum_bambu_via',
  'sum_code_bad',
  'target',
  'unavail',
  'unknown',
  'up_hm',
  'wifi',
  'wifi_none',
];

/* Contract: every heater-prefixed key of the shipped dictionary is kept by the heater build and has a Chinese text.
 * Defect: a heater key moved into the light-only block, which the heater build drops, or a heater key with no Chinese entry.
 * Why no stronger test: no component test runner exists, and the raw-key fallback of t() is only reachable in a built page. */
test('every heater-prefixed key survives the heater build', () => {
  /* keys: the heater keys of the shipped English dictionary. The count floor keeps an empty selection from passing. */
  const keys = Object.keys(en).filter(k => HEATER_KEY.test(k));
  expect(keys.length).toBeGreaterThan(100);
  expect(keys.filter(k => typeof heaterEn[k] !== 'string')).toEqual([]);
  expect(keys.filter(k => typeof heaterZh[k] !== 'string')).toEqual([]);
  i18n.lang.value = 'en';
  expect(keys.filter(k => i18n.t(k) === k)).toEqual([]);
});

/* Contract: every non-prefixed key the heater files use is kept by the heater build and resolves through t() in both languages.
 * A shared key may be the same text in both languages, as "Wi-Fi" and "Home Assistant" are, so Chinese membership is not
 * required here; the heater family keys above do require a Chinese text.
 * Defect: one of those keys moved into the light-only block, which makes t() return the raw key.
 * Why no stronger test: the call sites need a renderer; this fixture is their written key contract. */
test('the non-prefixed heater keys survive the heater build', () => {
  expect(SHARED_KEYS.filter(k => typeof heaterEn[k] !== 'string')).toEqual([]);
  i18n.lang.value = 'en';
  expect(SHARED_KEYS.filter(k => i18n.t(k) === k)).toEqual([]);
  i18n.lang.value = 'zh';
  expect(SHARED_KEYS.filter(k => i18n.t(k) === k)).toEqual([]);
});

/* Contract: the compiled heater dictionary is the gated one of the shipped Vite setup, so the checks above cannot pass
 * vacuously, and a shared key keeps the source text in the heater build.
 * Defect: a build define that does not reach the dictionary, which would make the gate checks meaningless; or a shared key
 * placed inside the light-only block, which drops it from the heater page.
 * Why no stronger test: only the compiled page shows which block the build keeps. */
test('the heater build drops the light-only block', () => {
  expect(heaterEn.cap_test).toBeUndefined();
  /* The shared key keeps the source text, so the check names the dictionary data, not the product wording. */
  expect(typeof en.save).toBe('string');
  expect(heaterEn.save).toBe(en.save);
});
