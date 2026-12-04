// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Bambu printer bind form of the light and heater products: the printer search list, the picked printer or the typed details
 * with the address switch, the access code, and Connect with a 20 s wait for a live link. Owner: the light setup printer step, the
 * heater setup printer step, and the heater Printer page; only one of them shows at a time. Contract: the form state lives in this
 * module, so a typed form and a running wait survive a page change; an empty code keeps the saved code only for the saved printer
 * and only while no printer refused it and no unproven new code replaced it. */
import type { ComponentChildren, JSX } from 'preact';
import { computed, effect, signal } from '@preact/signals';
import { useEffect } from 'preact/hooks';
import { t } from '../i18n';
import { cmd, get, saveCfg } from '../api/http';
import type { FoundPrinter, PrinterScan } from '../api/types';
import { loaderCircle, pencil, printer as printerIc, refreshCw, search } from '../icons';
import { modelName } from '../lib/format';
import { cfg, heaterCfg, heaterState, st } from '../store';
import { Icon } from './Icon';
import { PrinterAddress, ipError } from './PrinterAddress';
import { toast } from './Toast';

/* The bind wait deadline in seconds: the wait reads the link once a second this many times. */
const BIND_S = 20;
/* The search results, or null before the first search. */
const found = signal<FoundPrinter[] | null>(null);
/* True while a search runs. */
const scanning = signal(false);
/* The picked search result, or null for the typed details. */
const picked = signal<FoundPrinter | null>(null);
/* True once the user picked a printer or asked for the typed details, so the form shows. */
export const bindOpen = signal(false);
/* True while a bind saves or waits for the link. */
export const bindBusy = signal(false);
/* The typed details: printer name, serial number, access code, automatic address, and address. */
const name = signal('');
const sn = signal('');
const code = signal('');
const auto = signal(true);
const ip = signal('');
/* The inline errors of the serial number, address, and access code fields. */
const snErr = signal('');
const ipErr = signal('');
const codeErr = signal('');
/* The status line of a bind before its wait ends. */
const msg = signal<{ text: string; tone: '' | 'ok' | 'bad' }>({ text: '', tone: '' });
/* The whole seconds of the running bind wait, or null outside it. */
const sec = signal<number | null>(null);
/* True after a bind wait ended without a refused code. The status line then follows the link: live, refused, or the wait result. */
const done = signal(false);
/* True after the printer refused the saved access code in a bind wait. The saved code is then the refused one, so an empty code
 * field cannot keep it. A bind wait with a new code that ends without a refusal clears it. */
const codeRefused = signal(false);
/* True after a bind saved a new access code that no live link has proven yet. The saved code then is only the typed one, so an empty
 * code field cannot keep it. A live link of the bound printer clears it. A code that was in the settings before this page session
 * counts as proven. */
const codeNew = signal(false);

/* The printer settings and state of the light or the heater product; only one family's view is set. */
const pcfg = computed(() => cfg.value ?? heaterCfg.value);
const pstate = computed(() => (st.value ?? heaterState.value)?.printer ?? null);
/* True when the saved Bambu printer has a live link: the link is live and reports the saved serial or no serial. */
export const bindLive = computed(() => {
  /* c, p: the settings and the printer state. */
  const c = pcfg.value, p = pstate.value;
  return !!c && !!p && c.source === 'bambu' && !!(c.printer.serial || c.printer.ip) && p.link === 'live' && (!p.serial || p.serial === c.printer.serial);
});
/* True when the printer refused the saved access code, in a bind wait or on the saved Bambu link. */
export const bindRefused = computed(() => codeRefused.value || (pcfg.value?.source === 'bambu' && pstate.value?.link === 'auth_failed'));

/* A live link of the bound printer outside a bind wait proves the saved access code. A bind wait sets the result itself, because an
 * old live link can last into the wait. */
effect(() => {
  if (codeNew.value && !bindBusy.value && bindLive.value) codeNew.value = false;
});

/* Searches for printers with SSDP and lists them: the search command, then one list read per second for up to 15 s. */
async function scan(): Promise<void> {
  /* j: the last list read. */
  let j: PrinterScan | null = null;
  scanning.value = true;
  found.value = null;
  try {
    await cmd('printer_scan');
    for (let i = 0; i < 15; i++) {
      await new Promise(r => setTimeout(r, 1000));
      j = await get<PrinterScan>('/api/printers');
      if (!j.busy) break;
    }
  } catch (e) {
    toast((e as Error).message);
  }
  scanning.value = false;
  found.value = j?.printers ?? [];
}

