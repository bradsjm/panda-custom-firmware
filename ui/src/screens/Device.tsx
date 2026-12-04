// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Device Setup page: Wi-Fi, the light-only source and LED strip groups, hotspot, hostname, look, firmware, settings file, log,
 * and resets. Each group is a collapsible section. */
import { Fragment, type JSX, type TargetedEvent, type TargetedSubmitEvent } from 'preact';
import { useEffect, useLayoutEffect, useRef, useState } from 'preact/hooks';
import { lang, setLang, t } from '../i18n';
import {
  cfg, devSection, deviceCfg, deviceState, family, heaterCfg, info, log, otaRun, powerCfg, productName, scheme, screen, setScheme, setupStep, sysDarkMode,
} from '../store';
import { cmd, get, loadCfg, loadInfo, saveCfg } from '../api/http';
import {
  chevronRight, cpu, download, fileUp, globe, history, lightbulb, palette, pencil, rotateCcw, router, save, sun, tag, trash2, triangleAlert, upload,
  wifi, wifiOff,
} from '../icons';
import { bars, fmtClock, fmtUp, IPV4 } from '../lib/format';
import { HSCHEMA, PSCHEMA, SCHEMA, checkObj, differs } from '../lib/settingsFile';
import { GROUPS, HGROUPS, type Group } from '../api/types';
import { ask } from '../parts/Confirm';
import { Icon } from '../parts/Icon';
import { HeaterDeviceSettings } from '../parts/HeaterDeviceSettings';
import { PowerDeviceSettings } from '../parts/PowerDeviceSettings';
import { LightDeviceSettings } from '../parts/LightDeviceSettings';
import { PasswordInput } from '../parts/PasswordInput';
import { SaveLine } from '../parts/SaveLine';
import { Section, withOpen } from '../parts/Section';
import { Seg } from '../parts/Seg';
import { WifiPicker } from '../parts/WifiPicker';
import { toast } from '../parts/Toast';

/* A status line: its text and its tone. */
type Status = { text: string; tone: '' | 'ok' | 'bad' };
/* The form whose save runs, or an empty string: the hotspot or the hostname. The light part holds the source forms. */
type Busy = '' | 'ap' | 'host';

/* Largest app image that fits one app slot: 0x1F0000 bytes on a light product. */
const SLOT_MAX = 0x1f0000;
/* Largest app image that fits one app slot on a power product: 0x140000 bytes. */
const PSLOT_MAX = 0x140000;
/* Largest app image that fits one app slot on a heater product: 0x1E0000 bytes. */
const HSLOT_MAX = 0x1e0000;
/* Largest app image that fits one app slot on the Panda Jetpack: 0x1E0000 bytes. */
const JSLOT_MAX = 0x1e0000;

/* Returns true when the value names a settings group. */
const isGroup = (g: string): g is Group => GROUPS.some(x => x === g);

/* Media query for reduced motion. With it, the scroll to a group is instant. */
const RM = matchMedia('(prefers-reduced-motion: reduce)');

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

