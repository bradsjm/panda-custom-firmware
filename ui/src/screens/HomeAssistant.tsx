// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Home Assistant page: the connection note, the broker form, the printer-status automation of a light product, and the entities. */
import type { JSX, TargetedSubmitEvent } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import { t, type Key } from '../i18n';
import { cfg, deviceCfg, deviceState, features, heaterCfg, heaterState, linkDevSection, powerCfg, powerState, screen, st } from '../store';
import { saveCfg } from '../api/http';
import { isPrinterSource, type HeaterSettings, type HeaterSnap, type HeaterState, type PowerSnap, type PwrSettings, type Settings, type State, type TouchLimit } from '../api/types';
import { cable, circleAlert, circleCheck, eyeOff, house, info, loaderCircle, tag } from '../icons';
import { lastUpdate, fmtLeft } from '../lib/format';
import { fmtDur, fmtVal } from '../lib/power';
import { checkHa } from '../lib/haCheck';
import { Automation, Topic } from '../parts/Automation';
import { Icon } from '../parts/Icon';
import { Checks, Note } from '../parts/Note';
import { PasswordInput } from '../parts/PasswordInput';
import { SaveLine } from '../parts/SaveLine';
import { Section } from '../parts/Section';

/* Kinds of entities that Home Assistant discovery creates. */
type EntKind = 'light' | 'select' | 'number' | 'switch' | 'sensor' | 'button' | 'binary';
/* Names of the entities that Home Assistant discovery creates. */
type EntName = 'e_light' | 'e_mode' | 'e_idle_music' | 'e_speed' | 'e_logo' | 'e_logo_speed' | 'e_standby' | 'e_reverse' | 'e_pstate' | 'e_progress' | 'e_remaining' | 'e_stage';
/* A failed save request on the status line: text and tone. */
type Msg = { text: string; tone: '' | 'ok' | 'bad' };
/* The broker state after a successful save. on: true when the save left Home Assistant on; pre: the broker state key at the save;
 * settled: true once the broker state differs from pre or the settle time has passed, so the line trusts the live state. */
type Track = { on: boolean; pre: string; settled: boolean };

/* Time in ms after a save before the line trusts a broker state that has not changed, for a save that needs no reconnect. */
const SETTLE_MS = 10000;

/* Entities that HA discovery creates (API.md), with a function that returns the current value.
 * only limits an entity to the standalone bar (source none) or to a bar with a printer source. The DDP receiver has neither.
 * need limits an entity to a product with audio or with a logo light.
 * The Mode value uses the firmware option literals "My color" and "Music", as Home Assistant shows them. */
