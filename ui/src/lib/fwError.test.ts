// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Contract: the firmware reports Wi-Fi and Home Assistant failures as the fixed English texts of pd_net.c and pd_ha.c;
 * fwError maps each reported text to the message key of that failure (fw_wifi_*, fw_ha_*), substitutes the numeric join code
 * into fw_join_code, strips one end period, and returns a text it does not know unchanged apart from that period.
 * Defect: a map entry that points at the wrong key or misses a reported text, so a failure shows another failure's words or
 * stays in English; a helper that returns an empty or unrelated string; a lost join code number.
 * Why no stronger test: the producer of the texts is firmware; a host test cannot run pd_net.c or pd_ha.c, so the reported
 * texts are fixture inputs here, and this test is the only coverage of the two helpers. Each case names its message key as a
 * literal; the expected text is that key's entry in the zh dictionary, so a copy edit in zh.ts does not fail the test. */
import { afterAll, afterEach, expect, test } from 'bun:test';

/* matchMedia: the browser API that the store of i18n reads at load; it is not part of bun test. */
const realMatchMedia = globalThis.matchMedia;
globalThis.matchMedia ??= () => ({ matches: false, addEventListener() {} });
/* A static import would load the store of i18n, which reads matchMedia at load, before the stub above exists. */
const { lang } = await import('../i18n');
const { haErrText, wifiErrText } = await import('./fwError');
/* The Chinese dictionary: the data source of each expected text. */
const { zh } = await import('../i18n/zh');

/* The language of the module before any test, restored after each test. */
const initialLang = lang.value;

afterEach(() => {
  lang.value = initialLang;
});
afterAll(() => {
  if (realMatchMedia === undefined) delete globalThis.matchMedia;
  else globalThis.matchMedia = realMatchMedia;
});

/* The Wi-Fi texts that the firmware reports, each with the message key of its failure. */
const WIFI_TEXTS: [string, string][] = [
  ['Network not found', 'fw_wifi_no_net'],
  ['Wrong password', 'fw_wifi_pass'],
  ['The router did not answer the sign-in', 'fw_wifi_auth'],
  ['The router refused the connection', 'fw_wifi_refused'],
  ['Lost the router signal', 'fw_wifi_signal'],
  ['No address from the router', 'fw_wifi_noaddr'],
];

/* The Home Assistant broker texts that the firmware reports, each with the message key of its failure. */
const HA_TEXTS: [string, string][] = [
  ['Broker connection failed', 'fw_ha_conn'],
  ['Broker refused login', 'fw_ha_login'],
  ['Broker refused the client id', 'fw_ha_client'],
  ['Broker is unavailable', 'fw_ha_unavail'],
  ['Broker refused the connection', 'fw_ha_refused'],
  ['Broker host not found', 'fw_ha_nohost'],
  ['Broker did not answer', 'fw_ha_noanswer'],
  ['Broker is unreachable', 'fw_ha_unreach'],
  ['Broker closed the connection', 'fw_ha_closed'],
  ['Broker rejected a subscription', 'fw_ha_sub'],
  ['No broker host set', 'fw_ha_noset'],
  ['Device id not ready', 'fw_ha_id'],
  ['Wi-Fi not connected', 'fw_ha_offline'],
  ['Broker client could not start', 'fw_ha_start'],
];

/* Returns the zh entry of a key and fails the test when the entry is missing, so a missing entry cannot pass as a match. */
function zhText(key: string): string {
  const text = zh[key];
  expect(typeof text).toBe('string');
  return text;
}

/* Contract: each reported Wi-Fi text maps to the zh entry of its own message key, also when the firmware appends a period.
 * Defect: a wrong or missing WIFI_KEYS entry, which shows another failure's words or leaves the text in English.
 * Why no stronger test: only these reported texts reach wifiErrText; the firmware that emits them is not host-runnable. */
test('every Wi-Fi firmware error maps to its Chinese text', () => {
  lang.value = 'zh';
  for (const [reported, key] of WIFI_TEXTS) {
    expect(wifiErrText(reported)).toBe(zhText(key));
    expect(wifiErrText(reported + '.')).toBe(zhText(key));
  }
});

/* Contract: each reported broker text maps to the zh entry of its own message key, also with an end period.
 * Defect: a wrong or missing HA_KEYS entry, which shows another failure's words or leaves the text in English.
 * Why no stronger test: only these reported texts reach haErrText; the broker client that emits them is not host-runnable. */
test('every broker firmware error maps to its Chinese text', () => {
  lang.value = 'zh';
  for (const [reported, key] of HA_TEXTS) {
    expect(haErrText(reported)).toBe(zhText(key));
    expect(haErrText(reported + '.')).toBe(zhText(key));
  }
});

/* Contract: a join failure that the firmware reports by number keeps the number in the localized template.
 * Defect: a missing join-code branch that leaves the English text, or a template that drops the number.
 * Why no stronger test: the join code is chosen by the Wi-Fi driver at run time; no host test reaches it. */
test('an unknown join code keeps its number', () => {
  lang.value = 'zh';
  /* The template parts around its single {0} placeholder. */
  const [before, after] = zhText('fw_join_code').split('{0}');
  expect(after).toBeDefined();
  expect(wifiErrText('Could not join (code 205)')).toBe(before + '205' + after);
});

/* Contract: in English a known text loses one end period and keeps its words; a text the map does not know keeps its words
 * and loses one end period.
 * Defect: a helper that appends a period to a known text, strips every end period instead of one, or rewrites an unknown text.
 * Why no stronger test: the helpers have no other test; the firmware texts are the only inputs they see. */
test('the helpers strip one end period and keep an unknown text', () => {
  lang.value = 'en';
  expect(haErrText('Broker is unavailable.')).toBe('Broker is unavailable');
  /* Two end periods on a text the map does not know: one is stripped and the other stays. */
  expect(wifiErrText('A router text this map does not know..')).toBe('A router text this map does not know.');
});