/* The Device Setup page. */
export function Device(): JSX.Element | null {
  /* True while the network picker shows. */
  const [wifiOpen, setWifiOpen] = useState(false);
  /* The hotspot form: its fields, errors, and edited flag. */
  const [apMode, setApMode] = useState('auto');
  const [apSsid, setApSsid] = useState('');
  const [apPass, setApPass] = useState('');
  const [apIp, setApIp] = useState('');
  /* apSsidErr: the inline hotspot name error; apPassErr, apIpErr: the inline password and address errors. */
  const [apSsidErr, setApSsidErr] = useState('');
  const [apPassErr, setApPassErr] = useState('');
  const [apIpErr, setApIpErr] = useState('');
  const [apDirty, setApDirty] = useState(false);
  /* The hostname form: its field, error, and edited flag. */
  const [hostIn, setHostIn] = useState('');
  const [hostErr, setHostErr] = useState('');
  const [hostDirty, setHostDirty] = useState(false);
  /* The form whose save runs, so its Save shows the saving state and cannot run twice. */
  const [busy, setBusy] = useState<Busy>('');
  /* True while the exported settings include passwords and access codes. */
  const [expCred, setExpCred] = useState(false);
  /* The firmware status line, the meter, the progress, and the disabled controls. */
  const [fwNote, setFwNote] = useState<Status>({ text: '', tone: '' });
  const [fwMeter, setFwMeter] = useState(false);
  const [fwPct, setFwPct] = useState(0);
  const [goOff, setGoOff] = useState(true);
  const [fileOff, setFileOff] = useState(false);
  /* The settings-import status line. */
  const [impNote, setImpNote] = useState<Status>({ text: '', tone: '' });
  /* The result line of the restart and reset buttons. */
  const [resetMsg, setResetMsg] = useState('');
  /* The firmware file input. */
  const fileRef = useRef<HTMLInputElement>(null);
  /* The log element. */
  const logEl = useRef<HTMLPreElement>(null);
  /* True while the log shows its last line. */
  const logEnd = useRef(true);
  /* The open groups by heading id. Every group starts collapsed. */
  const [openIds, setOpenIds] = useState<ReadonlySet<string>>(() => new Set());
  /* The light and power groups with pending work by heading id, as the family part reports them: a light source group with a
   * waiting change, a running save, or a visible error, an LED strip group with a waiting change, a save, or a color test, and a
   * power Protection, Output behavior, or Panda Touch group with a waiting change, a running action, or a visible error. */
  const [pendIds, setPendIds] = useState<ReadonlySet<string>>(() => new Set());
  /* The groups that stay open when the page shows: each has a waiting change, a running action, or a visible error. Each render
   * that has the settings and state sets it. */
  const keepOpen = useRef<ReadonlySet<string>>(new Set());
  /* Resets the settings forms when the settings reload or the language changes. */
  useLayoutEffect(() => {
    /* nc: the new settings document. */
    const nc = deviceCfg.value;
    if (!nc) return;
    if (!apDirty) {
      setApMode(nc.wifi.ap_mode);
      setApSsid(nc.wifi.ap_ssid);
      setApIp(nc.wifi.ap_ip);
      setApPass('');
    }
    if (!hostDirty) setHostIn(nc.device.hostname);
  }, [deviceCfg.value, lang.value]);
  /* sc: the saved settings; apChanged, hostChanged: true when the hotspot or hostname form differs from them. The fields compare
   * as the save sends them, and an empty hotspot password keeps the saved one, so only a typed password is a change. */
  const sc = deviceCfg.value;
  const apChanged = !!sc && (apMode !== sc.wifi.ap_mode || apSsid.trim() !== sc.wifi.ap_ssid || apIp.trim() !== sc.wifi.ap_ip || apPass !== '');
  const hostChanged = !!sc && hostIn.trim().toLowerCase() !== sc.device.hostname;
  /* Follows the saved settings again when the edits return a form to the saved values, as the LED strip section does. */
  useLayoutEffect(() => {
    if (apDirty && !apChanged) setApDirty(false);
  }, [apChanged, apDirty]);
  useLayoutEffect(() => {
    if (hostDirty && !hostChanged) setHostDirty(false);
  }, [hostChanged, hostDirty]);
  /* Keeps the log scrolled to its end when it was there. */
  useLayoutEffect(() => {
    /* el: the log element. */
    const el = logEl.current;
    if (el && logEnd.current) el.scrollTop = el.scrollHeight;
  }, [log.value]);
  /* onDev: true when this render shows the page. The effect reads this render's value, not the live signal, because Preact runs
   * a pending effect before the next render: the effect of the render that set the request, while the page was still hidden,
   * otherwise saw the new screen and focused a hidden heading. light: true on a light product, which alone has the source and
   * LED strip groups. */
  const onDev = screen.value === 'device';
  const light = family.value === 'light';
  /* Collapses every group when the page shows, except the groups in keepOpen. This effect comes before the deep link effect, so
   * a requested group opens after the collapse in the same render. */
  useEffect(() => {
    if (!onDev) return;
    /* keep: the groups that stay open. */
    const keep = keepOpen.current;
    setOpenIds(o => (o.size === keep.size && [...o].every(id => keep.has(id)) ? o : new Set(keep)));
  }, [onDev]);
  /* Opens the group that a link on another page requested once this page shows: it opens the group, scrolls to it, focuses its
   * heading, and clears the request. The effect runs after the render that unhides the page, so it follows the scroll to the
   * top of the router. */
  useEffect(() => {
    /* id: the requested heading id. */
    const id = devSection.value;
    if (!id || !onDev || !deviceCfg.value || !deviceState.value) return;
    devSection.value = null;
    setOpenIds(o => withOpen(o, id, true));
    scrollToGroup(id);
  }, [onDev, devSection.value, deviceCfg.value, deviceState.value]);
  /* c, s: the core settings and state documents; pw: true on a power product; ht: true on a heater product. */
  const c = deviceCfg.value, s = deviceState.value;
  const pw = family.value === 'power';
  const ht = family.value === 'heater';
  if (!c || !s) return null;
  /* W: the Wi-Fi state; inf: the firmware identity. */
  const W = s.wifi;
  const inf = info.value;
  /* hostname: the hostname in the field or the saved one; hostUrl: this page on the local network. */
  const hostname = (hostIn.trim() || c.device.hostname).toLowerCase();
  const hostUrl = `http://${hostname}.local/`;
  /* wfName: the network name; wfMeta: the line under it; wfTone: the dot class. */
  const wfName = W.connected ? W.ssid : W.configured ? (c.wifi.ssid || t('wifi_saved')) : t('wifi_none');
  const wfMeta = W.connected
    ? `${W.ip} · ${t(`sig_${bars(W.rssi)}`)} (${W.rssi} dBm)`
    : W.error ? W.error : W.configured ? t('wifi_trying') : t('wifi_none_p');
  const wfTone = W.connected ? 'ok' : W.error ? 'bad' : 'warn';
  /* logMeta: the up time, MAC, and hotspot line of the log group. */
  const logMeta = [t('uptime', fmtUp(s.uptime_s)), inf ? `MAC ${inf.mac}` : '', W.ap_on ? t('ap_on_meta', W.ap_ssid, W.ap_ip) : ''].filter(Boolean).join(' · ');
  /* slot: the inactive app slot, or null. */
  const slot = inf ? inf.inactive : null;
  /* fwVer, fwMeta, fwDet, slotText: the firmware rows; they stay empty until the identity arrives. */
  const fwVer = inf ? t('fw_version', inf.version) : '';
  const fwMeta = inf ? t('fw_running', inf.project, inf.running) : '';
  const fwDet = inf ? `${inf.product} · build ${inf.build} · ESP-IDF ${inf.idf} · ${inf.chip} · MAC ${inf.mac}` : '';
  const slotText = inf
    ? slot
      ? `${slot.label}: ${slot.project} ${slot.version}${slot.is_stock ? ' · ' + t('slot_stock') : ''}${slot.valid ? '' : ' · ' + t('slot_invalid')}`
      : t('slot_empty')
    : '';
  /* The groups that stay open when the page shows. A group stays open with a waiting change, a running action, or a visible
   * error: the open Wi-Fi picker, which holds the join, or a Wi-Fi error; the light and power groups that report pending work; a changed or
   * saving hotspot or hostname form, or its errors; a chosen firmware file, the upload, or a firmware error; a settings import
   * error; and a restart or reset result. A form counts as changed only after an edit: on the first render with the settings, as
   * on a page load at #device, its fields still hold their start values until the reset effect fills them. */
  keepOpen.current = new Set(Object.entries({
    grpWifi: wifiOpen || (!W.connected && !!W.error),
    ...(__PD_FAMILY__ === 'light' ? { grpSrc: light && pendIds.has('grpSrc'), grpStrip: light && pendIds.has('grpStrip') } : {}),
    ...(__PD_FAMILY__ === 'power' ? { grpPProt: pw && pendIds.has('grpPProt'), grpPOut: pw && pendIds.has('grpPOut'), grpPTouch: pw && pendIds.has('grpPTouch') } : {}),
    ...(__PD_FAMILY__ === 'heater' ? { grpHFlt: ht && !!(s as { heater?: { fault: { code: string | null } } }).heater?.fault.code } : {}),
    grpAp: (apDirty && apChanged) || busy === 'ap' || !!apSsidErr || !!apPassErr || !!apIpErr,
    grpHost: (hostDirty && hostChanged) || busy === 'host' || !!hostErr,
    grpFw: fwMeter || !goOff || fwNote.tone === 'bad',
    grpFile: impNote.tone === 'bad',
    grpReset: resetMsg !== '',
  }).filter(([, on]) => on).map(([id]) => id));
  /* The one-line current value of each group summary. Wi-Fi: the joined network, or the connection state. Hotspot: the saved
   * hotspot mode. Network: the saved address name. Appearance and language: the appearance choice and the UI language. Firmware:
   * the running version. Log: the event count. The light part gives the values of its own groups. */
  const sumWifi = W.connected ? W.ssid : W.configured ? t('wifi_notconn') : t('wifi_none');
  const sumAp = t(`ap_${c.wifi.ap_mode}`);
  const sumHost = `${c.device.hostname}.local`;
  const sumLook = `${t(`scheme_${scheme.value}`)} · ${lang.value === 'zh' ? '中文' : 'English'}`;
  /* nLog: the number of events in the log. */
  const nLog = log.value.ev.length;
  const sumLog = nLog === 0 ? t('log_none') : nLog === 1 ? t('log_n_one') : t('log_n', nLog);
  /* Opens or closes one group; each disclosure reports its toggles here. */
  const toggle = (id: string, on: boolean): void => setOpenIds(o => withOpen(o, id, on));

  /* Saves the hostname when it matches the allowed form. */
  const submitHost = async (e: TargetedSubmitEvent<HTMLFormElement>): Promise<void> => {
    e.preventDefault();
    /* h: the new hostname. */
    const h = hostIn.trim().toLowerCase();
    if (!/^[a-z0-9]([a-z0-9-]{0,29}[a-z0-9])?$/.test(h)) {
      setHostErr(t('host_bad'));
      document.getElementById('hostIn')?.focus();
      return;
    }
    setHostErr('');
    setBusy('host');
    try {
      await saveCfg({ device: { hostname: h } });
      setHostDirty(false);
      setHostIn(deviceCfg.value?.device.hostname ?? h);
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
    const w: { ap_mode: string; ap_ssid: string; ap_ip: string; ap_password?: string } = { ap_mode: apMode, ap_ssid: apSsid.trim(), ap_ip: apIp.trim() };
    const pw = apPass;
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
      setApDirty(false);
      setApPass('');
      /* nc: the reloaded settings. */
      const nc = deviceCfg.value;
      if (nc) {
        setApMode(nc.wifi.ap_mode);
        setApSsid(nc.wifi.ap_ssid);
        setApIp(nc.wifi.ap_ip);
      }
      toast(t('saved'));
    } catch (err) {
      toast((err as Error).message);
    }
    setBusy('');
  };
  /* Downloads the settings document as a JSON file. */
  const exportFile = async (): Promise<void> => {
    try {
      /* doc: the settings document; a: the download link. */
      const doc = await get<Record<string, unknown>>('/api/settings' + (expCred ? '?credentials=1' : ''));
      const a = document.createElement('a');
      a.href = URL.createObjectURL(new Blob([JSON.stringify(doc, null, 2)], { type: 'application/json' }));
      /* slug: the product slug from the firmware project name, such as panda-jetpack. */
      const slug = (info.value?.project ?? 'panda').replace(/_open$/, '').replace(/_/g, '-');
      a.download = `${slug}-${c.device.hostname}.json`;
      document.body.append(a);
      a.click();
      a.remove();
      setTimeout(() => URL.revokeObjectURL(a.href), 1000);
    } catch (e) {
      toast((e as Error).message);
    }
  };
  /* Reads, checks, and saves a settings file. */
  const importFile = async (e: TargetedEvent<HTMLInputElement>): Promise<void> => {
    /* f: the chosen file; doc: the parsed and checked document; changed: the groups that differ. */
    const f = e.currentTarget.files?.[0];
    e.currentTarget.value = '';
    if (!f) return;
    let doc: Record<string, unknown> = {};
    try {
      if (f.size > 16384) throw new Error(t('imp_big'));
      /* raw: the parsed file; fields: its values; rest: the document without its version. */
      const raw: unknown = JSON.parse(await f.text());
      if (!raw || typeof raw !== 'object' || Array.isArray(raw)) throw new Error(t('imp_version'));
      const fields = raw as Record<string, unknown>;
      const rest: Record<string, unknown> = { ...fields };
      if (rest.version !== 1) throw new Error(t('imp_version'));
      delete rest.version;
      /* A file of another product family fails before any save: each family has a top-level section that the others lack. */
      if ((pw ? ['light', 'source', 'printer', 'heater'] : ht ? ['light', 'pwr'] : ['pwr', 'heater']).some(k => k in rest)) throw new Error(t('imp_family'));
      doc = checkObj('', pw ? PSCHEMA : ht ? HSCHEMA : SCHEMA, rest);
    } catch (err) {
      setImpNote({ text: err instanceof SyntaxError ? t('imp_json') : (err as Error).message, tone: 'bad' });
      return;
    }
    /* lc, pc, hc: the light, power, and heater settings views; groups: the light settings groups by name, for the comparison. */
    const lc = cfg.value, pc = powerCfg.value, hc = heaterCfg.value;
    const groups = lc as unknown as Record<Group, Record<string, unknown>>;
    /* fp: the pwr section of the file. Its Touch preference is the touch change group, the other fields are the power group. */
    const fp = (doc.pwr ?? {}) as Record<string, unknown>;
    const { touch: ft, ...fpw } = fp;
    const changed: Group[] = pc
      ? [...(['device', 'wifi', 'ha'] as const).filter(g => g in doc && differs(doc[g], pc[g])),
        ...(differs(fpw, pc.pwr) ? ['power' as const] : []), ...(ft !== undefined && differs(ft, pc.pwr.touch) ? ['touch' as const] : [])]
      /* A heater file changes each of its groups that differs from the device, in the order of the firmware change groups. */
      : hc ? HGROUPS.filter(g => g in doc && differs(doc[g], hc[g]))
      : !lc ? [] : Object.keys(doc).filter(isGroup).filter(g => {
      /* next: the group in the file; nextFields: its values; prev: the group on the device. */
      const next = doc[g];
      if (g === 'source') return JSON.stringify(next) !== JSON.stringify(lc.source);
      const nextFields = next as Record<string, unknown>;
      const prev = groups[g];
      /* now: the group as the device holds it, for the compared keys. */
      const now: Record<string, unknown> = {};
      Object.keys(nextFields).forEach(k => {
        now[k] = prev[k];
      });
      return JSON.stringify(next) !== JSON.stringify(now);
    });
    if (!changed.length) {
      setImpNote({ text: t('imp_same'), tone: 'ok' });
      return;
    }
    /* ul: the list of changed groups for the dialog. */
    const ul = <ul class="chk">{changed.map(g => <li key={g}>{t(`grp_${g}`)}</li>)}</ul>;
    if (!await ask(t('imp_t'), [t('imp_p', f.name), ul, t('imp_p2')], t('imp_yes'))) return;
    try {
      /* r: the save answer. */
      const r = await saveCfg({ version: 1, ...doc });
      setImpNote({ text: t('imp_ok', (r.changed || changed).map(g => t(`grp_${g}`)).join(', ')), tone: 'ok' });
    } catch (err) {
      setImpNote({ text: (err as Error).message, tone: 'bad' });
    }
  };
  /* Clears the event log. */
  const clearLog = async (): Promise<void> => {
    try {
      await cmd('log_clear');
      log.value = { seq: log.value.seq, ev: [] };
    } catch (e) {
      toast((e as Error).message);
    }
  };
  /* Confirms and sends one restart or reset command. A power product gets its own factory reset text. */
  const runCmd = async (k: 'restart' | 'lighting_reset' | 'factory_reset'): Promise<void> => {
    if (!await ask(t(`cf_${k}_t`), [t(pw && k === 'factory_reset' ? 'cf_freset_pwr' : `cf_${k}_p`)], t(`cf_${k}_yes`), k !== 'restart')) return;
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
  /* Restarts into the other app slot after a confirmation. */
  const stock = async (): Promise<void> => {
    /* sl: the inactive app slot; isStock: true when that slot holds the stock firmware; name: the project and version of that slot. */
    const sl = info.value?.inactive;
    if (!sl || !sl.valid) return;
    const isStock = sl.is_stock;
    const name = `${sl.project} ${sl.version}`;
    if (!await ask(
      t(isStock ? 'stock_t' : 'prev_t'),
      isStock ? [t('stock_p', sl.version), t('stock_p2')] : [t('prev_p', name)],
      t(isStock ? 'stock_yes' : 'prev_yes'),
      isStock,
    )) return;
    try {
      await cmd('boot_inactive');
      setFwNote({ text: isStock ? t('stock_done', sl.version) : t('prev_done', name), tone: 'ok' });
    } catch (e) {
      setFwNote({ text: (e as Error).message, tone: 'bad' });
    }
  };
  /* Shows the file name that the firmware chooser picked. */
  const chooseFw = (): void => {
    /* f: the chosen file. */
    const f = fileRef.current?.files?.[0];
    setGoOff(!f);
    setFwNote({ text: f ? f.name : '', tone: '' });
  };
  /* Uploads a firmware image to /ota with upload progress, then waits for the restart and checks the running build. */
  const uploadFw = (f: File): void => {
    /* before: the identity before the update; x: the request. */
    const before = inf ? { v: inf.version, b: inf.build } : null;
    const x = new XMLHttpRequest();
    setFwMeter(true);
    setFwPct(0);
    setGoOff(true);
    setFileOff(true);
    /* end: restores the controls after a failure. */
    const end = (text: string): void => {
      setFwNote({ text, tone: 'bad' });
      setGoOff(false);
      setFileOff(false);
      otaRun.value = false;
    };
    x.open('POST', '/ota');
    x.setRequestHeader('OTA-Type', 'ota_fw');
    x.setRequestHeader('Content-Type', 'application/octet-stream');
    x.upload.onprogress = e => {
      if (!e.lengthComputable) return;
      /* pct: the upload percentage. */
      const pct = Math.round(e.loaded / e.total * 100);
      setFwPct(pct);
      setFwNote({ text: t('fw_up', pct), tone: '' });
    };
    x.timeout = 300000;
    x.onerror = () => end(t('fw_lost'));
    x.ontimeout = () => end(t('fw_lost'));
    x.onload = () => {
      void (async () => {
        /* j: the JSON answer. */
        let j: { ok?: boolean; error?: string; restart_ms?: number } | null = null;
        try {
          j = JSON.parse(x.responseText) as { ok?: boolean; error?: string; restart_ms?: number };
        } catch {
          /* not JSON */
        }
        if (x.status !== 200 || !j || !j.ok) {
          end((j && j.error) || t('err_http', x.status));
          return;
        }
        setFwPct(100);
        setFwNote({ text: t('fw_restart'), tone: '' });
        await new Promise(r => setTimeout(r, (j.restart_ms || 1500) + 3000));
        for (let i = 0; i < 45; i++) {
          try {
            await loadInfo();
            break;
          } catch {
            await new Promise(r => setTimeout(r, 2000));
          }
        }
        otaRun.value = false;
        setFileOff(false);
        if (fileRef.current) fileRef.current.value = '';
        /* now: the identity after the update. */
        const now = info.value;
        if (!now || !before) setFwNote({ text: t('fw_noanswer'), tone: 'bad' });
        else if (now.version !== before.v || now.build !== before.b) setFwNote({ text: t('fw_ok', now.version, now.build), tone: 'ok' });
        else setFwNote({ text: t('fw_same', now.version), tone: 'bad' });
        setFwMeter(false);
      })();
    };
    otaRun.value = true;
    x.send(f);
  };
  /* Checks the chosen file, then asks before installing it. The slot size limit depends on the product family. */
  const install = async (): Promise<void> => {
    /* f: the chosen file; head: its first byte. */
    const f = fileRef.current?.files?.[0];
    if (!f) return;
    const head = new Uint8Array(await f.slice(0, 1).arrayBuffer())[0];
    if (head !== 0xe9) {
      setFwNote({ text: t('fw_not_app'), tone: 'bad' });
      return;
    }
    if (f.size > (pw ? PSLOT_MAX : ht ? HSLOT_MAX : productName.value === 'Panda Jetpack' ? JSLOT_MAX : SLOT_MAX)) {
      setFwNote({ text: t('fw_too_big'), tone: 'bad' });
      return;
    }
    if (!await ask(t('fw_ask_t'), [t('fw_ask_p', f.name)], t('fw_install'))) return;
    uploadFw(f);
  };
  return (
    <section class="screen" data-screen="device" aria-labelledby="h-dev" hidden={screen.value !== 'device'}>
      <h1 id="h-dev">{t('dev_title')}</h1>
      {/* Each group is a collapsed disclosure whose summary names the group and its current value, so the list of summaries is
        * the page index. */}
      <Section id="grpWifi" icon={wifi} tone={wfTone} title={t('wifi')} value={sumWifi} open={openIds.has('grpWifi')} onToggle={toggle}>
        <div class="panel">
          <div class="row">
            <svg class="ic" id="wfIc" viewBox="0 0 24 24" dangerouslySetInnerHTML={{ __html: W.connected ? wifi : wifiOff }} />
            <div class="grow"><b id="wfName">{wfName}</b><small id="wfMeta">{wfMeta}</small></div>
            <span class={`dot ${wfTone}`} id="wfDot" />
          </div>
          <div class="btns" style={{ 'border-top': '1px solid var(--line)' }}>
            <button class="btn sm" type="button" id="wfChange" aria-expanded={wifiOpen} onClick={() => setWifiOpen(!wifiOpen)}>
              <Icon i={pencil} /><span>{t('wifi_change')}</span>
            </button>
          </div>
        </div>
        <div id="wfPick" style={{ 'margin-top': '12px' }} hidden={!wifiOpen}>
          {wifiOpen ? <WifiPicker id="dev" /> : null}
        </div>
      </Section>
      {/* The light data source and LED strip groups exist only on a light product. The light part reports the pending work of
        * each group, so the page keeps that group open when it shows again. */}
      {__PD_FAMILY__ === 'light' && light ? <LightDeviceSettings open={openIds} onToggle={toggle} onPending={(id, on) => setPendIds(o => withOpen(o, id, on))} /> : null}
      {__PD_FAMILY__ === 'heater' && ht ? <HeaterDeviceSettings open={openIds} onToggle={toggle} /> : null}
      {/* The Protection, Output behavior, and Panda Touch groups exist only on a power product. */}
      {__PD_FAMILY__ === 'power' && pw ? <PowerDeviceSettings open={openIds} onToggle={toggle} onPending={(id, on) => setPendIds(o => withOpen(o, id, on))} /> : null}
      <Section id="grpAp" icon={router} title={t('hotspot')} value={sumAp} open={openIds.has('grpAp')} onToggle={toggle}>
        <form
          class="panel"
          id="apForm"
          data-form=""
          noValidate
          onInput={() => setApDirty(true)}
          onChange={() => setApDirty(true)}
          onSubmit={e => { void submitAp(e); }}
        >
          {/* Each label element holds only the field name; hints and errors sit outside it and describe the field. */}
          <div class="field">
            <label class="lbl" for="apMode">{t('ap_mode')}</label>
            {/* The select reads the input event, which fires before the form's handler, so the form's render cannot reset the pick.
              * It reads the change event too, for a web view that fires no input event on a select. */}
            <select
              id="apMode"
              aria-describedby="apModeH"
              value={apMode}
              onInput={e => setApMode(e.currentTarget.value)}
              onChange={e => setApMode(e.currentTarget.value)}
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
            <input type="text" id="apSsid" autoComplete="off" maxLength={32} aria-describedby="apSsidE" aria-invalid={apSsidErr ? 'true' : undefined} value={apSsid} onInput={e => { setApSsid(e.currentTarget.value); setApSsidErr(''); }} />
            <small class="msg bad" id="apSsidE" role="alert">{apSsidErr}</small>
          </div>
          <div class="field">
            <label class="lbl" for="apPass">{t('ap_pass')}</label>
            <PasswordInput id="apPass" value={apPass} onInput={v => { setApPass(v); setApPassErr(''); }} placeholder={c.wifi.ap_password_set ? t('pw_keep') : ''} autocomplete="new-password" describedBy={c.wifi.ap_password_set ? 'apPassH apPassE' : 'apPassE'} invalid={!!apPassErr} />
            {/* The short Saved placeholder needs this hint, which tells that an empty field keeps the saved hotspot password. */}
            {c.wifi.ap_password_set ? <small class="hint fieldhint" id="apPassH">{t('pw_keep_h')}</small> : null}
            <small class="msg bad" id="apPassE" role="alert">{apPassErr}</small>
          </div>
          <div class="field">
            <label class="lbl" for="apIp">{t('ap_ip')}</label>
            <input type="text" id="apIp" class="mono" inputMode="decimal" autoComplete="off" aria-describedby="apIpE" aria-invalid={apIpErr ? 'true' : undefined} value={apIp} onInput={e => { setApIp(e.currentTarget.value); setApIpErr(''); }} />
            <small class="msg bad" id="apIpE" role="alert">{apIpErr}</small>
          </div>
          {/* The consequence hint stays after the unsaved hint, because it applies to every save of this form. */}
          <SaveLine
            id="ap"
            changed={apChanged}
            busy={busy === 'ap'}
            onDiscard={() => {
              setApMode(c.wifi.ap_mode);
              setApSsid(c.wifi.ap_ssid);
              setApIp(c.wifi.ap_ip);
              setApPass('');
              setApSsidErr('');
              setApPassErr('');
              setApIpErr('');
              setApDirty(false);
              /* The Discard button hides once the change is gone, so the focus moves to the first field. */
              document.getElementById('apMode')?.focus();
            }}
          >
            <span class="hint">{t('ap_save_hint')}</span>
          </SaveLine>
        </form>
      </Section>
      <Section id="grpHost" icon={tag} title={t('netname')} value={sumHost} open={openIds.has('grpHost')} onToggle={toggle}>
        <form class="panel" id="hostForm" data-form="" noValidate onInput={() => setHostDirty(true)} onChange={() => setHostDirty(true)} onSubmit={e => { void submitHost(e); }}>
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
              value={hostIn}
              onInput={e => {
                setHostIn(e.currentTarget.value);
                setHostErr('');
              }}
            />
            <small class="hint fieldhint" id="hostH"><span>{t('host_open')}</span> <a class="mono" id="hostUrl" href={hostUrl}>{hostUrl}</a></small>
            <small class="msg bad" id="hostE" role="alert">{hostErr}</small>
          </div>
          <SaveLine
            id="host"
            changed={hostChanged}
            busy={busy === 'host'}
            onDiscard={() => { setHostIn(c.device.hostname); setHostErr(''); setHostDirty(false); document.getElementById('hostIn')?.focus(); }}
          />
        </form>
      </Section>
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
      <Section id="grpFw" icon={cpu} title={t('firmware')} value={fwVer} open={openIds.has('grpFw')} onToggle={toggle}>
        <div class="panel">
          <div class="row"><Icon i={cpu} /><div class="grow"><b id="fwVer">{fwVer}</b><small id="fwMeta">{fwMeta}</small></div></div>
          <div class="row"><div class="grow"><b>{t('fw_details')}</b><small class="mono" id="fwDet">{fwDet}</small></div></div>
          <div class="row">
            <Icon i={history} />
            <div class="grow"><b>{t('fw_other')}</b><small id="slotMeta">{slotText}</small></div>
            <button class="btn sm" type="button" id="stockBtn" hidden={!(slot && slot.valid)} onClick={() => { void stock(); }}>
              <Icon i={history} /><span>{t(slot?.is_stock ? 'stock' : 'prev')}</span>
            </button>
          </div>
          <div class="upload">
            <Icon i={fileUp} />
            <div>{t('fw_choose')}</div>
            <input type="file" accept=".bin,application/octet-stream" id="fwFile" aria-label={t('fw_file')} ref={fileRef} disabled={fileOff} onChange={chooseFw} />
          </div>
          <div class="meter" id="fwMeter" hidden={!fwMeter}><span style={{ width: `${fwPct}%` }} /></div>
          <div class="btns">
            <button class="btn primary" type="button" id="fwGo" disabled={goOff} onClick={() => { void install(); }}>
              <Icon i={upload} /><span>{t('fw_install')}</span>
            </button>
            <span class={`msg${fwNote.tone ? ' ' + fwNote.tone : ''}`} id="fwMsg" role="status">{fwNote.text}</span>
          </div>
        </div>
      </Section>
      {/* Every family exports and imports its settings document (GET and POST /api/settings). */}
      <Section id="grpFile" icon={fileUp} title={t('sfile')} open={openIds.has('grpFile')} onToggle={toggle}>
        <div class="panel">
          <div class="row"><Icon i={save} /><div class="grow"><b>{t('sfile_title')}</b><small>{t('sfile_hint')}</small></div></div>
          <div class="row">
            <div class="grow"><b id="expCredL">{t('exp_cred')}</b><small>{t('exp_cred_hint')}</small></div>
            <input type="checkbox" role="switch" id="expCred" aria-labelledby="expCredL" checked={expCred} onChange={e => setExpCred(e.currentTarget.checked)} />
          </div>
          <div class="btns" style={{ 'border-top': '1px solid var(--line)' }}>
            <button class="btn sm" type="button" id="exp" onClick={() => { void exportFile(); }}><Icon i={download} /><span>{t('export')}</span></button>
            <label class="btn sm">
              <Icon i={upload} /><span>{t('import')}</span>
              <input type="file" accept=".json,application/json" class="vh" id="imp" onChange={e => { void importFile(e); }} />
            </label>
            <span class={`msg${impNote.tone ? ' ' + impNote.tone : ''}`} id="impMsg" role="status">{impNote.text}</span>
          </div>
        </div>
      </Section>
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
    </section>
  );
}
