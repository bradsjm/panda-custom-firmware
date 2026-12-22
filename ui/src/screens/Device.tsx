// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Device Setup page: Wi-Fi, the family groups, hotspot, hostname, look, firmware, settings file, log, and resets. A heater
 * product shows the same groups under three headings: Heater, Connections, and System. Each group is a
 * collapsible section. The page mounts each time it shows, so every group starts collapsed, and a group with pending work opens. */
import { Fragment, type JSX, type TargetedSubmitEvent } from 'preact';
import { signal } from '@preact/signals';
import { useEffect, useLayoutEffect, useRef, useState } from 'preact/hooks';
import { lang, setLang, t } from '../i18n';
import { devSection, deviceCfg, deviceState, family, info, log, logAdd, scheme, setScheme, setupStep, sysDarkMode } from '../store';
import { cmd, commitLog, loadCfg, loadLog, saveCfg } from '../api/http';
import {
  chevronRight, globe, history, lightbulb, palette, pencil, rotateCcw, router, sun, tag, trash2, triangleAlert, wifi, wifiOff,
} from '../icons';
import { useDraft } from '../lib/draft';
import { bars, fmtClock, fmtUp, IPV4 } from '../lib/format';
import { RM } from '../lib/fx';
import type { CoreSettings } from '../api/types';
import { ask, confirmRestart } from '../parts/Confirm';
import { FirmwareUpdate } from '../parts/FirmwareUpdate';
import { Icon } from '../parts/Icon';
import { HeaterDeviceSettings } from '../parts/HeaterDeviceSettings';
import { PowerDeviceSettings } from '../parts/PowerDeviceSettings';
import { LightDeviceSettings } from '../parts/LightDeviceSettings';
import { PasswordInput } from '../parts/PasswordInput';
import { SaveLine } from '../parts/SaveLine';
import { Section, withOpen } from '../parts/Section';
import { Seg } from '../parts/Seg';
import { SettingsFile } from '../parts/SettingsFile';
import { pickerBusy, WifiPicker } from '../parts/WifiPicker';
import { toast } from '../parts/Toast';

/* The form whose save runs, or an empty string: the hotspot or the hostname. The family parts hold their own forms. */
type Busy = '' | 'ap' | 'host';

/* Opens a group, scrolls its summary row to the top of the view, and moves the focus to its heading. The group opens before the
 * focus moves, so the scroll reaches the open group. The page root scroll padding keeps the summary row clear of the Beacon. The
 * heading takes tabindex -1 only for this focus move and drops it on blur, so a click on the heading text focuses the summary,
 * which Enter and Space toggle. */
function scrollToGroup(id: string): void {
  /* h: the group heading; d: the disclosure that holds it. */
  const h = document.getElementById(id);
  if (!h) return;
  const d = h.closest('details');
  if (d) d.open = true;
  (d ?? h).scrollIntoView({ block: 'start', behavior: RM.matches ? 'instant' : 'smooth' });
  h.tabIndex = -1;
  h.addEventListener('blur', () => h.removeAttribute('tabindex'), { once: true });
  h.focus({ preventScroll: true });
}

/* True while the network picker shows. It lives in the module, so a page change during a join keeps the picker, its wait, and its
 * typed form; the page closes it on mount when the picker holds nothing to keep. */
const wifiOpen = signal(false);

