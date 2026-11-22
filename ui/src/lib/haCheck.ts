// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Checks the Home Assistant broker fields without access to the page. */
import { t } from '../i18n';

/* The Home Assistant settings group that a save sends. */
interface HaPatch {
  enabled: boolean;
  host: string;
  port: number;
  user: string;
  password?: string;
}

/* The settings patch to save, or the field that is wrong and its message. */
type HaCheck = { ha: HaPatch } | { field: 'host' | 'port'; error: string };

/* Checks the broker fields. Returns the ha settings object, or the field after an error. */
export function checkHa(
  f: { host: string; port: string; user: string; pass: string },
  enabled: boolean,
): HaCheck {
  /* h: the trimmed host; p: the port number. */
  const h = f.host.trim();
  const p = +f.port;
  if (enabled && !h) return { field: 'host', error: t('ha_host_need') };
  if (!(p >= 1 && p <= 65535 && Number.isInteger(p))) return { field: 'port', error: t('port_bad') };
  /* o: the ha settings. */
  const o: HaPatch = { enabled, host: h, port: p, user: f.user.trim() };
  if (f.pass) o.password = f.pass;
  return { ha: o };
}
