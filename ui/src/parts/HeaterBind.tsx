// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The printer bind form of a heater product (UI contract 8.1): the scan list, the access code, and Connect with a 20 s wait for a
 * live link. The Printer page and setup step 3 use it. Heater build only; the light Setup is not refactored. */
import type { JSX } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import { t } from '../i18n';
import { cmd, get, saveCfg } from '../api/http';
import type { FoundPrinter, PrinterScan } from '../api/types';
import { loaderCircle, printer as printerIc, refreshCw } from '../icons';
import { modelName } from '../lib/format';
import { heaterCfg, heaterState } from '../store';
import { Icon } from './Icon';

/* The bind form. onLive: called once the bound printer link is live. */
export function HeaterBind({ onLive }: { onLive?: () => void }): JSX.Element {
  /* list: the found printers; scanning: a scan runs; pick: the chosen printer; code: the typed access code; msg: the result line;
   * wait: seconds left of the link wait. */
  const [list, setList] = useState<FoundPrinter[]>([]);
  const [scanning, setScanning] = useState(false);
  const [pick, setPick] = useState<FoundPrinter | null>(null);
  const [code, setCode] = useState('');
  const [msg, setMsg] = useState<{ text: string; bad: boolean }>({ text: '', bad: false });
  const [wait, setWait] = useState(0);
  /* armed: true when a live link counts as the result of the last save: the link was not live at or since the save start, or the
   * save kept the printer that was saved before it. */
  const armed = useRef(false);
  /* gone: true after the form unmounts, so a running scan loop stops. */
  const gone = useRef(false);
  /* Scans for printers: the scan command, then one list read per second for up to 15 s. Stops when the form unmounts. */
  const scan = async (): Promise<void> => {
    setScanning(true);
    try {
      await cmd('printer_scan');
      for (let i = 0; i < 15; i++) {
        await new Promise(r => setTimeout(r, 1000));
        if (gone.current) return;
        /* j: one list read. */
        const j = await get<PrinterScan>('/api/printers');
        if (gone.current) return;
        setList(j.printers);
        if (!j.busy) break;
      }
    } catch (e) {
      if (gone.current) return;
      setMsg({ text: (e as Error).message, bad: true });
    }
    if (!gone.current) setScanning(false);
  };
  useEffect(() => {
    gone.current = false;
    void scan();
    return () => {
      gone.current = true;
    };
  }, []);
  /* link: the printer link of the state. */
  const link = heaterState.value?.printer.link;
  useEffect(() => {
    if (!wait) return;
    if (link === 'live' && armed.current) {
      setWait(0);
      setMsg({ text: t('pr_ok', pick?.name ?? ''), bad: false });
      onLive?.();
      return;
    }
    if (link === 'auth_failed') {
      setWait(0);
      setMsg({ text: t('code_refused'), bad: true });
      return;
    }
    /* id: the one-second wait step. */
    const id = setTimeout(() => {
      setWait(w => w - 1);
      if (wait === 1) setMsg({ text: t('pr_wait'), bad: false });
    }, 1000);
    return () => clearTimeout(id);
  }, [wait, link]);
  /* Records every non-live link, also while the save requests run, so a fast connection of the new printer still counts. */
  useEffect(() => {
    if (link !== 'live') armed.current = true;
  }, [link]);
  /* Saves the binding and starts the link wait. */
  const connect = async (): Promise<void> => {
    if (!pick) return;
    /* prev: the printer serial that was saved before this save. An empty field keeps the saved code, which belongs only to it. */
    const prev = heaterCfg.value?.printer.serial;
    if (!code && pick.serial !== prev) {
      setMsg({ text: t('hp_code_need'), bad: true });
      return;
    }
    armed.current = pick.serial === prev || link !== 'live';
    try {
      await saveCfg({ source: 'bambu', printer: { name: pick.name, serial: pick.serial, ip: pick.ip, model: pick.model, ...(code ? { access_code: code } : {}) } });
      setMsg({ text: t('pr_connecting', pick.name), bad: false });
      setWait(20);
    } catch (e) {
      setMsg({ text: (e as Error).message, bad: true });
    }
  };
  return (
    <div class="panel">
      {list.map(p => (
        <button key={p.serial} type="button" class="choice" aria-pressed={pick?.serial === p.serial} onClick={() => setPick(p)}>
          <Icon i={printerIc} /><span class="grow"><b>{p.name}</b><small>{modelName(p.model)} · {p.ip}</small></span>
        </button>
      ))}
      {scanning ? <div class="row"><Icon i={loaderCircle} spin /><div class="grow">{t('pr_scanning')}</div></div> : null}
      {!scanning && !list.length ? <div class="row"><div class="grow"><b>{t('pr_none_found')}</b><small>{t('pr_none_found_h')}</small></div></div> : null}
      <div class="btns"><button class="btn sm" type="button" disabled={scanning} onClick={() => void scan()}><Icon i={refreshCw} /><span>{t('scan_again')}</span></button></div>
      {pick
        ? (
          <>
            <div class="field">
              <label class="lbl" for="hbCode">{t('code')}</label>
              <input id="hbCode" type="text" autoComplete="off" value={code} placeholder={heaterCfg.value?.printer.access_code_set ? t('pw_keep') : ''} onInput={e => setCode(e.currentTarget.value)} aria-describedby="hbCodeH" />
              <span class="hint" id="hbCodeH">{t('code_help')} {t('hp_bind_relay_h')}</span>
            </div>
            <div class="btns">
              <button class="btn primary" type="button" disabled={wait > 0} onClick={() => void connect()}>{t('connect')}</button>
              {wait ? <span class="hint" aria-hidden="true">{wait} s</span> : null}
            </div>
          </>
        )
        : null}
      <p class={`msg${msg.bad ? ' bad' : ''}`} role="status" style={{ padding: '0 16px 12px' }}>{msg.text}</p>
    </div>
  );
}
