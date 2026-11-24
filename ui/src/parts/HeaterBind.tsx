// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The printer bind form of a heater product (UI contract 8.1): the scan list, manual entry of the printer details, the access code,
 * and Connect with a 20 s wait for a live link. The Printer page and setup step 3 use it. Heater build only; the light Setup is not
 * refactored. */
import type { JSX } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import { t } from '../i18n';
import { cmd, get, saveCfg } from '../api/http';
import type { FoundPrinter, PrinterScan } from '../api/types';
import { loaderCircle, pencil, printer as printerIc, refreshCw } from '../icons';
import { modelName } from '../lib/format';
import { heaterCfg, heaterState } from '../store';
import { Icon } from './Icon';
import { ipError } from './PrinterAddress';

/* The link wait in seconds after a save. */
const WAIT_S = 20;

/* The bind form. onLive: called once the bound printer link is live. */
export function HeaterBind({ onLive }: { onLive?: () => void }): JSX.Element {
  /* list: the found printers; scanning: a scan runs; pick: the chosen printer, or 'manual' for typed details; code: the typed access
   * code; msg: the result line; wait: seconds left of the link wait. */
  const [list, setList] = useState<FoundPrinter[]>([]);
  const [scanning, setScanning] = useState(false);
  const [pick, setPick] = useState<FoundPrinter | 'manual' | null>(null);
  const [code, setCode] = useState('');
  const [msg, setMsg] = useState<{ text: string; bad: boolean }>({ text: '', bad: false });
  const [wait, setWait] = useState(0);
  /* name, sn, ip: the typed printer details of a manual pick. */
  const [name, setName] = useState('');
  const [sn, setSn] = useState('');
  const [ip, setIp] = useState('');
  /* snErr, ipErr, codeErr: the field errors, shown from the first Connect and cleared on input. */
  const [snErr, setSnErr] = useState('');
  const [ipErr, setIpErr] = useState('');
  const [codeErr, setCodeErr] = useState('');
  /* armed: true when a live link counts as the result of the last save: the link was not live at or since the save start, or the
   * save kept the printer that was saved before it. */
  const armed = useRef(false);
  /* gone: true after the form unmounts, so a running scan loop stops. */
  const gone = useRef(false);
  /* bound: the name of the printer that the last save bound, for the result line. */
  const bound = useRef('');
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
      setMsg({ text: t('pr_ok', bound.current), bad: false });
      onLive?.();
      return;
    }
    if (link === 'auth_failed') {
      setWait(0);
      setMsg({ text: '', bad: false });
      setCodeErr(t('code_refused'));
      document.getElementById('hbCode')?.focus();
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
  /* C: the printer settings; serial: the serial number of the pick; keep: an empty code keeps the saved code, which belongs only to
   * the saved printer. */
  const C = heaterCfg.value?.printer;
  const serial = pick === 'manual' ? sn.trim().toUpperCase() : pick?.serial ?? '';
  const keep = !!C?.access_code_set && !!serial && serial === C.serial;
  /* Saves the binding and starts the link wait. The first invalid field takes the focus. */
  const connect = async (): Promise<void> => {
    if (!pick) return;
    /* se, ie, ce: the serial, address, and code errors. */
    const se = pick === 'manual' && !/^[A-Z0-9]{6,20}$/.test(serial) ? t('sn_bad') : '';
    const ie = pick === 'manual' ? ipError(ip, false) : '';
    const ce = code.length === 8 || (!code && keep) ? '' : t(code ? 'code_len' : 'hp_code_need');
    setSnErr(se);
    setIpErr(ie);
    setCodeErr(ce);
    /* first: the id of the first invalid field. */
    const first = se ? 'hbSn' : ie ? 'hbIp' : ce ? 'hbCode' : '';
    if (first) {
      document.getElementById(first)?.focus();
      return;
    }
    /* p: the printer settings to save. */
    const p = pick === 'manual'
      ? { name: name.trim() || serial, serial, ip: ip.trim(), model: serial === C?.serial ? C.model : '', auto_address: false }
      : { name: pick.name, serial: pick.serial, ip: pick.ip, model: pick.model, auto_address: true };
    armed.current = serial === C?.serial || link !== 'live';
    bound.current = p.name;
    try {
      await saveCfg({ source: 'bambu', printer: { ...p, ...(code ? { access_code: code } : {}) } });
      setMsg({ text: t('pr_connecting', p.name), bad: false });
      setWait(WAIT_S);
    } catch (e) {
      setMsg({ text: (e as Error).message, bad: true });
    }
  };
  return (
    <div class="panel">
      {list.map(p => (
        <button key={p.serial} type="button" class="choice" aria-pressed={pick !== 'manual' && pick?.serial === p.serial} onClick={() => setPick(p)}>
          <Icon i={printerIc} /><span class="grow"><b>{p.name}</b><small>{modelName(p.model)} · {p.ip}</small></span>
        </button>
      ))}
      {scanning ? <div class="row"><Icon i={loaderCircle} spin /><div class="grow">{t('pr_scanning')}</div></div> : null}
      {!scanning && !list.length ? <div class="row"><div class="grow"><b>{t('pr_none_found')}</b><small>{t('pr_none_found_h')}</small></div></div> : null}
      <div class="btns"><button class="btn sm" type="button" disabled={scanning} onClick={() => void scan()}><Icon i={refreshCw} /><span>{t('scan_again')}</span></button></div>
      <button type="button" class="choice" aria-pressed={pick === 'manual'} onClick={() => setPick('manual')}>
        <Icon i={pencil} /><span class="grow">{t('pr_manual')}</span>
      </button>
      {pick
        ? (
          <>
            {pick === 'manual'
              ? (
                <>
                  <div class="field">
                    <label class="lbl" for="hbName">{t('pr_name')}</label>
                    <input id="hbName" type="text" autoComplete="off" value={name} onInput={e => setName(e.currentTarget.value)} />
                  </div>
                  <div class="field">
                    <label class="lbl" for="hbSn">{t('pr_serial')}</label>
                    <input id="hbSn" type="text" class="mono" autoComplete="off" value={sn} aria-invalid={snErr ? 'true' : undefined} aria-describedby="hbSnE"
                      onInput={e => { setSn(e.currentTarget.value); setSnErr(''); }} />
                    <small class="msg bad" id="hbSnE">{snErr}</small>
                  </div>
                  <div class="field">
                    <label class="lbl" for="hbIp">{t('pr_ip')}</label>
                    <input id="hbIp" type="text" class="mono" inputMode="decimal" autoComplete="off" value={ip} aria-invalid={ipErr ? 'true' : undefined} aria-describedby="hbIpE"
                      onInput={e => { setIp(e.currentTarget.value); setIpErr(''); }} />
                    <small class="msg bad" id="hbIpE">{ipErr}</small>
                  </div>
                </>
              )
              : null}
            <div class="field">
              <label class="lbl" for="hbCode">{t('code')}</label>
              <input id="hbCode" type="text" class="mono" maxLength={8} autoComplete="off" value={code} placeholder={keep && !code ? t('pw_keep') : ''}
                aria-invalid={codeErr ? 'true' : undefined} aria-describedby="hbCodeE hbCodeH" onInput={e => { setCode(e.currentTarget.value); setCodeErr(''); }} />
              <small class="msg bad" id="hbCodeE">{codeErr}</small>
              <small class="hint fieldhint" id="hbCodeH">{keep && !code ? `${t('code_keep_h')} ` : ''}{t('code_help')} {t('hp_bind_relay_h')}</small>
            </div>
            <div class="btns">
              <button class="btn primary" type="button" disabled={wait > 0} onClick={() => void connect()}>
                {wait ? <Icon i={loaderCircle} spin /> : null}<span>{t(wait ? 'connecting' : 'connect')}</span>
              </button>
              {wait ? <span class="hint" aria-hidden="true">{t('wait_secs', WAIT_S - wait, WAIT_S)}</span> : null}
            </div>
          </>
        )
        : null}
      {/* The status line speaks the wait start with its time limit, then the result. The counter sits outside it. */}
      <p class={`msg${msg.bad ? ' bad' : ''}`} role="status" style={{ padding: '0 16px 12px' }}>
        {msg.text}
        {wait ? <span class="vh"> {t('wait_limit', WAIT_S)}</span> : null}
      </p>
    </div>
  );
}