/* Closes the form and drops the search results, so the next form starts with a new search. A running bind wait keeps going. */
export function resetBind(): void {
  bindOpen.value = false;
  picked.value = null;
  found.value = null;
  code.value = '';
  msg.value = { text: '', tone: '' };
  done.value = false;
  snErr.value = ipErr.value = codeErr.value = '';
}

/* Shows a field error and returns true when there is one. The field gets the focus. */
function fieldErr(m: string, sig: typeof snErr, id: string): boolean {
  sig.value = m;
  if (m) document.getElementById(id)?.focus();
  return !!m;
}

/* Selects a search result, or the typed details for null, which start from the saved printer. The first field of the form takes
 * the focus after the next render. */
function pick(p: FoundPrinter | null): void {
  /* c: the saved settings. */
  const c = pcfg.peek();
  picked.value = p;
  bindOpen.value = true;
  msg.value = { text: '', tone: '' };
  done.value = false;
  codeErr.value = '';
  if (p) {
    code.value = '';
  } else if (c) {
    name.value = c.printer.name;
    sn.value = c.printer.serial;
    auto.value = c.printer.auto_address;
    ip.value = c.printer.auto_address ? '' : c.printer.ip;
    ipErr.value = '';
  }
  requestAnimationFrame(() => document.getElementById(p ? 'bCode' : 'bName')?.focus());
}

/* Saves the binding and waits for the link. The first invalid field takes the focus. After the wait the focus moves to nextId on a
 * live link, else back to Connect. */
async function connect(nextId: string | undefined, onLive: (() => void) | undefined): Promise<void> {
  /* c: the saved settings; pk: the picked printer; typed: the access code as typed; p: the printer settings to save. */
  const c = pcfg.peek();
  if (!c) return;
  const pk = picked.peek();
  const typed = code.value.trim();
  let p: { name: string; serial: string; ip: string; model: string; auto_address: boolean; access_code?: string };
  if (!pk) {
    /* s: the serial number. */
    const s = sn.value.trim().toUpperCase();
    if (fieldErr(/^[A-Z0-9]{6,20}$/.test(s) ? '' : t('sn_bad'), snErr, 'bSn')) return;
    if (fieldErr(ipError(ip.value, auto.value), ipErr, 'bIp')) return;
    p = { name: name.value.trim() || s, serial: s, ip: auto.value ? '' : ip.value.trim(), model: s === c.printer.serial ? c.printer.model : '', auto_address: auto.value };
  } else {
    p = { name: pk.name || pk.serial, serial: pk.serial, ip: pk.ip, model: pk.model || '', auto_address: true };
  }
  /* keep: the saved code stays for the same printer, unless the printer refused it or it is an unproven new code. */
  const keep = !typed && !bindRefused.peek() && !codeNew.peek() && c.printer.access_code_set && p.serial === c.printer.serial;
  if (!keep && fieldErr(typed.length === 8 ? '' : t(typed ? 'code_len' : 'code_need'), codeErr, 'bCode')) return;
  codeErr.value = '';
  if (typed) p.access_code = typed;
  bindBusy.value = true;
  done.value = false;
  /* codeNew0: the proof flag before this bind. A typed code sets it before the save, so the settings reload of the save shows no
   * keep hint for the unproven code, and a failed save restores it. */
  const codeNew0 = codeNew.peek();
  if (typed) codeNew.value = true;
  /* armed: a live link with no serial counts only after the link was not live at or since the save start, or when the save keeps
   * the saved printer, because the old link can still show for a moment. */
  let armed = p.serial === c.printer.serial || pstate.peek()?.link !== 'live';
  try {
    await saveCfg({ source: 'bambu', printer: p });
  } catch (e) {
    bindBusy.value = false;
    codeNew.value = codeNew0;
    msg.value = { text: (e as Error).message, tone: 'bad' };
    return;
  }
  msg.value = { text: t('pr_connecting', p.name), tone: '' };
  /* r: the result of the wait: "live", "auth", or "" after the timeout. */
  let r = '';
  sec.value = 0;
  for (let i = 0; i < BIND_S && !r; i++) {
    await new Promise(res => setTimeout(res, 1000));
    sec.value = i + 1;
    /* l: the printer state now. */
    const l = pstate.peek();
    if (l?.link !== 'live') armed = true;
    if (l?.link === 'auth_failed') r = 'auth';
    else if (l?.link === 'live' && (l.serial === p.serial || (!l.serial && armed))) r = 'live';
  }
  sec.value = null;
  bindBusy.value = false;
  if (r === 'auth') {
    msg.value = { text: '', tone: '' };
    codeRefused.value = true;
    /* The disabled Connect button lost the focus, so the code field takes it with the error. */
    fieldErr(t('code_refused'), codeErr, 'bCode');
    return;
  }
  /* A live link proves the saved code, and a new code that the wait did not refuse is no longer the refused one. */
  if (r === 'live' || typed) codeRefused.value = false;
  if (r === 'live') codeNew.value = false;
  /* The status line follows the link from now on. */
  msg.value = { text: '', tone: '' };
  done.value = true;
  if (r === 'live') onLive?.();
  /* The disabled Connect button lost the focus. After the next render it moves to nextId on a live link, else back to Connect. */
  requestAnimationFrame(() => document.getElementById(r === 'live' && nextId ? nextId : 'bindGo')?.focus());
}