/* The Device Setup page. */
export function Device(): JSX.Element | null {
  /* apSsidErr: the inline hotspot name error; apPassErr, apIpErr: the inline password and address errors. */
  const [apSsidErr, setApSsidErr] = useState('');
  const [apPassErr, setApPassErr] = useState('');
  const [apIpErr, setApIpErr] = useState('');
  /* The inline hostname error. */
  const [hostErr, setHostErr] = useState('');
  /* The form whose save runs, so its Save shows the saving state and cannot run twice. */
  const [busy, setBusy] = useState<Busy>('');
  /* The result line of the restart and reset buttons. */
  const [resetMsg, setResetMsg] = useState('');
  /* The log element. */
  const logEl = useRef<HTMLPreElement>(null);
  /* True while the log shows its last line. */
  const logEnd = useRef(true);
  /* Closes a picker that holds nothing to keep before the first render, so it does not mount, reset, and scan again on return. */
  useState(() => {
    if (!pickerBusy('dev')) wifiOpen.value = false;
  });
  /* The open groups by heading id. Every group starts collapsed. */
  const [openIds, setOpenIds] = useState<ReadonlySet<string>>(() => new Set());
  /* The family and firmware groups that their parts have reported since the page mounted, by heading id. The first report of a group
   * comes from the mount effect of its part; the order of the part and page effects is not fixed, so that report opens its group. */
  const seen = useRef(new Set<string>());
  /* c, s: the core settings and state documents; ready: both are known. */
  const c = deviceCfg.value, s = deviceState.value;
  const ready = !!c && !!s;
  /* ap, host: the drafts of the hotspot and hostname forms. An empty hotspot password keeps the saved one, so only a typed password
   * is a change. */
  const ap = useDraft('ap', { mode: c?.wifi.ap_mode ?? 'auto', ssid: c?.wifi.ap_ssid ?? '', ip: c?.wifi.ap_ip ?? '', pass: '' });
  const host = useDraft('host', { name: c?.device.hostname ?? '' });
  /* Keeps the log scrolled to its end when it was there. */
  useLayoutEffect(() => {
    /* el: the log element. */
    const el = logEl.current;
    if (el && logEnd.current) el.scrollTop = el.scrollHeight;
  }, [log.value]);
  /* Opens the groups of this page with pending work once the documents are known: a Wi-Fi error or an open network picker, and a
   * changed hotspot or hostname form. The family and firmware parts open their own groups (report). This effect comes before the
   * deep link effect, so a requested group opens after it. */
  useEffect(() => {
    if (!c || !s) return;
    /* keep: the groups to open. */
    const keep: string[] = [];
    if ((!s.wifi.connected && s.wifi.error) || wifiOpen.peek()) keep.push('grpWifi');
    if (ap.dirty) keep.push('grpAp');
    if (host.dirty) keep.push('grpHost');
    setOpenIds(o => new Set([...o, ...keep]));
  }, [ready]);
  /* Opens the group that a link on another page requested: it opens the group, scrolls to it, focuses its heading, and clears the
   * request. The effect runs after the render that mounts the page, so it follows the scroll to the top of the router. */
  useEffect(() => {
    /* id: the requested heading id. */
    const id = devSection.value;
    if (!id || !ready) return;
    devSection.value = null;
    setOpenIds(o => withOpen(o, id, true));
    scrollToGroup(id);
  }, [devSection.value, ready]);
  /* light, pw, ht: true on a light, power, or heater product. */
  const light = family.value === 'light';
  const pw = family.value === 'power';
  const ht = family.value === 'heater';
  if (!c || !s) return null;
  /* W: the Wi-Fi state; inf: the firmware identity. */
  const W = s.wifi;
  const inf = info.value;
  /* hostname: the hostname in the field or the saved one; hostUrl: this page on the local network. */
  const hostname = (host.d.name.trim() || c.device.hostname).toLowerCase();
  const hostUrl = `http://${hostname}.local/`;
  /* wfName: the network name; wfMeta: the line under it; wfTone: the dot class. */
  const wfName = W.connected ? W.ssid : W.configured ? (c.wifi.ssid || t('wifi_saved')) : t('wifi_none');
  const wfMeta = W.connected
    ? `${W.ip} · ${t(`sig_${bars(W.rssi)}`)} (${W.rssi} dBm)`
    : W.error ? W.error : W.configured ? t('wifi_trying') : t('wifi_none_p');
  const wfTone = W.connected ? 'ok' : W.error ? 'bad' : 'warn';
  /* logMeta: the up time, MAC, and hotspot line of the log group. */
  const logMeta = [t('uptime', fmtUp(s.uptime_s)), inf ? `MAC ${inf.mac}` : '', W.ap_on ? t('ap_on_meta', W.ap_ssid, W.ap_ip) : ''].filter(Boolean).join(' · ');
  /* The one-line current value of each group summary. Wi-Fi: the joined network, or the connection state. Hotspot: the saved
   * hotspot mode. Network: the saved address name. Appearance and language: the appearance choice and the UI language. Log: the
   * event count. The family and firmware parts give the values of their own groups. */
  const sumWifi = W.connected ? W.ssid : W.configured ? t('wifi_notconn') : t('wifi_none');
  const sumAp = t(`ap_${c.wifi.ap_mode}`);
  const sumHost = `${c.device.hostname}.local`;
  const sumLook = `${t(`scheme_${scheme.value}`)} · ${lang.value === 'zh' ? '中文' : 'English'}`;
  /* nLog: the number of events in the log. */
  const nLog = log.value.ev.length;
  const sumLog = nLog === 0 ? t('log_none') : nLog === 1 ? t('log_n_one') : t('log_n', nLog);
  /* Opens or closes one group; each disclosure reports its toggles here. */
  const toggle = (id: string, on: boolean): void => setOpenIds(o => withOpen(o, id, on));
  /* Records a report of pending work from a family or firmware group: a waiting change, a running action, or a visible error. The
   * first report of a group since the page mounted opens the group when work is pending; later reports change nothing, so the page
   * never opens a group that the user closed. */
  const report = (id: string, on: boolean): void => {
    /* first: this is the mount report of the group. */
    const first = !seen.current.has(id);
    seen.current.add(id);
    if (on && first) setOpenIds(o => withOpen(o, id, true));
  };

  /* Saves the hostname when it matches the allowed form. */
  const submitHost = async (e: TargetedSubmitEvent<HTMLFormElement>): Promise<void> => {
    e.preventDefault();
    /* h: the new hostname. */
    const h = host.d.name.trim().toLowerCase();
    if (!/^[a-z0-9]([a-z0-9-]{0,29}[a-z0-9])?$/.test(h)) {
      setHostErr(t('host_bad'));
      document.getElementById('hostIn')?.focus();
      return;
    }
    setHostErr('');
    setBusy('host');
    try {
      await saveCfg({ device: { hostname: h } });
      host.reset();
      toast(t('host_saved', h));
    } catch (err) {
      toast((err as Error).message);
    }
    setBusy('');
  };
  /* Saves the hotspot settings after the field checks. Every field error shows under its field at once, and the first wrong
   * field takes the focus, so no error of an earlier save stays beside a field that is now right. */
  const submitAp = async (e: TargetedSubmitEvent<HTMLFormElement>): Promise<void> => {
    e.preventDefault();
    /* w: the hotspot settings; pw: the new password, or empty to keep. */
    const w: { ap_mode: CoreSettings['wifi']['ap_mode']; ap_ssid: string; ap_ip: string; ap_password?: string } = { ap_mode: ap.d.mode, ap_ssid: ap.d.ssid.trim(), ap_ip: ap.d.ip.trim() };
    const pw = ap.d.pass;
    /* errs: the error of each field in page order, or an empty string for a right field. */
    const errs: [string, string][] = [
      ['apSsid', w.ap_ssid ? '' : t('ap_name_need')],
      ['apPass', pw && (pw.length < 8 || pw.length > 63) ? t('ap_pass_len') : ''],
      ['apIp', IPV4.test(w.ap_ip) ? '' : t('ip_bad')],
    ];
    setApSsidErr(errs[0][1]);
    setApPassErr(errs[1][1]);
    setApIpErr(errs[2][1]);
    /* bad: the first wrong field, or undefined when every field is right. */
    const bad = errs.find(([, m]) => m);
    if (bad) {
      document.getElementById(bad[0])?.focus();
      return;
    }
    if (pw) w.ap_password = pw;
    setBusy('ap');
    try {
      await saveCfg({ wifi: w });
      ap.reset();
      toast(t('saved'));
    } catch (err) {
      toast((err as Error).message);
    }
    setBusy('');
  };
  /* Clears the event log. */
  const clearLog = async (): Promise<void> => {
    const before = log.peek(); /**< A poll can finish while the device clears the log. */
    const push = logAdd.peek(); /**< A socket clear can already have newer events behind it. */
    try {
      await cmd('log_clear');
      if (log.peek() === before) commitLog({ seq: 0, ev: [] });
      else if (logAdd.peek() === push) await loadLog(); /* Only HTTP changed the log. Check which events survived. */
    } catch (e) {
      toast((e as Error).message);
    }
  };
  /* Confirms and sends one restart or reset command. A power product gets its own factory reset text. */
  const runCmd = async (k: 'restart' | 'lighting_reset' | 'factory_reset'): Promise<void> => {
    if (!await (k === 'restart' ? confirmRestart() : ask(t(`cf_${k}_t`), [t(pw && k === 'factory_reset' ? 'cf_freset_pwr' : `cf_${k}_p`)], t(`cf_${k}_yes`), true))) return;
    try {
      await cmd(k);
      setResetMsg(t(`cf_${k}_done`, c.wifi.ap_ssid));
      if (k === 'lighting_reset') {
        await loadCfg();
        toast(t('cf_lighting_reset_done'));
      }
    } catch (e) {
      setResetMsg((e as Error).message);
    }
  };
  return (
    <section class="screen" data-screen="device" aria-labelledby="h-dev">
      <h1 id="h-dev">{t('dev_title')}</h1>
      {/* Each group is a collapsed disclosure whose summary names the group and its current value, so the list of summaries is
        * the page index. Headings split the groups of a light or heater product, and the product's own groups come first. */}
      {__PD_FAMILY__ === 'heater' && ht
        ? (
          <>
            <h2 class="hsec">{t('nav_heater')}</h2>
            <HeaterDeviceSettings open={openIds} onToggle={toggle} onPending={report} />
            <h2 class="hsec">{t('hs_g_conn')}</h2>
          </>
        )
        : null}
      {/* Each family part reports the pending work of its groups, so the page opens them when it shows again. */}
      {__PD_FAMILY__ === 'light' && light
        ? (
          <>
            <h2 class="hsec">{t('nav_lights')}</h2>
            <LightDeviceSettings open={openIds} onToggle={toggle} onPending={report} />
            <h2 class="hsec">{t('hs_g_conn')}</h2>
          </>
        )
        : null}
      <Section id="grpWifi" icon={wifi} tone={wfTone} title={t('wifi')} value={sumWifi} open={openIds.has('grpWifi')} onToggle={toggle}>
        <div class="panel">
          <div class="row">
            <svg class="ic" id="wfIc" viewBox="0 0 24 24" dangerouslySetInnerHTML={{ __html: W.connected ? wifi : wifiOff }} />
            <div class="grow"><b id="wfName">{wfName}</b><small id="wfMeta">{wfMeta}</small></div>
            <span class={`dot ${wfTone}`} id="wfDot" />
          </div>
          <div class="btns" style={{ 'border-top': '1px solid var(--line)' }}>
            <button class="btn sm" type="button" id="wfChange" aria-expanded={wifiOpen.value} onClick={() => (wifiOpen.value = !wifiOpen.value)}>
              <Icon i={pencil} /><span>{t('wifi_change')}</span>
            </button>
          </div>
        </div>
        <div id="wfPick" style={{ 'margin-top': '12px' }} hidden={!wifiOpen.value}>
          {wifiOpen.value ? <WifiPicker id="dev" /> : null}
        </div>
      </Section>
      {__PD_FAMILY__ === 'power' && pw ? <PowerDeviceSettings open={openIds} onToggle={toggle} onPending={report} /> : null}
      <Section id="grpAp" icon={router} title={t('hotspot')} value={sumAp} open={openIds.has('grpAp')} onToggle={toggle}>
        <form
          class="panel"
          id="apForm"
          data-form=""
          noValidate
          onSubmit={e => { void submitAp(e); }}
        >
          {/* Each label element holds only the field name; hints and errors sit outside it and describe the field. */}
          <div class="field">
            <label class="lbl" for="apMode">{t('ap_mode')}</label>
            {/* The select reads the input event and the change event, for a web view that fires no input event on a select. */}
            <select
              id="apMode"
              aria-describedby="apModeH"
              value={ap.d.mode}
              onInput={e => ap.set({ mode: e.currentTarget.value as CoreSettings['wifi']['ap_mode'] })}
              onChange={e => ap.set({ mode: e.currentTarget.value as CoreSettings['wifi']['ap_mode'] })}
            >
              <option value="auto">{t('ap_auto')}</option>
              <option value="always">{t('ap_always')}</option>
              <option value="off">{t('ap_off')}</option>
            </select>
            <small class="hint fieldhint" id="apModeH">{t('ap_hint')}</small>
          </div>
          <div class="field">
            <label class="lbl" for="apSsid">{t('ap_name')}</label>
            {/* The name error under the field describes it, as the hostname error does. An edit of a hotspot field clears its error:
              * an error kept after the form returns to the saved values would stay, because Save and Discard then hide. */}
            <input type="text" id="apSsid" autoComplete="off" maxLength={32} aria-describedby="apSsidE" aria-invalid={apSsidErr ? 'true' : undefined} value={ap.d.ssid} onInput={e => { ap.set({ ssid: e.currentTarget.value }); setApSsidErr(''); }} />
            <small class="msg bad" id="apSsidE" role="alert">{apSsidErr}</small>
          </div>
          <div class="field">
            <label class="lbl" for="apPass">{t('ap_pass')}</label>
            <PasswordInput id="apPass" value={ap.d.pass} onInput={v => { ap.set({ pass: v }); setApPassErr(''); }} placeholder={c.wifi.ap_password_set ? t('pw_keep') : ''} autocomplete="new-password" describedBy={c.wifi.ap_password_set ? 'apPassH apPassE' : 'apPassE'} invalid={!!apPassErr} />
            {/* The short Saved placeholder needs this hint, which tells that an empty field keeps the saved hotspot password. */}
            {c.wifi.ap_password_set ? <small class="hint fieldhint" id="apPassH">{t('pw_keep_h')}</small> : null}
            <small class="msg bad" id="apPassE" role="alert">{apPassErr}</small>
          </div>
          <div class="field">
            <label class="lbl" for="apIp">{t('ap_ip')}</label>
            <input type="text" id="apIp" class="mono" inputMode="decimal" autoComplete="off" aria-describedby="apIpE" aria-invalid={apIpErr ? 'true' : undefined} value={ap.d.ip} onInput={e => { ap.set({ ip: e.currentTarget.value }); setApIpErr(''); }} />
            <small class="msg bad" id="apIpE" role="alert">{apIpErr}</small>
          </div>
          {/* The consequence hint stays after the unsaved hint, because it applies to every save of this form. */}
          <SaveLine
            id="ap"
            changed={ap.dirty}
            moved={ap.moved}
            busy={busy === 'ap'}
            onDiscard={() => {
              ap.reset();
              setApSsidErr('');
              setApPassErr('');
              setApIpErr('');
              /* The Discard button hides once the change is gone, so the focus moves to the first field. */
              document.getElementById('apMode')?.focus();
            }}
          >
            <span class="hint">{t('ap_save_hint')}</span>
          </SaveLine>
        </form>
      </Section>
      <Section id="grpHost" icon={tag} title={t('netname')} value={sumHost} open={openIds.has('grpHost')} onToggle={toggle}>
        <form class="panel" id="hostForm" data-form="" noValidate onSubmit={e => { void submitHost(e); }}>
          {/* The label element holds only the field name; the address hint and the error describe the field. */}
          <div class="field">
            <label class="lbl" for="hostIn">{t('hostname')}</label>
            {/* An edit clears the hostname error, as on the hotspot fields. */}
            <input
              type="text"
              class="mono"
              id="hostIn"
              autoComplete="off"
              maxLength={31}
              aria-describedby="hostH hostE"
              aria-invalid={hostErr ? 'true' : undefined}
              value={host.d.name}
              onInput={e => {
                host.set({ name: e.currentTarget.value });
                setHostErr('');
              }}
            />
            <small class="hint fieldhint" id="hostH"><span>{t('host_open')}</span> <a class="mono" id="hostUrl" href={hostUrl}>{hostUrl}</a></small>
            <small class="msg bad" id="hostE" role="alert">{hostErr}</small>
          </div>
          <SaveLine
            id="host"
            changed={host.dirty}
            moved={host.moved}
            busy={busy === 'host'}
            onDiscard={() => { host.reset(); setHostErr(''); document.getElementById('hostIn')?.focus(); }}
          />
        </form>
      </Section>
      {(__PD_FAMILY__ === 'heater' && ht) || (__PD_FAMILY__ === 'light' && light) ? <h2 class="hsec">{t('hs_g_sys')}</h2> : null}
      <Section id="grpLook" icon={palette} title={t('look')} value={sumLook} open={openIds.has('grpLook')} onToggle={toggle}>
        <div class="panel">
          <div class="row">
            <Icon i={globe} />
            <div class="grow"><b>{t('language')}</b></div>
            <Seg role="group" aria-label={t('language')}>
              <button type="button" data-lang="en" aria-pressed={lang.value === 'en'} onClick={() => setLang('en', true)}>English</button>
              <button type="button" data-lang="zh" lang="zh" aria-pressed={lang.value === 'zh'} onClick={() => setLang('zh', true)}>中文</button>
            </Seg>
          </div>
          <div class="row">
            <Icon i={sun} />
            <div class="grow"><b>{t('scheme')}</b><small><span>{t('scheme_sys')}</span> <span data-sys-now="">{t(sysDarkMode.value ? 'scheme_dark' : 'scheme_light')}</span></small></div>
            <Seg role="group" aria-label={t('scheme')}>
              <button type="button" data-scheme="system" aria-pressed={scheme.value === 'system'} onClick={() => setScheme('system')}>{t('scheme_system')}</button>
              <button type="button" data-scheme="light" aria-pressed={scheme.value === 'light'} onClick={() => setScheme('light')}>{t('scheme_light')}</button>
              <button type="button" data-scheme="dark" aria-pressed={scheme.value === 'dark'} onClick={() => setScheme('dark')}>{t('scheme_dark')}</button>
            </Seg>
          </div>
        </div>
      </Section>
      <FirmwareUpdate open={openIds} onToggle={toggle} onPending={on => report('grpFw', on)} />
      {/* Every family exports and imports its settings document (GET and POST /api/settings). */}
      <SettingsFile open={openIds} onToggle={toggle} />
      <Section id="grpLog" icon={history} title={t('log')} value={sumLog} open={openIds.has('grpLog')} onToggle={toggle}>
        <div class="panel">
          <div class="row">
            <div class="grow"><b>{t('log_title')}</b><small id="logMeta">{logMeta}</small></div>
            <button class="btn sm" type="button" id="logClr" onClick={() => { void clearLog(); }}><Icon i={trash2} /><span>{t('clear')}</span></button>
          </div>
          <pre
            class="log"
            id="log"
            tabIndex={0}
            aria-label={t('log')}
            ref={logEl}
            onScroll={e => {
              /* el: the log element. */
              const el = e.currentTarget;
              logEnd.current = el.scrollTop + el.clientHeight >= el.scrollHeight - 8;
            }}
          >
            {log.value.ev.length
              ? log.value.ev.map((ev, i) => (
                <Fragment key={i}>
                  {i ? '\n' : null}
                  <span class={ev.level === 'warn' ? 'w' : ev.level === 'error' ? 'e' : ''}>
                    <span class="t">{fmtClock(ev.t)}</span> {ev.msg}
                  </span>
                </Fragment>
              ))
              : t('log_empty')}
          </pre>
        </div>
      </Section>
      {/* The restart and reset actions stand apart from the settings. */}
      <div class="sectend">
        <Section id="grpReset" icon={rotateCcw} title={t('reset_title')} open={openIds.has('grpReset')} onToggle={toggle}>
          <div class="panel">
            <div class="btns">
              <button class="btn" type="button" data-confirm="restart" onClick={() => { void runCmd('restart'); }}><Icon i={rotateCcw} /><span>{t('restart')}</span></button>
              {/* Reset lighting returns every light setting to its default, so it uses the danger look of Factory reset. A power
                * product has no light settings, so it has no Reset lighting. */}
              {__PD_FAMILY__ === 'light' ? <button class="btn danger" type="button" data-confirm="lighting_reset" onClick={() => { void runCmd('lighting_reset'); }}><Icon i={lightbulb} /><span>{t('lreset')}</span></button> : null}
              <button class="btn danger" type="button" data-confirm="factory_reset" onClick={() => { void runCmd('factory_reset'); }}><Icon i={triangleAlert} /><span>{t('freset')}</span></button>
            </div>
            <p class="hint" id="resetMsg" role="status" style={{ padding: '0 16px 12px' }}>{resetMsg}</p>
          </div>
          {/* The setup wizard link sits with the restart and reset actions, where a user who wants to set up again looks for it. It
            * uses the right-aligned small link button of the Lights page. */}
          <div class="linkrow">
            <a class="btn sm" href="#setup" data-setup-step="1" onClick={() => (setupStep.value = 1)}><span>{t('setup_again')}</span><Icon i={chevronRight} /></a>
          </div>
        </Section>
      </div>
    </section>
  );
}
