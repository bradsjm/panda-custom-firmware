/* The Device Setup page: Wi-Fi, the light data source with its printer, LED strip, hotspot, hostname, look, firmware, settings file, log, and resets. */
import { Fragment, type JSX, type TargetedEvent, type TargetedSubmitEvent } from 'preact';
import { useLayoutEffect, useRef, useState } from 'preact/hooks';
import { lang, setLang, t } from '../i18n';
import {
  bound, cfg, info, log, musicMode, otaRun, scheme, screen, setScheme, setupStep, st, sysDarkMode,
} from '../store';
import { cmd, get, loadCfg, loadInfo, saveCfg } from '../api/http';
import {
  chevronRight, cpu, download, fileUp, globe, history, house, lightbulb, pencil, printer, radioReceiver, rotateCcw, save, search, sun,
  trash2, triangleAlert, upload, wifi, wifiOff,
} from '../icons';
import { bars, lastUpdate, fmtClock, fmtUp, IPV4 } from '../lib/format';
import { connText } from '../lib/conn';
import { SCHEMA, checkObj } from '../lib/settingsFile';
import { DDP_PORT, GROUPS, type Group, type Source } from '../api/types';
import { ask } from '../parts/Confirm';
import { Icon } from '../parts/Icon';
import { PasswordInput } from '../parts/PasswordInput';
import { PrinterAddress, ipError } from '../parts/PrinterAddress';
import { SourcePicker } from '../parts/SourcePicker';
import { StripSettings } from '../parts/StripSettings';
import { haTopic } from '../parts/Automation';
import { WifiPicker } from '../parts/WifiPicker';
import { toast } from '../parts/Toast';

/* A status line: its text and its tone. */
type Status = { text: string; tone: '' | 'ok' | 'bad' };

/* Largest app image that fits one app slot (0x1F0000 bytes). */
const SLOT_MAX = 0x1f0000;

/* Returns true when the value names a settings group. */
const isGroup = (g: string): g is Group => GROUPS.some(x => x === g);

