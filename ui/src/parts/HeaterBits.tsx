// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Shared heater-page parts: names of modes, classes, sensors, and faults, the Printer data row, the temperature format, and the
 * header Turn off. The Heater, Printer, Settings, and Setup heater screens and the app shell import them; no light or power screen
 * does. */
import type { JSX } from 'preact';
import { useState } from 'preact/hooks';
import { t, type Key } from '../i18n';
import { cmd, loadState } from '../api/http';
import type { FaultHistory, HeaterSnap, HeaterState } from '../api/types';
import { power } from '../icons';
import { connText } from '../lib/conn';
import { clsName } from '../lib/heater';
import { fmtDur } from '../lib/power';
import { heaterCfg, heaterState, otaRun, reach } from '../store';
import { Icon } from './Icon';
import { toast } from './Toast';

/* Formats a nullable °C reading with one decimal, or the unavailable word. */
export const fmtC = (v: number | null | undefined): string => (v === null || v === undefined ? t('unavail') : `${v.toFixed(1)} °C`);
/* Returns the shown name of a mode. */
export const modeName = (m: string): string => t(m === 'on' ? 'hm_on' : m === 'dry' ? 'hm_dry' : m === 'off' ? 'off' : 'hm_auto');
/* Returns the shown name of a material class: the code in upper case, or the translated Other. */
export const clsLabel = (c: string): string => clsName(c) ?? t('hm_other');

/* The text of one fault code: title, body keys, the What to check keys, and whether a restart comes first (UI contract 7.2). */
const FAULTS: Record<string, [Key, Key, Key[]]> = {
  sensor_open: ['hx_open_t', 'hx_open_p', ['hx_c_wiring']],
  sensor_short: ['hx_short_t', 'hx_short_p', ['hx_c_wiring']],
  sensor_adc: ['hx_adc_t', 'hx_adc_p', []],
  stale: ['hx_stale_t', 'hx_stale_p', []],
  lease: ['hx_lease_t', 'hx_lease_p', []],
  driver: ['hx_driver_t', 'hx_driver_p', []],
  owner: ['hx_owner_t', 'hx_lease_p', []],
};
/* The fault codes that stay latched until a restart: Turn off does not clear them (owner_off in breath_control_logic.c). */
const BOOT_FAULTS = ['driver', 'owner'];
/* Returns the recovery sentence of a fault code: a restart for a fault that lasts for the boot, else Turn off. */
export const faultFix = (code: string): string => t(BOOT_FAULTS.includes(code) ? 'hx_fix_restart' : 'hx_fix_off');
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
  /* body: the fault body names the sensor and its reading. */
  const body = t(f[1], sensor, deg);
  return { body, checks: f[2].map(k => t(k)) };
}

/* Returns the fault line with the uptime of the fault from the fault history, or the fault number alone while the history has no
 * entry for it. The state document has no fault time, so the current uptime would count up. */
export function faultSeen(F: { seq: number | null }, hist: FaultHistory | null): string {
  /* e: the history entry of the fault. */
  const e = hist?.faults.find(f => f.seq === F.seq);
  return e ? t('hx_seen', F.seq ?? 0, fmtDur(e.up_s)) : t('hx_seen_n', F.seq ?? 0);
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

/* The header Turn off of a heater product, on every screen. One press sends heater_enable with on false, the Off path: switching a
 * heater off is always the safe direction, so it asks nothing. It is disabled while the unit is off with no latched fault (the Off
 * path also clears a fault, so a fault keeps it enabled), while the device does not answer, during an update, and while the command
 * runs. A 202 answer and a failure show in a toast; the result shows from the next state. */
export function HeaterStop(): JSX.Element | null {
  /* busy: true while the command runs. */
  const [busy, setBusy] = useState(false);
  /* h: the heater snapshot, absent before the first state document. */
  const h = heaterState.value?.heater;
  if (!h) return null;
  /* no: true while a press does nothing. */
  const no = (h.mode === 'off' && !h.fault.code) || !reach.value || otaRun.value || h.op === 'update' || busy;
  /* Sends the Off path and reads the state again after the answer or a failure. */
  const press = async (): Promise<void> => {
    if (no) return;
    setBusy(true);
    try {
      /* r: the command answer; pending means accepted, with the result in the next state. */
      const r = await cmd('heater_enable', { on: false });
      if (r.pending) toast(t('cmd_pending'));
    } catch (e) {
      toast((e as Error).message);
    }
    await loadState().catch(() => undefined);
    setBusy(false);
  };
  return (
    <button type="button" class="estop" aria-disabled={no ? 'true' : undefined} onClick={() => void press()}>
      <Icon i={power} /><span>{t('hx_turn_off')}</span>
    </button>
  );
}