const ENTS: { kind: EntKind; name: EntName; only?: 'standalone' | 'connected'; need?: 'audio' | 'logo'; value: (s: State, c: Settings) => string | number }[] = [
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

/* One heater state as the entity values read it: the heater member and the printer member. */
type HeaterView = HeaterSnap & Pick<HeaterState, 'printer'>;
/* The 36 heater entities that HA discovery creates (system contract 9), in discovery order: kind, name, and the
 * current value from the heater state and settings. Buttons have no value. A null reading is unavailable. */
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

/* The entities whose value is a raw wire value, such as auto_wait or none. The list shows them as Home Assistant does, in monospace. */
const RAW = new Set<string>(['he_op', 'he_inhibit', 'he_class', 'he_fault', 'pr_alert', 'tc_state']);
/* The mode word of each heater state. */
const MODE_KEYS = { auto: 'hm_auto', on: 'hm_on', dry: 'hm_dry', off: 'off' } as const;
/* Returns the on or off word for a switch value. */
const onOff = (v: boolean): string => t(v ? 'on' : 'off');
/* Returns the value of a Touch limit entity: the limit in °C, or with check set the on or off word of its Touch switch.
 * A limit that the Touch has not sent since the restart is unavailable, as in Home Assistant. */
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

/* The Home Assistant page. */
export function HomeAssistant(): JSX.Element | null {
  /* en: the enable switch; disc: the discovery switch; host, port, user, pass: the broker fields. */
  const [en, setEn] = useState(false);
  const [disc, setDisc] = useState(false);
  const [host, setHost] = useState('');
  const [port, setPort] = useState('');
  const [user, setUser] = useState('');
  const [pass, setPass] = useState('');
  /* dirty: true after an edit until the form matches the saved settings again, so a settings reload does not overwrite it;
   * busy: true while the save runs. */
  const [dirty, setDirty] = useState(false);
  const [busy, setBusy] = useState(false);
  /* hostErr: the inline host error; portErr: the inline port error; m: the status line. */
  const [hostErr, setHostErr] = useState('');
  const [portErr, setPortErr] = useState('');
  const [m, setM] = useState<Msg>({ text: '', tone: '' });
  /* entsOpen: the collapsed entity list of a power or heater product is open. */
  const [entsOpen, setEntsOpen] = useState(false);
  /* track: the broker state after the last successful save, or null when the line has nothing to follow. */
  const [track, setTrack] = useState<Track | null>(null);
  /* hostRef, portRef: the fields that get focus after an error. */
  const hostRef = useRef<HTMLInputElement>(null);
  const portRef = useRef<HTMLInputElement>(null);
  /* sc: the saved core settings of either family; changed: true when a field or switch differs from them. The host and user
   * compare trimmed, as the save sends them, and an empty password keeps the saved one, so only a typed password is a change. */
  const sc = deviceCfg.value;
  const changed = !!sc && (en !== sc.ha.enabled || disc !== sc.ha.discovery || host.trim() !== sc.ha.host
    || +port !== sc.ha.port || user.trim() !== sc.ha.user || pass !== '');

  /* Fills the HA form from the settings. The caller skips it while the user edits the form. */
  function fill(): void {
    /* c: the core settings document. */
    const c = deviceCfg.value;
    if (!c) return;
    setEn(c.ha.enabled);
    setHost(c.ha.host);
    setPort(String(c.ha.port));
    setUser(c.ha.user);
    setPass('');
    setDisc(c.ha.discovery);
  }

  useEffect(() => {
    if (deviceCfg.value && !dirty) fill();
  }, [deviceCfg.value]);
  /* Follows the saved settings again when the edits return the form to the saved values. */
  useEffect(() => {
    if (dirty && !changed) setDirty(false);
  }, [changed, dirty]);
  /* haKey: the broker state as one comparable string. The old state can show for a moment after a save, until the broker task
   * restarts, so the line shows Connecting until this key changes. */
  const haKey = deviceState.value ? `${deviceState.value.ha.connected}|${deviceState.value.ha.error}` : '';
  useEffect(() => {
    if (track && !track.settled && haKey !== track.pre) setTrack({ ...track, settled: true });
  }, [haKey, track]);
  /* Trusts the live broker state after the settle time, for a save that changes nothing the broker task reacts to. */
  useEffect(() => {
    if (!track || track.settled) return;
    /* timer: the settle timer. */
    const timer = setTimeout(() => setTrack(p => (p ? { ...p, settled: true } : p)), SETTLE_MS);
    return () => clearTimeout(timer);
  }, [track]);

  /* Marks the form as edited and clears the line of the past save, which no longer describes the form. */
  function edited(): void {
    setDirty(true);
    setTrack(null);
    if (m.text) setM({ text: '', tone: '' });
  }

  /* Marks the form as edited on a change event of a switch only. A text field also fires change when it loses the focus after an
   * edit; that is no new edit, because its input events already counted, and after a save with the Enter key it cleared the line. */
  function editedChange(e: Event): void {
    if ((e.target as HTMLInputElement).type === 'checkbox') edited();
  }

  /* Restores the saved settings into the form, clears its errors, and moves the focus to the first switch, since Discard hides. */
  function discard(): void {
    fill();
    setDirty(false);
    setHostErr('');
    setPortErr('');
    setM({ text: '', tone: '' });
    setTrack(null);
    document.getElementById('haEn')?.focus();
  }

  /* Saves the broker settings. A field error shows under its field, which takes the focus, and the save stops. */
  async function save(e: TargetedSubmitEvent<HTMLFormElement>): Promise<void> {
    e.preventDefault();
    /* r: the check answer. */
    const r = checkHa({ host, port, user, pass }, en);
    setHostErr('field' in r && r.field === 'host' ? r.error : '');
    setPortErr('field' in r && r.field === 'port' ? r.error : '');
    if ('field' in r) {
      (r.field === 'host' ? hostRef : portRef).current?.focus();
      return;
    }
    setBusy(true);
    setM({ text: '', tone: '' });
    /* pre: the broker state key before the save. */
    const pre = haKey;
    try {
      await saveCfg({ ha: { ...r.ha, discovery: disc } });
      setDirty(false);
      fill();
      setTrack({ on: r.ha.enabled, pre, settled: false });
    } catch (err) {
      setTrack(null);
      setM({ text: (err as Error).message, tone: 'bad' });
    }
    setBusy(false);
  }

  /* s, c: the core state and settings documents; ls, lc: the light views; ps, pc: the power views. */
  const s = deviceState.value, c = deviceCfg.value;
  const ls = st.value, lc = cfg.value, ps = powerState.value, pc = powerCfg.value, hs = heaterState.value, hc = heaterCfg.value;
  if (!s || !c) return null;
  /* broker: the broker address with port; age: the age of the last printer status; srcText: the source line. */
  const broker = `${c.ha.host}:${c.ha.port}`;
  const age = __PD_FAMILY__ === 'light' && ls ? (ls.printer.link === 'live' ? lastUpdate(ls.printer.age_s) : t('lh_offline')) : '';
  const srcText = __PD_FAMILY__ === 'light' && lc ? t(lc.source === 'ha' ? 'ha_src_used' : lc.source === 'bambu' ? 'ha_src_bambu' : lc.source === 'ddp' ? 'ha_src_ddp' : 'ha_src_none') : '';
  /* ents: the light entities that discovery creates for this source and product: the mode select only with none, the idle music switch
   * only with a printer source, both only with audio, and the logo entities only with a logo light. */
  const ents = __PD_FAMILY__ === 'light' && lc ? ENTS.filter(e => (!e.only || (e.only === 'standalone' ? lc.source === 'none' : isPrinterSource(lc.source)))
    && (!e.need || features.value[e.need])) : [];
  /* line: the status line beside Save. A failed save request shows its error. After a save, the line follows the live broker
   * state: a neutral Connecting line with a spinner, the green Connected line only for a confirmed connection, and the broker
   * error in the bad tone, as the cause and the broker error. A save that turns Home Assistant off shows a neutral Saved line. */
  const line: { text: string; tone: '' | 'ok' | 'bad'; spin: boolean } = m.text
    ? { ...m, spin: false }
    : !track
      ? { text: '', tone: '', spin: false }
      : !track.on
        ? { text: t('ha_saved_off'), tone: '', spin: false }
        : track.settled && s.ha.connected
          ? { text: t('ha_n_ok_t', broker), tone: 'ok', spin: false }
          : track.settled && s.ha.error
            ? { text: t('ha_line_bad', s.ha.error.replace(/\.$/, '')), tone: 'bad', spin: false }
            : { text: t('ha_n_conn', broker), tone: '', spin: true };
  /* brokerBad: true when the line shows a broker error after a save, so the What to check list shows under the save line too,
   * next to the cause; a failed save request is no broker problem and gets no list. */
  const brokerBad = !m.text && line.tone === 'bad';
  /* n: the number of discovered entities. */
  const n = __PD_FAMILY__ === 'power' && pc ? PENTS.length : __PD_FAMILY__ === 'heater' ? HENTS.length : ents.length;
  return (
    <section class="screen" data-screen="ha" aria-labelledby="h-ha" hidden={screen.value !== 'ha'}>
      <h1 id="h-ha">{t('nav_ha')}</h1>
      <div id="haNote">
        {!c.ha.enabled
          ? (
            <div class="note info">
              <Icon i={info} />
              <div><p><b>{t('ha_n_off_t')}</b></p><p>{t(__PD_FAMILY__ === 'heater' ? 'ha_n_off_p_heater' : __PD_FAMILY__ === 'power' ? 'ha_n_off_p_power' : 'ha_n_off_p')}</p></div>
            </div>
          )
          : s.ha.connected
            ? <Note tone="ok" icon={circleCheck} title={t('ha_n_ok_t', broker)} body={c.ha.discovery ? t(pc ? 'ha_n_ok_pp' : 'ha_n_ok_p', n) : t('ha_n_ok_nodisc')} />
            : s.ha.error
              ? (
                /* An unreachable broker or a refused login shows the broker error and a collapsed list of checks. */
                <Note tone="bad" icon={circleAlert} title={t('ha_n_bad_t')} body={`${s.ha.error.replace(/\.$/, '')}.`}>
                  <details class="how" id="haHelp">
                    <summary>{t('chk_t')}</summary>
                    <ul>
                      <li>{t('ha_help_1')}</li>
                      <li>{t('ha_help_2')}</li>
                      <li>{t('ha_help_3')}</li>
                    </ul>
                  </details>
                </Note>
              )
              : (
                <div class="note info" role="status">
                  <Icon i={loaderCircle} spin />
                  <div><p><b>{t('ha_n_conn', broker)}</b></p></div>
                </div>
              )}
      </div>
      <div class="group">
        <h2>{t('ha_conn')}</h2>
        <form
          class="panel"
          id="haForm"
          data-form=""
          noValidate
          onInput={edited}
          onChange={editedChange}
          onSubmit={save}
        >
          <div class="row">
            <Icon i={house} />
            <div class="grow"><b id="haEnL">{t('ha_enable')}</b><small>{t('ha_enable_hint')}</small></div>
            {/* The switch reads the input event, which fires before the form's handler: with the change event alone, the form's
              * render between the two events reset the checked state, so the first click after a save did nothing. It reads the
              * change event too, for a web view that fires no input event on a checkbox. */}
            <input
              type="checkbox"
              role="switch"
              id="haEn"
              aria-labelledby="haEnL"
              checked={en}
              onInput={e => setEn(e.currentTarget.checked)}
              onChange={e => setEn(e.currentTarget.checked)}
            />
          </div>
          {/* Each label element holds only the field name; hints and errors sit outside it and describe the field. An edit of a
            * field clears its error, as in setup: an error kept after the form returns to the saved values would stay, because Save
            * and Discard then hide. */}
          <div class="field topline">
            <label class="lbl" for="haHost">{t('ha_host')}</label>
            <input
              type="text"
              id="haHost"
              inputMode="url"
              autoComplete="off"
              placeholder={t('ha_host_ph')}
              aria-describedby="haHostE"
              aria-invalid={hostErr ? 'true' : undefined}
              ref={hostRef}
              value={host}
              onInput={e => {
                setHost(e.currentTarget.value);
                setHostErr('');
              }}
            />
            <small class="msg bad" id="haHostE" role="alert">{hostErr}</small>
          </div>
          <div class="pair">
            <label>
              <span class="lbl">{t('port')}</span>
              <input
                type="number"
                id="haPort"
                min={1}
                max={65535}
                aria-describedby="haPortE"
                aria-invalid={portErr ? 'true' : undefined}
                ref={portRef}
                value={port}
                onInput={e => {
                  setPort(e.currentTarget.value);
                  setPortErr('');
                }}
              />
            </label>
            <label>
              <span class="lbl">{t('user')}</span>
              <input type="text" id="haUser" autoComplete="off" value={user} onInput={e => setUser(e.currentTarget.value)} />
            </label>
            {/* The port error spans both columns under the port and user fields, so it does not wrap in the narrow port column. */}
            <small class="msg bad" id="haPortE" role="alert">{portErr}</small>
          </div>
          <div class="field topline">
            <label class="lbl" for="haPass">{t('password')}</label>
            <PasswordInput
              id="haPass"
              autocomplete="new-password"
              placeholder={c.ha.password_set ? t('pw_keep') : ''}
              describedBy={c.ha.password_set ? 'haPassH' : undefined}
              value={pass}
              onInput={setPass}
            />
            {/* The short Saved placeholder needs this hint, which tells that an empty field keeps the saved broker password. */}
            {c.ha.password_set ? <small class="hint fieldhint" id="haPassH">{t('pw_keep_h')}</small> : null}
          </div>
          <div class="row">
            <div class="grow"><b id="haDiscL">{t('ha_disc')}</b><small>{t('ha_disc_hint')}</small></div>
            {/* The switch reads the input event for the same reason as the enable switch. */}
            <input
              type="checkbox"
              role="switch"
              id="haDisc"
              aria-labelledby="haDiscL"
              checked={disc}
              onInput={e => setDisc(e.currentTarget.checked)}
              onChange={e => setDisc(e.currentTarget.checked)}
            />
          </div>
          <div class="row">
            <Icon i={tag} />
            <div class="grow"><b>{t('ha_base')}</b><small class="mono" id="haBase">{s.ha.base || t('unknown')}</small></div>
          </div>
          {__PD_FAMILY__ === 'power' && pc
            ? (
              <div class="row">
                <Icon i={cable} />
                <div class="grow"><b>{t('ha_state_topic')}</b><small class="mono">{s.ha.base ? s.ha.base + '/state' : t('unknown')}</small></div>
              </div>
            )
            : null}
          {__PD_FAMILY__ === 'light'
            ? (
              <div class="row" id="haSrcRow" hidden={!lc || lc.source === 'ha'}>
                <Icon i={cable} />
                <div class="grow"><b>{t('ha_src_title')}</b><small id="haSrcTxt">{srcText}</small></div>
                {/* The link opens the Light data source group of the Device settings page. Its name and tooltip name that group, as the
                  * Change link in the source row of the Status page does. */}
                <a class="btn sm" href="#device" aria-label={t('chg_src')} title={t('chg_src')} onClick={e => linkDevSection(e, 'grpSrc')}>{t('change')}</a>
              </div>
            )
            : null}
          <SaveLine id="ha" changed={changed} busy={busy} onDiscard={discard}>
            <span class={'msg' + (line.tone ? ' ' + line.tone : '')} id="haMsg" role="status">
              {line.spin ? <Icon i={loaderCircle} spin /> : null}{line.text}
            </span>
          </SaveLine>
          {/* A broker error after a save repeats the checks of the top note under the save line, where the cause shows. The list
            * starts collapsed, so the page never opens two lists at once. */}
          {brokerBad ? <Checks items={[t('ha_help_1'), t('ha_help_2'), t('ha_help_3')]} /> : null}
        </form>
      </div>
      {__PD_FAMILY__ === 'light'
        ? (
          <div class="group" id="haInput" hidden={lc?.source !== 'ha'}>
            <h2>{t('ha_src_title')}</h2>
            <div class="panel">
              <p class="helptext">{t('ha_src_help')}</p>
              <div class="row">
                <div class="grow"><b>{t('topic')}</b>{lc ? <Topic /> : null}</div>
                <span class="val" id="haAge">{age}</span>
              </div>
              {lc ? <Automation /> : null}
            </div>
          </div>
        )
        : null}
      {(__PD_FAMILY__ === 'power' && c.ha.discovery && ps && pc) || (__PD_FAMILY__ === 'heater' && c.ha.discovery)
        ? (
          <Section id="grpEnts" icon={house} title={t('ha_sees')} value={t('ha_ents_n', __PD_FAMILY__ === 'power' ? PENTS.length : HENTS.length)} open={entsOpen} onToggle={(_, o) => setEntsOpen(o)}>
            <div class="panel" id="haEnts">
              <ul class="ents one">
                {__PD_FAMILY__ === 'power' && ps && pc
                  ? PENTS.map(([kind, name, v]) => (
                    <li key={name}>
                      <span class="kind">{t(`k_${kind}`)}</span>
                      <b>{t(name)}</b>
                      <span class={`v${RAW.has(name) ? ' mono' : ''}`}>{s.ha.connected && v ? v(ps.power, pc.pwr) : ''}</span>
                    </li>
                  ))
                  : HENTS.map(([kind, name, v]) => (
                    <li key={name}>
                      <span class="kind">{t(`k_${kind}`)}</span>
                      <b>{t(name)}</b>
                      <span class={`v${RAW.has(name) ? ' mono' : ''}`}>{s.ha.connected && hs && hc && v ? v({ ...hs.heater, printer: hs.printer }, hc) : ''}</span>
                    </li>
                  ))}
              </ul>
            </div>
          </Section>
        )
        : (
          <div class="group">
            <h2>{t('ha_sees')}</h2>
            <div class="panel" id="haEnts">
              {__PD_FAMILY__ === 'light' && c.ha.discovery && ls && lc
                ? (
                  <ul class="ents">
                    {ents.map(e => (
                      <li key={e.name}>
                        <span class="kind">{t(`k_${e.kind}`)}</span>
                        {/* A ring product names its main light the ring; without audio the effect speed applies to custom color only. */}
                        <b>{t(e.name === 'e_light' && features.value.ring ? 'ring' : e.name)}</b>
                        <span class="v">{s.ha.connected ? e.value(ls, lc) : ''}</span>
                        <span class="hint">{t(e.name === 'e_speed' && !features.value.audio ? 'e_speed_h_manual' : `${e.name}_h`)}</span>
                      </li>
                    ))}
                  </ul>
                )
                : (
                  <div class="empty" style={{ 'padding': '24px' }}>
                    <Icon i={eyeOff} />
                    <h2 style={{ 'font-size': '18px' }}>{t('disc_off_t')}</h2>
                    <p style={{ 'margin-bottom': '0' }}>{t('disc_off_p')}</p>
                  </div>
                )}
            </div>
          </div>
        )}
    </section>
  );
}