/* The Device Setup page. */
export function Device(): JSX.Element | null {
  /* True while the network picker shows. */
  const [wifiOpen, setWifiOpen] = useState(false);
  /* The access code being typed and its error. */
  const [devCode, setDevCode] = useState('');
  const [devCodeErr, setDevCodeErr] = useState('');
  /* The printer address mode, the address being edited, and its error. */
  const [devAuto, setDevAuto] = useState(false);
  const [devIp, setDevIp] = useState('');
  const [devIpErr, setDevIpErr] = useState('');
  /* The source picked in the printer-data picker, or null to follow the settings. */
  const [devSrc, setDevSrc] = useState<Source | null>(null);
  /* The hotspot form: its fields, errors, and edited flag. */
  const [apMode, setApMode] = useState('auto');
  const [apSsid, setApSsid] = useState('');
  const [apPass, setApPass] = useState('');
  const [apIp, setApIp] = useState('');
  const [apSsidBad, setApSsidBad] = useState(false);
  const [apPassErr, setApPassErr] = useState('');
  const [apIpErr, setApIpErr] = useState('');
  const [apDirty, setApDirty] = useState(false);
  /* The hostname form: its field, error, and edited flag. */
  const [hostIn, setHostIn] = useState('');
  const [hostErr, setHostErr] = useState('');
  const [hostDirty, setHostDirty] = useState(false);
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
  /* Resets the settings forms when the settings reload or the language changes. */
  useLayoutEffect(() => {
    /* nc, ns: the new settings and state documents. */
    const nc = cfg.value;
    const ns = st.value;
    if (!nc) return;
    setDevAuto(nc.printer.auto_address);
    setDevIp((ns && ns.printer.ip) || nc.printer.ip);
    setDevIpErr('');
    setDevCode('');
    setDevCodeErr('');
    setDevSrc(nc.source);
    if (!apDirty) {
      setApMode(nc.wifi.ap_mode);
      setApSsid(nc.wifi.ap_ssid);
      setApIp(nc.wifi.ap_ip);
      setApPass('');
    }
    if (!hostDirty) setHostIn(nc.device.hostname);
  }, [cfg.value, lang.value]);
  /* Follows the state's printer address while the address is automatic. */
  useLayoutEffect(() => {
    if (!devAuto) return;
    /* ns, nc: the current state and settings documents. */
    const ns = st.value, nc = cfg.value;
    if (!ns || !nc) return;
    setDevIp(ns.printer.ip || nc.printer.ip);
  }, [st.value]);
  /* Keeps the log scrolled to its end when it was there. */
  useLayoutEffect(() => {
    /* el: the log element. */
    const el = logEl.current;
    if (el && logEnd.current) el.scrollTop = el.scrollHeight;
  }, [log.value]);
  /* c, s: the settings and state documents. */
  const c = cfg.value, s = st.value;
  if (!c || !s) return null;
  /* W: the Wi-Fi state; inf: the firmware identity; src: the shown source. */
  const W = s.wifi;
  const inf = info.value;
  const src = devSrc ?? c.source;
  /* topic: the MQTT topic that the light bar expects from Home Assistant. */
  const topic = haTopic();
  /* hostname: the hostname in the field or the saved one; hostUrl: this page on the local network. */
  const hostname = (hostIn.trim() || c.device.hostname || 'pandastatus').toLowerCase();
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

  /* Saves the access code when it has eight characters. */
  const saveCode = async (): Promise<void> => {
    /* v: the new access code. */
    const v = devCode.trim();
    if (v.length !== 8) {
      setDevCodeErr(t('code_len'));
      document.getElementById('devCode')?.focus();
      return;
    }
    setDevCodeErr('');
    try {
      await saveCfg({ printer: { access_code: v } });
      toast(t('code_saved'));
    } catch (e) {
      toast((e as Error).message);
    }
  };
  /* Saves the automatic-address switch. */
  const toggleAuto = async (auto: boolean): Promise<void> => {
    setDevAuto(auto);
    setDevIpErr('');
    try {
      await saveCfg({ printer: { auto_address: auto } });
      toast(auto ? t('auto_on') : t('auto_off', cfg.value?.printer.ip ?? ''));
    } catch (e) {
      toast((e as Error).message);
    }
  };
  /* Saves the fixed printer address when it is valid. */
  const saveIp = async (): Promise<void> => {
    /* err: the address error. */
    const err = ipError(devIp, devAuto);
    if (err) {
      setDevIpErr(err);
      document.getElementById('devIp')?.focus();
      return;
    }
    setDevIpErr('');
    /* v: the fixed address. */
    const v = devIp.trim();
    try {
      await saveCfg({ printer: { ip: v } });
      toast(t('ip_saved', v));
    } catch (e) {
      toast((e as Error).message);
    }
  };
  /* Saves the picked printer-data source. */
  const saveSrc = async (): Promise<void> => {
    try {
      await saveCfg({ source: src });
      toast(t('src_saved', t(`src_${src}`)));
    } catch (e) {
      toast((e as Error).message);
    }
  };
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
    try {
      await saveCfg({ device: { hostname: h } });
      setHostDirty(false);
      setHostIn(cfg.value?.device.hostname ?? h);
      toast(t('host_saved', h));
    } catch (err) {
      toast((err as Error).message);
    }
  };
  /* Saves the hotspot settings after the old checks. */
  const submitAp = async (e: TargetedSubmitEvent<HTMLFormElement>): Promise<void> => {
    e.preventDefault();
    /* w: the hotspot settings; pw: the new password, or empty to keep. */
    const w: { ap_mode: string; ap_ssid: string; ap_ip: string; ap_password?: string } = { ap_mode: apMode, ap_ssid: apSsid.trim(), ap_ip: apIp.trim() };
    const pw = apPass;
    if (!w.ap_ssid) {
      setApSsidBad(true);
      document.getElementById('apSsid')?.focus();
      toast(t('ap_name_need'));
      return;
    }
    setApSsidBad(false);
    if (pw && (pw.length < 8 || pw.length > 63)) {
      setApPassErr(t('wifi_pass_len'));
      document.getElementById('apPass')?.focus();
      return;
    }
    setApPassErr('');
    if (!IPV4.test(w.ap_ip)) {
      setApIpErr(t('ip_bad'));
      document.getElementById('apIp')?.focus();
      return;
    }
    setApIpErr('');
    if (pw) w.ap_password = pw;
    try {
      await saveCfg({ wifi: w });
      setApDirty(false);
      setApPass('');
      /* nc: the reloaded settings. */
      const nc = cfg.value;
      if (nc) {
        setApMode(nc.wifi.ap_mode);
        setApSsid(nc.wifi.ap_ssid);
        setApIp(nc.wifi.ap_ip);
      }
      toast(t('saved'));
    } catch (err) {
      toast((err as Error).message);
    }
  };
  /* Downloads the settings document as a JSON file. */
  const exportFile = async (): Promise<void> => {
    try {
      /* doc: the settings document; a: the download link. */
      const doc = await get<Record<string, unknown>>('/api/settings' + (expCred ? '?credentials=1' : ''));
      const a = document.createElement('a');
      a.href = URL.createObjectURL(new Blob([JSON.stringify(doc, null, 2)], { type: 'application/json' }));
      a.download = `panda-status-${c.device.hostname}.json`;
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
      doc = checkObj('', SCHEMA, rest);
    } catch (err) {
      setImpNote({ text: err instanceof SyntaxError ? t('imp_json') : (err as Error).message, tone: 'bad' });
      return;
    }
    /* groups: the settings groups by name, for the comparison. */
    const groups = c as unknown as Record<Group, Record<string, unknown>>;
    const changed = Object.keys(doc).filter(isGroup).filter(g => {
      /* next: the group in the file; nextFields: its values; prev: the group on the device. */
      const next = doc[g];
      if (g === 'source') return JSON.stringify(next) !== JSON.stringify(c.source);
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
  /* Confirms and sends one restart or reset command. */
  const runCmd = async (k: 'restart' | 'lighting_reset' | 'factory_reset'): Promise<void> => {
    if (!await ask(t(`cf_${k}_t`), [t(`cf_${k}_p`)], t(`cf_${k}_yes`), k !== 'restart')) return;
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
    x.onerror = () => end(t('fw_lost'));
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
        otaRun.value = false;
        await new Promise(r => setTimeout(r, (j.restart_ms || 1500) + 3000));
        for (let i = 0; i < 45; i++) {
          try {
            await loadInfo();
            break;
          } catch {
            await new Promise(r => setTimeout(r, 2000));
          }
        }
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
  /* Checks the chosen file, then asks before installing it. */
  const install = async (): Promise<void> => {
    /* f: the chosen file; head: its first byte. */
    const f = fileRef.current?.files?.[0];
    if (!f) return;
    const head = new Uint8Array(await f.slice(0, 1).arrayBuffer())[0];
    if (head !== 0xe9) {
      setFwNote({ text: t('fw_not_app'), tone: 'bad' });
      return;
    }
    if (f.size > SLOT_MAX) {
      setFwNote({ text: t('fw_too_big'), tone: 'bad' });
      return;
    }
    if (!await ask(t('fw_ask_t'), [t('fw_ask_p', f.name)], t('fw_install'))) return;
    uploadFw(f);
  };
  return (
    <section class="screen" data-screen="device" aria-labelledby="h-dev" hidden={screen.value !== 'device'}>
      <h1 id="h-dev">{t('dev_title')}</h1>
      <div class="group">
        <h2>{t('wifi')}</h2>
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
          {wifiOpen ? <WifiPicker id="dev" onDone={() => { /* the Device Setup page needs no done step */ }} /> : null}
        </div>
      </div>
      {/* The light data source: the source picker with its Save, then the details of the saved source. */}
      <div class="group" id="srcGroup">
        <h2>{t('src_title')}</h2>
        <div class="panel" id="devPrinter">
          <div id="devSrc"><SourcePicker name="src-dev" value={src} onPick={v => setDevSrc(v)} /></div>
          <div class="btns topline" hidden={src === c.source}>
            <button class="btn sm primary" type="button" id="devSrcSave" onClick={() => { void saveSrc(); }}><span>{t('save')}</span></button>
          </div>
          <div id="devSrcDetail" class="srcdetail">
            {c.source === 'bambu' && bound.value
              ? (
                <>
                  <div class="row">
                    <Icon i={printer} />
                    <div class="grow"><b>{c.printer.name || t('your_printer')}</b><small class="mono">{[c.printer.model, c.printer.serial].filter(Boolean).join(' · ')}</small></div>
                    <span class="val">{t(`l_${s.printer.link}`)}</span>
                  </div>
                  <PrinterAddress
                    id="dev"
                    auto={devAuto}
                    onAuto={v => { void toggleAuto(v); }}
                    ip={devIp}
                    onIp={v => setDevIp(v)}
                    error={devIpErr}
                    onSave={() => { void saveIp(); }}
                  />
                  <label class="field topline">
                    <span>{t('code')}</span>
                    <span class="pw">
                      <input
                        type="text"
                        id="devCode"
                        class="mono"
                        maxLength={8}
                        autoComplete="off"
                        placeholder={c.printer.access_code_set ? t('pw_keep') : t('code_ph')}
                        aria-describedby="devCodeE"
                        aria-invalid={devCodeErr ? 'true' : undefined}
                        value={devCode}
                        onInput={e => setDevCode(e.currentTarget.value)}
                      />
                      <button class="btn" type="button" id="devCodeSave" onClick={() => { void saveCode(); }}>{t('save')}</button>
                    </span>
                    <small class="msg bad" id="devCodeE" role="alert">{devCodeErr}</small>
                  </label>
                  {/* The connection details are for troubleshooting, so they need Advanced. */}
                  {(() => {
                    /* cn: the connection text of the sharing role, in the same words as the Status screen. */
                    const cn = connText(s.printer, bound.value, s.printer.ip || c.printer.ip, 'settings');
                    return (
                      <div class="row topline connrow" data-adv-only="" id="devConn">
                        <div class="grow">
                          <b>{t('connection')}</b>
                          <small class={cn.mono ? 'mono' : undefined}>{cn.pre}{cn.ip ? <a href={`http://${cn.ip}/`}>{cn.ip}</a> : null}{cn.post}</small>
                          <small>{cn.detail}</small>
                        </div>
                        <span class="val">{lastUpdate(s.printer.age_s)}</span>
                      </div>
                    );
                  })()}
                  {/* The leader rule explains why this device or another one holds the printer connection. */}
                  <p class="hint pad" data-adv-only="" id="devConnHint">{t('cn_lead_hint')}</p>
                  <div class="btns topline">
                    <a class="btn sm" href="#setup" data-setup-step="3" onClick={() => (setupStep.value = 3)}><Icon i={search} />{t('pr_change')}</a>
                  </div>
                </>
              )
              : c.source === 'ha'
                ? (
                  <>
                    <div class="row">
                      <Icon i={house} />
                      <div class="grow"><b>{t('topic')}</b><small class="mono" data-topic="">{topic}</small></div>
                      <span class="val">{s.printer.link === 'live' ? lastUpdate(s.printer.age_s) : t('lh_offline')}</span>
                    </div>
                    <p class="hint pad">{t('ha_rule')}</p>
                    <div class="btns topline">
                      <a class="btn sm" href="#ha"><span>{t('nav_ha')}</span><Icon i={chevronRight} /></a>
                    </div>
                  </>
                )
                : c.source === 'ddp'
                  ? (
                    <>
                      {/* The receiver: the listening port, then what to enter in WLED with this bar's address and LED count. */}
                      <div class="row" id="ddpRow">
                        <Icon i={radioReceiver} />
                        <div class="grow"><b>{t('src_ddp')}</b><small id="ddpListen">{t('ddp_listen', DDP_PORT)}</small></div>
                      </div>
                      <p class="hint pad" id="ddpWled">{t('ddp_wled', W.ip || W.ap_ip, c.light.led_count)}</p>
                      <div class="btns topline">
                        <a class="btn sm" href="#lights"><span>{t('nav_lights')}</span><Icon i={chevronRight} /></a>
                      </div>
                    </>
                  )
                  : (
                    <>
                      <div class="row">
                        <Icon i={lightbulb} />
                        <div class="grow"><b>{t('no_printer')}</b><small>{t(c.source === 'none' ? (musicMode.value ? 'pm_music' : 'pm_manual') : 'pm_setup')}</small></div>
                      </div>
                      <div class="btns topline">
                        <a class="btn sm primary" href="#setup" data-setup-step="3" onClick={() => (setupStep.value = 3)}><Icon i={search} />{t('h_connect')}</a>
                      </div>
                    </>
                  )}
          </div>
        </div>
      </div>
      <div class="group" data-adv-only="" id="stripGroup">
        <h2>{t('strip')}</h2>
        <StripSettings />
      </div>
      <div class="group">
        <h2>{t('hotspot')}</h2>
        <form
          class="panel"
          id="apForm"
          data-form=""
          noValidate
          onInput={() => setApDirty(true)}
          onChange={() => setApDirty(true)}
          onSubmit={e => { void submitAp(e); }}
        >
          <label class="field">
            <span>{t('ap_mode')}</span>
            <select id="apMode" value={apMode} onChange={e => setApMode(e.currentTarget.value)}>
              <option value="auto">{t('ap_auto')}</option>
              <option value="always">{t('ap_always')}</option>
              <option value="off">{t('ap_off')}</option>
            </select>
            <small class="hint" style={{ 'margin-top': '6px' }}>{t('ap_hint')}</small>
          </label>
          <label class="field">
            <span>{t('ap_name')}</span>
            <input type="text" id="apSsid" autoComplete="off" maxLength={32} aria-invalid={apSsidBad ? 'true' : undefined} value={apSsid} onInput={e => setApSsid(e.currentTarget.value)} />
          </label>
          <label class="field">
            <span>{t('ap_pass')}</span>
            <PasswordInput id="apPass" value={apPass} onInput={v => setApPass(v)} placeholder={c.wifi.ap_password_set ? t('pw_keep') : ''} autocomplete="new-password" describedBy="apPassE" invalid={!!apPassErr} />
            <small class="msg bad" id="apPassE" role="alert">{apPassErr}</small>
          </label>
          <label class="field" data-adv-only="">
            <span>{t('ap_ip')}</span>
            <input type="text" id="apIp" class="mono" inputMode="decimal" autoComplete="off" aria-describedby="apIpE" aria-invalid={apIpErr ? 'true' : undefined} value={apIp} onInput={e => setApIp(e.currentTarget.value)} />
            <small class="msg bad" id="apIpE" role="alert">{apIpErr}</small>
          </label>
          <div class="btns" style={{ 'border-top': '1px solid var(--line)' }}>
            <button class="btn primary sm" type="submit"><span>{t('save')}</span></button>
            <span class="hint">{t('ap_save_hint')}</span>
          </div>
        </form>
      </div>
      <div class="group">
        <h2>{t('netname')}</h2>
        <form class="panel" id="hostForm" data-form="" noValidate onInput={() => setHostDirty(true)} onChange={() => setHostDirty(true)} onSubmit={e => { void submitHost(e); }}>
          <label class="field">
            <span>{t('hostname')}</span>
            <span class="pw">
              <input
                type="text"
                class="mono"
                id="hostIn"
                autoComplete="off"
                maxLength={31}
                aria-describedby="hostE"
                aria-invalid={hostErr ? 'true' : undefined}
                value={hostIn}
                onInput={e => setHostIn(e.currentTarget.value)}
              />
              <button class="btn" type="submit">{t('save')}</button>
            </span>
            <small class="hint" style={{ 'margin-top': '6px' }}><span>{t('host_open')}</span> <a class="mono" id="hostUrl" href={hostUrl}>{hostUrl}</a></small>
            <small class="msg bad" id="hostE" role="alert">{hostErr}</small>
          </label>
        </form>
      </div>
      <div class="group">
        <h2>{t('look')}</h2>
        <div class="panel">
          <div class="row">
            <Icon i={globe} />
            <div class="grow"><b>{t('language')}</b></div>
            <div class="seg" role="group" aria-label={t('language')}>
              <button type="button" data-lang="en" aria-pressed={lang.value === 'en'} onClick={() => setLang('en', true)}>English</button>
              <button type="button" data-lang="zh" lang="zh" aria-pressed={lang.value === 'zh'} onClick={() => setLang('zh', true)}>中文</button>
            </div>
          </div>
          <div class="row">
            <Icon i={sun} />
            <div class="grow"><b>{t('scheme')}</b><small><span>{t('scheme_sys')}</span> <span data-sys-now="">{t(sysDarkMode.value ? 'scheme_dark' : 'scheme_light')}</span></small></div>
            <div class="seg" role="group" aria-label={t('scheme')}>
              <button type="button" data-scheme="system" aria-pressed={scheme.value === 'system'} onClick={() => setScheme('system')}>{t('scheme_system')}</button>
              <button type="button" data-scheme="light" aria-pressed={scheme.value === 'light'} onClick={() => setScheme('light')}>{t('scheme_light')}</button>
              <button type="button" data-scheme="dark" aria-pressed={scheme.value === 'dark'} onClick={() => setScheme('dark')}>{t('scheme_dark')}</button>
            </div>
          </div>
        </div>
      </div>
      <div class="group">
        <h2>{t('firmware')}</h2>
        <div class="panel">
          <div class="row"><Icon i={cpu} /><div class="grow"><b id="fwVer">{fwVer}</b><small id="fwMeta">{fwMeta}</small></div></div>
          <div class="row" data-adv-only=""><div class="grow"><b>{t('fw_details')}</b><small class="mono" id="fwDet">{fwDet}</small></div></div>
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
      </div>
      <div class="group">
        <h2>{t('sfile')}</h2>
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
      </div>
      <div class="group" data-adv-only="">
        <h2>{t('log')}</h2>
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
      </div>
      <div class="group">
        <h2>{t('reset_title')}</h2>
        <div class="panel">
          <div class="btns">
            <button class="btn" type="button" data-confirm="restart" onClick={() => { void runCmd('restart'); }}><Icon i={rotateCcw} /><span>{t('restart')}</span></button>
            <button class="btn" type="button" data-confirm="lighting_reset" onClick={() => { void runCmd('lighting_reset'); }}><Icon i={lightbulb} /><span>{t('lreset')}</span></button>
            <button class="btn danger" type="button" data-confirm="factory_reset" onClick={() => { void runCmd('factory_reset'); }}><Icon i={triangleAlert} /><span>{t('freset')}</span></button>
            <a class="btn" href="#setup" data-setup-step="1" onClick={() => (setupStep.value = 1)}>{t('setup_again')}</a>
          </div>
          <p class="hint" id="resetMsg" role="status" style={{ padding: '0 16px 12px' }}>{resetMsg}</p>
        </div>
      </div>
    </section>
  );
}
