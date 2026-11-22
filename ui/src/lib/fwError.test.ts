// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
import { expect, test } from 'bun:test';
import { readFileSync } from 'node:fs';
/* A static import would load the store of i18n, which reads matchMedia at load, before this stub exists. */
globalThis.matchMedia ??= () => ({ matches: false, addEventListener() {} });
const { lang } = await import('../i18n');
const { haErrText, wifiErrText } = await import('./fwError');

/* The firmware texts that reach wifi.error: every join reason, the network-not-found text, and the timeout text. */
const WIFI_TEXTS = [
  ...new Set([...readFileSync(new URL('../../../components/pd_common/pd_net.c', import.meta.url), 'utf8')
    .matchAll(/snprintf\((?:out, len|s_sta_error, sizeof\(s_sta_error\)),\s*"([^"]+)"/g)].map(m => m[1])
    .filter(s => s !== '%s')),
];

/* The firmware texts that reach ha.error: the broker messages, which the error handler assigns to its message, and the start-up reasons. */
const HA_TEXTS = [
  ...new Set([...readFileSync(new URL('../../../components/pd_common/pd_ha.c', import.meta.url), 'utf8')
    .matchAll(/(?:message = |ha_set_error\()"([^"]+)"/g)].map(m => m[1])),
];

test('the firmware sources still hold the join and broker error texts', () => {
  expect(WIFI_TEXTS.length).toBeGreaterThanOrEqual(6);
  expect(HA_TEXTS.length).toBeGreaterThanOrEqual(11);
});

test('every Wi-Fi firmware error maps to Chinese text', () => {
  lang.value = 'zh';
  for (const s of WIFI_TEXTS) {
    /* input: the firmware text with a sample join code in place of the printf placeholder. */
    const input = s.replace(/%u/, '205');
    expect(wifiErrText(input)).not.toBe(input);
  }
});

test('every broker firmware error maps to Chinese text', () => {
  lang.value = 'zh';
  for (const s of HA_TEXTS) expect(haErrText(s)).not.toBe(s);
});

test('the helpers strip one end period and keep an unknown text', () => {
  lang.value = 'en';
  /* The output shape is the contract: one end period is removed, and every other character of the text stays. */
  const broker = 'Broker is unavailable.';
  expect(haErrText(broker)).toBe(broker.slice(0, -1));
  const unknown = 'A router text this map does not know.';
  expect(wifiErrText(unknown)).toBe(unknown.slice(0, -1));
});

test('an unknown join code keeps its number', () => {
  lang.value = 'zh';
  /* out: the localized text of a join failure that the firmware reports by number. */
  const out = wifiErrText('Could not join (code 205)');
  expect(out).toContain('205');
  expect(out).not.toBe('Could not join (code 205)');
});
