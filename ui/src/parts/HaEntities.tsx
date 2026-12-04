// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The entity lists of the Home Assistant page: the entities that discovery creates for each product family, with their current
 * values. Owner: the Home Assistant page. Contract: one component per family; the page renders each one only under its
 * __PD_FAMILY__ guard, so each bundle keeps only the table of its family. The tables follow docs/API.md, products/pwr/API.md, and
 * products/breath/API.md. */
import type { JSX } from 'preact';
import { t, type Key } from '../i18n';
import { cfg, features, heaterCfg, heaterState, powerCfg, powerState, st } from '../store';
import { isPrinterSource, type HeaterSettings, type HeaterSnap, type HeaterState, type PowerSnap, type PwrSettings, type Settings, type State, type TouchLimit } from '../api/types';
import { fmtLeft } from '../lib/format';
import { fmtDur, fmtVal } from '../lib/power';

/* Kinds of entities that Home Assistant discovery creates. */
type EntKind = 'light' | 'select' | 'number' | 'switch' | 'sensor' | 'button' | 'binary';
/* Names of the light entities that Home Assistant discovery creates. */
type EntName = 'e_light' | 'e_mode' | 'e_idle_music' | 'e_speed' | 'e_logo' | 'e_logo_speed' | 'e_standby' | 'e_reverse' | 'e_pstate' | 'e_progress' | 'e_remaining' | 'e_stage';
/* One light entity: kind, name, the limits of its presence, and a function that returns the current value. only limits an entity to
 * the standalone bar (source none) or to a bar with a printer source; the DDP receiver has neither. need limits an entity to a
 * product with audio or with a logo light. */
type LightEnt = { kind: EntKind; name: EntName; only?: 'standalone' | 'connected'; need?: 'audio' | 'logo'; value: (s: State, c: Settings) => string | number };

/* The light entities that HA discovery creates (docs/API.md). The Mode value uses the firmware option literals "My color" and
 * "Music", as Home Assistant shows them. */
const ENTS: LightEnt[] = [
  { kind: 'light', name: 'e_light', value: (s, c) => (s.light.power ? `${t('on')} · ${c.light.brightness}%` : t('off')) },
  { kind: 'select', name: 'e_mode', only: 'standalone', need: 'audio', value: (_s, c) => t(c.light.mode === 'music' ? 'mode_music' : 'mode_manual') },
  { kind: 'switch', name: 'e_idle_music', only: 'connected', need: 'audio', value: (_s, c) => t(c.light.idle_music ? 'on' : 'off') },
  { kind: 'number', name: 'e_speed', value: (_s, c) => (c.light.mode === 'music' && c.light.music ? c.light.music.speed : c.light.manual.speed) },
  { kind: 'light', name: 'e_logo', need: 'logo', value: (_s, c) => (c.light.logo?.power ? `${t('on')} · ${c.light.logo.brightness}%` : t('off')) },
  { kind: 'number', name: 'e_logo_speed', need: 'logo', value: (_s, c) => c.light.logo?.speed ?? t('unknown') },
  { kind: 'number', name: 'e_standby', value: (_s, c) => (c.light.standby_min ? t('min', c.light.standby_min) : t('never')) },
  { kind: 'switch', name: 'e_reverse', value: (_s, c) => t(c.light.reverse ? 'on' : 'off') },
  { kind: 'sensor', name: 'e_pstate', value: s => t(`ph_${s.printer.phase}`) },
  { kind: 'sensor', name: 'e_progress', value: s => (s.printer.progress === null ? t('unknown') : `${s.printer.progress}%`) },
  { kind: 'sensor', name: 'e_remaining', value: s => (s.printer.remaining_min === null ? t('unknown') : fmtLeft(s.printer.remaining_min)) },
  { kind: 'sensor', name: 'e_stage', value: s => s.printer.stage_text || t('unknown') },
];

/* The power and heater entities whose value is a raw wire value, such as auto_wait or none. The list shows them as Home Assistant
 * does, in monospace. One set per family, so each bundle keeps only its own names. */
const PRAW = new Set<string>(['pr_alert', 'tc_state']);
const HRAW = new Set<string>(['he_op', 'he_inhibit', 'he_class', 'he_fault']);
/* Returns the on or off word for a switch value. */
const onOff = (v: boolean): string => t(v ? 'on' : 'off');

/* One heater state as the entity values read it: the heater member and the printer member. */
type HeaterView = HeaterSnap & Pick<HeaterState, 'printer'>;
/* The mode word of each heater state. */
const MODE_KEYS = { auto: 'hm_auto', on: 'hm_on', dry: 'hm_dry', off: 'off' } as const;
/* The 36 heater entities that HA discovery creates (system contract 9), in discovery order: kind, name, and the current value from
 * the heater state and settings. Buttons have no value. A null reading is unavailable. */
