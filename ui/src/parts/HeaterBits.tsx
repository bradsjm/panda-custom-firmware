// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Shared heater-page parts: names of modes, classes, sensors, and faults, the Printer data row, and the temperature format. The
 * Heater, Printer, Settings, and Setup heater screens import them; no light or power screen does. */
import type { JSX } from 'preact';
import { t, type Key } from '../i18n';
import type { HeaterSnap, HeaterState } from '../api/types';
import { connText } from '../lib/conn';
import { clsName } from '../lib/heater';
import { heaterCfg } from '../store';
import { Icon } from './Icon';

/* Formats a nullable °C reading with one decimal, or the unavailable word. */
export const fmtC = (v: number | null | undefined): string => (v === null || v === undefined ? t('unavail') : `${v.toFixed(1)} °C`);
/* Returns the shown name of a mode. */
export const modeName = (m: string): string => t(m === 'on' ? 'hm_on' : m === 'dry' ? 'hm_dry' : m === 'off' ? 'off' : 'hm_auto');
/* Returns the shown name of a material class: the code in upper case, or the translated Other. */
export const clsLabel = (c: string): string => clsName(c) ?? t('hm_other');

/* The text of one fault code: title, body keys, the What to check keys, and whether a restart comes first (UI contract 7.2). */
const FAULTS: Record<string, [Key, Key, Key[]]> = {
  cutoff: ['hx_cutoff_t', 'hx_cutoff_p', ['hx_c_air', 'hx_c_filter']],
  overtemp: ['hx_overtemp_t', 'hx_overtemp_p', ['hx_c_cover', 'hx_c_ext_heat']],
  sensor_open: ['hx_open_t', 'hx_open_p', ['hx_c_wiring']],
  sensor_short: ['hx_short_t', 'hx_short_p', ['hx_c_wiring']],
  sensor_adc: ['hx_adc_t', 'hx_adc_p', []],
  stale: ['hx_stale_t', 'hx_stale_p', []],
  lease: ['hx_lease_t', 'hx_lease_p', []],
  driver: ['hx_driver_t', 'hx_driver_p', []],
  failed_heater: ['hx_failed_t', 'hx_failed_p', ['hx_c_mains', 'hx_c_element']],
  not_warming: ['hx_notwarm_t', 'hx_notwarm_p', ['hx_c_cover', 'hx_c_filter', 'hx_c_air', 'hx_c_capacity']],
  welded: ['hx_welded_t', 'hx_welded_p', ['hx_c_welded']],
  latch_unreadable: ['hx_latch_t', 'hx_latch_p', []],
  owner: ['hx_owner_t', 'hi_restart_p', []],
};
/* The fault codes whose recovery starts with a restart. */
export const RESTART_FAULTS = ['sensor_adc', 'stale', 'lease', 'driver', 'owner'];
/* Returns the title of a fault code; an unknown code shows the code itself. */
export const faultTitle = (code: string): string => (FAULTS[code] ? t(FAULTS[code][0]) : code);

/* Returns the body and the checks of the latched fault of a heater state, with the sensor and temperature placeholders filled. */
export function faultBody(h: HeaterSnap): { body: string; checks: string[] } {
  /* f: the fault text keys; el: true when the element is the named sensor: the one with a sensor fault, else the hotter one. */
  const f = FAULTS[h.fault.code ?? ''];
  if (!f) return { body: '', checks: [] };
  const el = h.element.fault ? true : h.chamber.fault ? false : (h.element.c ?? 0) > (h.chamber.c ?? 0);
  /* sensor, deg: the named sensor and its reading. */
  const sensor = t(el ? 'hx_s_element' : 'hx_s_chamber');
  const deg = ((el ? h.element.c : h.chamber.c) ?? 0).toFixed(0);
  /* body: the overtemp body names the chamber reading; the others name the sensor first. */
  const body = h.fault.code === 'overtemp' ? t(f[1], (h.chamber.c ?? 0).toFixed(0)) : t(f[1], sensor, deg);
  return { body, checks: f[2].map(k => t(k)) };
}

/* The Printer data row: how this device gets printer data (UI contract 8.3), with the source revision of a followed device and a
 * Change link to the Printer page. */
export function PrinterDataRow({ S, cls }: { S: HeaterState; cls?: string }): JSX.Element {
  /* P: the printer state; C: the heater settings; bound: a printer is bound; c: the connection text. */
  const P = S.printer, C = heaterCfg.value;
  const bound = !!C && C.source === 'bambu' && !!(C.printer.serial || C.printer.ip);
  const c = connText(P, bound, C?.printer.ip ?? '', 'status');
  /* rev: the revision phrase of a followed device. */
  const rev = P.relay === 'follow' && P.relay_ip && P.relay_rev !== null ? t(P.relay_rev >= 4 ? 'hp_rev_ok' : 'hp_rev_old') : '';
  return (
    <div class={`row ${cls ?? ''}`}>
      <Icon i={c.icon} spin={c.spin} />
      <div class="grow">
        <small>{t('hp_data_l')}</small>
        <b class={c.mono ? 'mono' : undefined}>{c.pre}{c.ip ? <a href={`http://${c.ip}/`} target="_blank" rel="noopener">{c.ip}</a> : null}{c.post}</b>
        <small>{[c.detail, rev].filter(Boolean).join(' · ')}</small>
      </div>
      <a class="btn sm" href="#printer">{t('change')}</a>
    </div>
  );
}
