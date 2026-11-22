// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The printer bind form of a heater product (UI contract 8.1): the scan list, the access code, and Connect with a 20 s wait for a
 * live link. The Printer page and setup step 3 use it. Heater build only; the light Setup is not refactored. */
import type { JSX } from 'preact';
import { useEffect, useState } from 'preact/hooks';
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
  /* Scans for printers: the scan command, then one list read per second for up to 15 s. */
  const scan = async (): Promise<void> => {
    setScanning(true);
    try {
      await cmd('printer_scan');
      for (let i = 0; i < 15; i++) {
        await new Promise(r => setTimeout(r, 1000));
        /* j: one list read. */
        const j = await get<PrinterScan>('/api/printers');
        setList(j.printers);
        if (!j.busy) break;
      }
    } catch (e) {
      setMsg({ text: (e as Error).message, bad: true });
    }
    setScanning(false);
  };
  useEffect(() => {
    void scan();
  }, []);
  /* link: the printer link of the state. */
  const link = heaterState.value?.printer.link;
  useEffect(() => {
    if (!wait) return;
    if (link === 'live') {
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
  /* Saves the binding and starts the link wait. */
  const connect = async (): Promise<void> => {
    if (!pick) return;
    /* keep: the saved code of the same printer stays when the field is empty. */
    const keep = !code && heaterCfg.value?.printer.access_code_set && heaterCfg.value.printer.serial === pick.serial;
    try {
      await saveCfg({ source: 'bambu', printer: { name: pick.name, serial: pick.serial, ip: pick.ip, model: pick.model, ...(keep ? {} : { access_code: code }) } });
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