const HENTS: [EntKind, Key, ((h: HeaterView, c: HeaterSettings) => string)?][] = [
  /* Stock entities. */
  ['sensor', 'he_chamber', h => (h.chamber.c === null ? t('unavail') : `${h.chamber.c} °C`)],
  ['switch', 'he_work_on', h => onOff(h.enabled)],
  ['select', 'he_work_mode', h => t(MODE_KEYS[h.mode])],
  ['select', 'he_dry_mode', (_h, c) => (c.heater.dry.preset === 'custom' ? t('hd_custom') : c.heater.dry.preset.toUpperCase())],
  ['number', 'he_target', (_h, c) => `${c.heater.target_c} °C`],
  ['number', 'he_ftrig', (_h, c) => `${c.heater.filter_trig_c} °C`],
  ['number', 'he_htrig', (_h, c) => `${c.heater.heat_trig_c} °C`],
  ['number', 'he_custom_c', (_h, c) => `${c.heater.dry.custom_c} °C`],
  ['number', 'he_custom_h', (_h, c) => `${c.heater.dry.custom_h} h`],
  ['sensor', 'he_dry_left', h => (h.dry.left_s === null ? t('unavail') : fmtDur(h.dry.left_s))],
  ['switch', 'he_dry_run', h => onOff(h.dry.running)],
  ['sensor', 'he_pr_sn', (_h, c) => c.printer.serial || t('unavail')],
  ['sensor', 'he_pr_bind', (_h, c) => onOff(c.source === 'bambu' && !!c.printer.serial)],
  ['sensor', 'he_pr_ip', (_h, c) => c.printer.ip || t('unavail')],
  ['sensor', 'he_pr_name', (_h, c) => c.printer.name || t('unavail')],
  /* Added entities. */
  ['sensor', 'he_element', h => (h.element.c === null ? t('unavail') : `${h.element.c} °C`)],
  ['sensor', 'he_eff', h => (h.target.eff_c === null ? t('unavail') : `${h.target.eff_c} °C`)],
  ['sensor', 'he_op', h => h.op],
  ['sensor', 'he_inhibit', h => h.inhibit ?? 'none'],
  ['sensor', 'he_material', h => h.material.name || t('unavail')],
  ['sensor', 'he_class', h => h.material.cls],
  ['sensor', 'he_f_used', h => (h.filter.used_h === null ? t('unavail') : `${h.filter.used_h} h`)],
  ['sensor', 'he_f_left', h => (h.filter.left_h === null ? t('unavail') : `${h.filter.left_h} h`)],
  ['sensor', 'he_purge_left', h => (h.purge_left_s === null ? t('unavail') : fmtDur(h.purge_left_s))],
  ['sensor', 'he_fault', h => h.fault.code ?? 'none'],
  ['binary', 'he_heat_on', h => onOff(h.heater_on)],
  ['binary', 'he_air_on', h => onOff(h.blower_on)],
  ['binary', 'he_f_due', h => onOff(h.filter.due)],
  ['binary', 'he_fault_on', h => onOff(h.fault.code !== null)],
  ['binary', 'he_link_bad', h => onOff(h.printer.link !== 'live')],
  ['binary', 'he_sensor_bad', h => onOff(!h.chamber.valid || !h.element.valid)],
  ['binary', 'he_persist_bad', h => onOff(!h.filter.persist_ok)],
  ['number', 'he_f_life', (_h, c) => `${c.heater.filter_life_h} h`],
  ['number', 'he_purge', (_h, c) => `${c.heater.purge_s} s`],
  ['button', 'he_f_reset'],
  ['button', 'he_restart'],
];

/* Returns the value of a Touch limit entity: the limit in °C, or with check set the on or off word of its Touch switch. A limit that
 * the Touch has not sent since the restart is unavailable, as in Home Assistant. */
const limV = (l: TouchLimit | null, check: boolean): string => (!l ? t('unavail') : check ? onOff(l.on) : `${l.c} °C`);
/* The 30 power entities that HA discovery creates (products/pwr/API.md), in discovery order: kind, name, and the current value.
 * Buttons have no value. Null readings are unavailable, as in Home Assistant. */
