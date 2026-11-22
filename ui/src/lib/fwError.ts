// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Localized text for the firmware network and Home Assistant error strings, which the firmware sends in English only. */
import { t, type Key } from '../i18n';

/* The message key of each Wi-Fi join error, by the firmware text without its end period. */
const WIFI_KEYS: Record<string, Key> = {
  'Network not found': 'fw_wifi_no_net',
  'Wrong password': 'fw_wifi_pass',
  'The router did not answer the sign-in': 'fw_wifi_auth',
  'The router refused the connection': 'fw_wifi_refused',
  'Lost the router signal': 'fw_wifi_signal',
  'No address from the router': 'fw_wifi_noaddr',
};

/* The message key of each Home Assistant broker error, by the firmware text without its end period. */
const HA_KEYS: Record<string, Key> = {
  'Broker connection failed': 'fw_ha_conn',
  'Broker refused login': 'fw_ha_login',
  'Broker refused the client id': 'fw_ha_client',
  'Broker is unavailable': 'fw_ha_unavail',
  'Broker refused the connection': 'fw_ha_refused',
  'Broker host not found': 'fw_ha_nohost',
  'Broker did not answer': 'fw_ha_noanswer',
  'Broker is unreachable': 'fw_ha_unreach',
  'Broker closed the connection': 'fw_ha_closed',
  'Broker rejected a subscription': 'fw_ha_sub',
  'No broker host set': 'fw_ha_noset',
  'Device id not ready': 'fw_ha_id',
  'Wi-Fi not connected': 'fw_ha_offline',
  'Broker client could not start': 'fw_ha_start',
};

/* Returns the localized text for a firmware Wi-Fi error, without an end period. An unmapped text returns without its period. */
export function wifiErrText(err: string): string {
  /* s: the firmware text without its end period; code: the reason code of an unknown join failure. */
  const s = err.replace(/\.$/, '');
  const code = /^Could not join \(code (\d+)\)$/.exec(s);
  if (code) return t('fw_join_code', code[1]);
  /* k: the message key of the text, or undefined for a text this map does not know. */
  const k = WIFI_KEYS[s];
  return k ? t(k) : s;
}

/* Returns the localized text for a firmware Home Assistant error, without an end period. An unmapped text returns without its period. */
export function haErrText(err: string): string {
  /* s: the firmware text without its end period; k: the message key of the text, or undefined for a text this map does not know. */
  const s = err.replace(/\.$/, '');
  const k = HA_KEYS[s];
  return k ? t(k) : s;
}