/* The bind form. primary: Connect is the primary action; nextId: the control that takes the focus after a live link; onLive: called
 * when a bind wait ends with a live link; codeHint: a sentence that follows the access code help; help: the hints of the page that
 * go with a refusal, shown under the code field while it shows the refusal, else under the status line. */
export function PrinterBind({ primary = true, nextId, onLive, codeHint, help }: {
  primary?: boolean;
  nextId?: string;
  onLive?: () => void;
  codeHint?: string;
  help?: ComponentChildren;
}): JSX.Element | null {
  /* Searches once when the form first shows, and again after resetBind. */
  useEffect(() => {
    if (found.value === null && !scanning.value) void scan();
  }, []);
  /* c: the saved settings. */
  const c = pcfg.value;
  if (!c) return null;
  /* refused: the printer refused the saved code; pk: the picked printer. */
  const refused = bindRefused.value;
  const pk = picked.value;
  /* codeKeep: the form targets the saved printer, whose saved code is proven and not refused, so an empty code field keeps it. */
  const codeKeep = !refused && !codeNew.value && c.printer.access_code_set && (pk ? pk.serial : sn.value.trim().toUpperCase()) === c.printer.serial;
  /* line: the status line. After a bind it follows the link, so a wait result turns into the live or refused result later. */
  const line = done.value && !bindBusy.value
    ? (bindLive.value ? { text: t('pr_ok', c.printer.name || c.printer.serial), tone: 'ok' as const }
      : pstate.value?.link === 'auth_failed' ? { text: t('code_refused'), tone: 'bad' as const }
        : { text: t('pr_wait'), tone: '' as const })
    : msg.value;
  /* helpAtCode: the code error shows the refusal, so the page hints sit under the code field. */
  const helpAtCode = refused && !!codeErr.value;
  /* list: the search results. */
  const list = found.value ?? [];
  return (
    <>
      <div class="panel" id="found">
        {scanning.value
          ? <div class="row"><Icon i={loaderCircle} spin /><span class="grow">{t('pr_scanning')}<small>{t('pr_scanning_h')}</small></span></div>
          : (
            <>
              {list.length === 0
                ? <div class="row"><Icon i={search} /><span class="grow">{t('pr_none_found')}<small>{t('pr_none_found_h')}</small></span></div>
                : null}
              {list.map((p, i) => (
                <button key={i} type="button" class="choice" aria-pressed={pk === p} onClick={() => pick(p)}>
                  <Icon i={printerIc} />
                  {/* The model shows by its product name, such as P1S, not the reported code. */}
                  <span class="grow"><b>{p.name || p.serial}</b><small class="mono">{[modelName(p.model), p.ip, p.serial].filter(Boolean).join(' · ')}</small></span>
                </button>
              ))}
              <button type="button" class="choice" aria-pressed={bindOpen.value && !pk} onClick={() => pick(null)}>
                <Icon i={pencil} /><span class="grow">{t('pr_manual')}</span>
              </button>
              <button type="button" class="choice" onClick={() => void scan()}>
                <Icon i={refreshCw} /><span class="grow">{t('scan_again')}</span>
              </button>
            </>
          )}
      </div>
      <form
        class="panel"
        id="bindForm"
        style={{ 'margin-top': '12px' }}
        noValidate
        hidden={!bindOpen.value}
        onSubmit={e => {
          e.preventDefault();
          void connect(nextId, onLive);
        }}
      >
        {pk
          ? (
            <div class="row" id="bPicked">
              <Icon i={printerIc} />
              {/* The model shows by its product name, as in the search list. */}
              <div class="grow"><b>{pk.name || pk.serial}</b><small class="mono">{[modelName(pk.model), pk.ip].filter(Boolean).join(' · ')}</small></div>
            </div>
          )
          : (
            <div id="manual">
              <div class="field">
                <label class="lbl" for="bName">{t('pr_name')}</label>
                <input type="text" id="bName" autoComplete="off" maxLength={40} value={name.value} onInput={e => (name.value = e.currentTarget.value)} />
              </div>
              {/* Each label element holds only the field name; the hints and errors sit outside it and describe the field. */}
              <div class="field topline">
                <label class="lbl" for="bSn">{t('pr_serial')}</label>
                <input
                  type="text"
                  id="bSn"
                  class="mono"
                  autoComplete="off"
                  maxLength={20}
                  placeholder={t('pr_serial_ph')}
                  aria-describedby="bSnE"
                  aria-invalid={snErr.value ? 'true' : undefined}
                  value={sn.value}
                  onInput={e => {
                    sn.value = e.currentTarget.value;
                    snErr.value = '';
                  }}
                />
                <small class="msg bad" id="bSnE" role="alert">{snErr.value}</small>
              </div>
              <PrinterAddress
                id="b"
                auto={auto.value}
                onAuto={v => {
                  auto.value = v;
                  ipErr.value = '';
                }}
                ip={ip.value}
                onIp={v => {
                  ip.value = v;
                  ipErr.value = '';
                }}
                error={ipErr.value}
              />
            </div>
          )}
        <div class="field topline">
          <label class="lbl" for="bCode">{t('code')}</label>
          <input
            type="text"
            id="bCode"
            class="mono"
            maxLength={8}
            autoComplete="off"
            placeholder={codeKeep ? t('pw_keep') : t('code_ph')}
            aria-describedby={codeKeep ? 'codeHelp codeKeep codeErr' : 'codeHelp codeErr'}
            aria-invalid={codeErr.value ? 'true' : undefined}
            value={code.value}
            onInput={e => {
              code.value = e.currentTarget.value;
              /* A typed code clears a length error. A refusal stays until the next Connect, because it states what the printer answered. */
              if (!codeRefused.value) codeErr.value = '';
            }}
          />
          <small class="hint" id="codeHelp" style={{ 'margin-top': '6px' }}>{t('code_help')}{codeHint ? ` ${codeHint}` : ''}</small>
          {/* The short Saved placeholder needs this hint, which tells that an empty field keeps the saved access code. */}
          {codeKeep ? <small class="hint" id="codeKeep">{t('code_keep_h')}</small> : null}
          <small id="codeErr" class="msg bad" role="alert">{codeErr.value}</small>
        </div>
        {helpAtCode ? help : null}
        <div class="btns">
          <button class={`btn${primary ? ' primary' : ''}`} type="submit" id="bindGo" disabled={bindBusy.value}>
            {bindBusy.value ? <Icon i={loaderCircle} spin /> : null}
            <span>{bindBusy.value ? t('connecting') : t('connect')}</span>
          </button>
          {/* The status region speaks the wait start with its time limit, then the result. The counter sits outside it. */}
          <span class={`msg${line.tone ? ' ' + line.tone : ''}`} id="bindMsg" role="status">
            {line.text}
            {sec.value !== null ? <span class="vh"> {t('wait_limit', BIND_S)}</span> : null}
          </span>
          {sec.value !== null ? <span class="msg secs" id="bindSecs" aria-hidden="true">{t('wait_secs', sec.value, BIND_S)}</span> : null}
        </div>
        {helpAtCode ? null : help}
      </form>
    </>
  );
}