const PENTS: [EntKind, Key, ((p: PowerSnap, c: PwrSettings) => string)?][] = [
  ['switch', 'pw_relay', p => onOff(p.relay)],
  ['switch', 'pw_usb1', p => (p.usb1_follow ? t('unavail') : onOff(p.usb1))],
  ['switch', 'pw_follow', p => onOff(p.usb1_follow)],
  ['switch', 'pw_auto', p => onOff(p.auto_off)],
  ['sensor', 'm_v', p => fmtVal(p.meter.voltage_v, 1, 'V')],
  ['sensor', 'm_a', p => fmtVal(p.meter.current_a, 3, 'A')],
  ['sensor', 'm_w', p => fmtVal(p.meter.power_w, 1, 'W')],
  ['sensor', 'm_hz', p => fmtVal(p.meter.frequency_hz, 1, 'Hz')],
  ['sensor', 'm_kwh', p => fmtVal(p.meter.energy_kwh, 3, 'kWh')],
  ['number', 'cd_dur_e', (_p, c) => c.countdown_s + ' s'],
  ['sensor', 'cd_left', p => (p.countdown_left_s === null ? t('unavail') : fmtDur(p.countdown_left_s))],
  ['button', 'cd_start'],
  ['button', 'cd_pause'],
  ['button', 'cd_cancel'],
  ['button', 'en_reset'],
  ['number', 'pr_limit', (_p, c) => fmtVal(c.protect.limit_w, 1, 'W')],
  ['number', 'pr_sus', (_p, c) => fmtVal(c.protect.sustained_w, 1, 'W')],
  ['number', 'pr_limit_s', (_p, c) => c.protect.limit_s + ' s'],
  ['number', 'pr_sus_min', (_p, c) => t('min', c.protect.sustained_min)],
  ['binary', 'pr_tripped', p => onOff(p.protect.lockout)],
  ['sensor', 'pr_alert', p => p.protect.alerts[0] ?? 'none'],
  ['button', 'pr_off'],
  ['sensor', 'tc_state', p => p.touch.state],
  /* A lost ESP-NOW link or a channel conflict is a problem only while the Touch is not reachable over HTTP either; an error or a
   * failed persistence always is. */
  ['binary', 'tc_problem', p => onOff(((p.touch.state === 'lost' || p.touch.channel_conflict) && !p.touch.reachable) || !!p.touch.error || !p.touch.persist_ok)],
  ['button', 'tc_bind'],
  ['button', 'tc_unbind'],
  ['sensor', 'ao_bed_e', p => limV(p.touch_limits.bed, false)],
  ['binary', 'ao_bed_on_e', p => limV(p.touch_limits.bed, true)],
  ['sensor', 'ao_noz_e', p => limV(p.touch_limits.nozzle, false)],
  ['binary', 'ao_noz_on_e', p => limV(p.touch_limits.nozzle, true)],
];

/* Returns the number of power entities. A function, not a constant, so a bundle without the power list drops the table: the bundler
 * keeps a module-level property read. */
export const powerEntN = (): number => PENTS.length;
/* Returns the number of heater entities, a function for the same reason. */
export const heaterEntN = (): number => HENTS.length;

/* Returns the light entities that discovery creates for the saved source and the product: the mode select only with none, the idle
 * music switch only with a printer source, both only with audio, and the logo entities only with a logo light. */
export function lightEnts(): LightEnt[] {
  /* lc: the light settings. */
  const lc = cfg.value;
  return lc ? ENTS.filter(e => (!e.only || (e.only === 'standalone' ? lc.source === 'none' : isPrinterSource(lc.source))) && (!e.need || features.value[e.need])) : [];
}

/* One entity row of the power and heater lists. raw: the value is a raw wire value. */
function Row({ kind, name, v, raw }: { kind: EntKind; name: Key; v: string; raw: boolean }): JSX.Element {
  return (
    <li>
      <span class="kind">{t(`k_${kind}`)}</span>
      <b>{t(name)}</b>
      <span class={`v${raw ? ' mono' : ''}`}>{v}</span>
    </li>
  );
}

/* The light entity list with a hint per entity. live: the broker is connected, so the values show. */
export function LightEnts({ live }: { live: boolean }): JSX.Element | null {
  /* ls, lc: the light state and settings. */
  const ls = st.value, lc = cfg.value;
  if (!ls || !lc) return null;
  return (
    <ul class="ents">
      {lightEnts().map(e => (
        <li key={e.name}>
          <span class="kind">{t(`k_${e.kind}`)}</span>
          {/* A ring product names its main light the ring; without audio the effect speed applies to custom color only. */}
          <b>{t(e.name === 'e_light' && features.value.ring ? 'ring' : e.name)}</b>
          <span class="v">{live ? e.value(ls, lc) : ''}</span>
          <span class="hint">{t(e.name === 'e_speed' && !features.value.audio ? 'e_speed_h_manual' : `${e.name}_h`)}</span>
        </li>
      ))}
    </ul>
  );
}

/* The power entity list. live: the broker is connected, so the values show. */
export function PowerEnts({ live }: { live: boolean }): JSX.Element | null {
  /* ps, pc: the power state and settings. */
  const ps = powerState.value, pc = powerCfg.value;
  if (!ps || !pc) return null;
  return <ul class="ents one">{PENTS.map(([kind, name, v]) => <Row key={name} kind={kind} name={name} v={live && v ? v(ps.power, pc.pwr) : ''} raw={PRAW.has(name)} />)}</ul>;
}

/* The heater entity list. live: the broker is connected, so the values show. */
export function HeaterEnts({ live }: { live: boolean }): JSX.Element | null {
  /* hs, hc: the heater state and settings. */
  const hs = heaterState.value, hc = heaterCfg.value;
  if (!hs || !hc) return null;
  return <ul class="ents one">{HENTS.map(([kind, name, v]) => <Row key={name} kind={kind} name={name} v={live && v ? v({ ...hs.heater, printer: hs.printer }, hc) : ''} raw={HRAW.has(name)} />)}</ul>;
}
