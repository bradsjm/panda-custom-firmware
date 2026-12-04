// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Wi-Fi picker: scan list, manual name, password, and join status. Shared by setup step 2 and Device. */
import type { JSX } from 'preact';
import { signal, type Signal } from '@preact/signals';
import { useEffect, useLayoutEffect, useState } from 'preact/hooks';
import { t } from '../i18n';
import { deviceCfg as cfg, deviceState as st } from '../store';
import { cmd, get, saveCfg } from '../api/http';
import {
  circleAlert, circleCheck, loaderCircle, lock, pencil, refreshCw, wifi, wifiOff,
} from '../icons';
import type { WifiNet, WifiScan } from '../api/types';
import { wifiErrText } from '../lib/fwError';
import { toast } from './Toast';
import { Icon } from './Icon';
import { Checks } from './Note';
import { PasswordInput } from './PasswordInput';
import { SigBars } from './SigBars';
import { RM } from '../lib/fx';

/* A picker id: Device or setup. */
type PickerKey = 'dev' | 'su';

/* One network choice: its SSID, whether it needs a password, and whether it is typed by hand. */
interface PickedNet {
  ssid: string;
  secure: boolean;
  other?: boolean;
}

/* One Wi-Fi picker instance: its scan list, join form, and join tracking. */
interface Picker {
  nets: WifiNet[] | null;
  scanning: boolean;
  net: PickedNet | null;
  open: boolean;
  ssid: string;
  pass: string;
  ssidErr: string;
  passErr: string;
  saving: boolean;
  pressed: string;
  at: number;
  old: number | null;
  lost: boolean;
  cleared: boolean;
  err0: string;
  focus: number;
  /* True after a failed join reopened the form, so the focus goes to the password field. */
  retry: boolean;
  /* The What to check list under the password error of a failed join: wrong for a refused password, join for another join error,
   * or an empty string when the error is a form check or no error shows. */
  chk: 'wrong' | 'join' | '';
  /* Counts the join starts. Each new count moves the focus to the wait note, because the join form with the focused Join button hides. */
  waitFocus: number;
}

/* Returns a picker in its first state, with no failed join. */
const fresh = (): Picker => ({
  nets: null, scanning: false, net: null, open: false, ssid: '', pass: '',
  ssidErr: '', passErr: '', saving: false, pressed: '', at: 0, old: null, lost: false, cleared: false, err0: '', focus: 0, retry: false, chk: '', waitFocus: 0,
});

/* The join deadline in seconds. The wait note counts up to it, and the timeout note shows when it passes. */
const JOIN_S = 20;

/* The state of each picker, keyed by the picker id. */
const pickers: Record<PickerKey, Signal<Picker>> = { dev: signal(fresh()), su: signal(fresh()) };
/* The SSID that each picker joins, or an empty string. */
export const joiningSsid: Record<PickerKey, Signal<string>> = { dev: signal(''), su: signal('') };

/* Returns true while the join form of a picker shows, so a page can lower the weight of its own primary button. */
export const joinFormOpen = (id: PickerKey): boolean => pickers[id].value.open;

/* Returns the element id prefix of a picker. */
const prefix = (id: PickerKey): string => (id === 'dev' ? 'dv' : 'su');

/* Applies a change to one picker. */
function change(id: PickerKey, patch: Partial<Picker>): void {
  pickers[id].value = { ...pickers[id].value, ...patch };
}

/* True when a join reached the picked network on a new link. joining: the SSID of the join; picker: the picker state. */
function joinOk(joining: string, picker: Picker): boolean {
  /* s: the state document. */
  const s = st.peek();
  return !!joining && !!s && s.wifi.connected && s.wifi.ssid === joining && !!s.wifi.ip && s.wifi.since_s != null && s.wifi.since_s !== picker.old;
}

/* True while a picker holds state worth keeping across a remount: a join that has not reached its network yet, or a shown join
 * form. A finished join or an idle list is not kept, so the next mount starts fresh with a new scan. */
export function pickerBusy(id: PickerKey): boolean {
  /* picker: the current state; joining: the SSID that the picker joins. */
  const picker = pickers[id].peek();
  const joining = joiningSsid[id].peek();
  return picker.open || (!!joining && !joinOk(joining, picker));
}

/* Resets one picker to its first state. */
function reset(id: PickerKey): void {
  pickers[id].value = fresh();
  joiningSsid[id].value = '';
}

/* Waits for the given milliseconds. */
const wait = (ms: number): Promise<void> => new Promise(r => setTimeout(r, ms));

/* Starts a Wi-Fi scan and lists the results when it ends. */
async function scanNets(id: PickerKey): Promise<void> {
  if (pickers[id].value.scanning) return;
  change(id, { scanning: true, nets: null, pressed: '' });
  /* scan: the scan answer, kept in an object because the poll fills it from a closure; over: true once the 15 s scan deadline passed. */
  const scan = { last: null as WifiScan | null };
  let over = false;
  /* run: sends the scan command, then polls until the scan ends or the deadline passes. */
  const run = async (): Promise<void> => {
    await cmd('wifi_scan');
    while (!over) {
      await wait(1200);
      /* r: the scan answer. */
      const r = await get<WifiScan>('/api/wifi/scan');
      if (over) return;
      scan.last = r;
      if (!r.busy) return;
    }
  };
  /* job: the running scan; its late errors are ignored once the deadline has passed. */
  const job = run();
  job.catch(() => {
    /* reported by the race below, or too late to matter */
  });
  try {
    await Promise.race([job, wait(15000)]);
  } catch (e) {
    toast((e as Error).message);
  }
  over = true;
  /* seen: SSIDs already listed; nets: unique named networks, strongest first. */
  const seen = new Set<string>();
  const nets = (scan.last?.networks ?? []).filter(n => {
    if (!n.ssid || seen.has(n.ssid)) return false;
    seen.add(n.ssid);
    return true;
  }).sort((a, b) => b.rssi - a.rssi);
  change(id, { scanning: false, nets });
}

/* Returns the password error and its What to check list for a firmware Wi-Fi error. */
function joinErr(err: string): { passErr: string; chk: 'wrong' | 'join' } {
  /* wrong: the network refused the password. */
  const wrong = err === 'Wrong password';
  return { passErr: wrong ? t('wifi_pass_wrong') : t('wifi_join_err', wifiErrText(err)), chk: wrong ? 'wrong' : 'join' };
}

/* Returns the What to check items of a join error: the password checks for a refused password, else the router checks. */
function chkItems(chk: 'wrong' | 'join'): string[] {
  return chk === 'wrong' ? [t('chk_wifi_band'), t('chk_wifi_pass')] : [t('chk_wifi_band'), t('chk_wifi_router')];
}

/* Returns the join error that the device reports for the saved network, or an empty string when that network has no error. */
function savedNetErr(ssid: string | undefined): string {
  /* s, c: the state and settings documents. */
  const s = st.value;
  const c = cfg.value;
  return !!ssid && !!s && !!c && !s.wifi.connected && ssid === c.wifi.ssid ? s.wifi.error : '';
}

/* Shows an empty join form for the picked network, with the device's join error when the picked network is the saved one. */
function pickNet(id: PickerKey): void {
  /* picker: the current state; err: the saved network's join error of a secure network; bad: its error and checks, or null. */
  const picker = pickers[id].value;
  if (!picker.net) return;
  const err = picker.net.secure ? savedNetErr(picker.net.ssid) : '';
  const bad = err ? joinErr(err) : null;
  change(id, {
    open: true, ssid: '', pass: '', ssidErr: '', passErr: bad?.passErr ?? '', chk: bad?.chk ?? '', focus: picker.focus + 1, retry: false,
  });
}

/* Checks the join form and saves the Wi-Fi settings. The join box then follows the live Wi-Fi state. */
async function joinNet(id: PickerKey): Promise<void> {
  /* picker: the current state; n: the picked network; p: the element id prefix. */
  const picker = pickers[id].value;
  const n = picker.net;
  const p = prefix(id);
  if (!n) return;
  /* ssid and pass: the entered values; keep: the stored password stays. */
  const ssid = n.other ? picker.ssid.trim() : n.ssid;
  const pass = picker.pass;
  /* c: the settings document. After a failed join, or while the device reports a wrong password for the saved network, the saved
   * password is the one that failed, so an empty field cannot keep it. */
  const c = cfg.value;
  const keep = !pass && !picker.retry && !!c && c.wifi.password_set && ssid === c.wifi.ssid && savedNetErr(ssid) !== 'Wrong password';
  change(id, { ssidErr: ssid ? '' : t('wifi_name_need') });
  if (!ssid) {
    document.getElementById(`${p}Ssid`)?.focus();
    return;
  }
  if (n.secure && !n.other && !pass && !keep) {
    change(id, { passErr: t('wifi_pass_need'), chk: '' });
    document.getElementById(`${p}Pass`)?.focus();
    return;
  }
  if (pass && (pass.length < 8 || pass.length > 63)) {
    change(id, { passErr: t('wifi_pass_len'), chk: '' });
    document.getElementById(`${p}Pass`)?.focus();
    return;
  }
  change(id, { passErr: '', chk: '' });
  /* w: the wifi settings to save; old: start time of the link before the save. */
  const w: { ssid: string; password?: string } = { ssid };
  const old = st.value && st.value.wifi.connected ? st.value.wifi.since_s : null;
  if (pass) w.password = pass;
  change(id, { saving: true });
  joiningSsid[id].value = ssid;
  /* The 20 s join deadline starts now, and the join box shows at once. An error from before the save must not count.
   * The form hides with the focused Join button, so the wait note takes the focus. */
  change(id, {
    at: Date.now(), old, lost: false, cleared: false, err0: st.value && !st.value.wifi.connected ? st.value.wifi.error : '', open: false,
    waitFocus: pickers[id].value.waitFocus + 1,
  });
  try {
    /* r: the save answer; changed: true when the device took new Wi-Fi settings and rejoins by itself. */
    const r = await saveCfg({ wifi: w });
    const changed = (r.changed || []).includes('wifi');
    /* An unchanged save does not rejoin, so a link that exists counts as the join. Without a link, ask for one attempt. */
    change(id, { old: changed ? old : null });
    if (!changed && !(st.value && st.value.wifi.connected)) {
      cmd('wifi_retry').catch(() => {
        /* the deadline shows the result */
      });
    }
  } catch (e) {
    change(id, { lost: true });
    toast((e as Error).message); /* The save may or may not have arrived. */
  }
  change(id, { saving: false });
}

/* Clears the join result and reopens the join form with the typed network name and password. */
function rejoin(id: PickerKey): void {
  /* picker: the current state. */
  const picker = pickers[id].value;
  joiningSsid[id].value = '';
  if (!picker.net) return;
  change(id, { open: true, ssidErr: '', passErr: '', chk: '', focus: picker.focus + 1, retry: false });
}

/* Clears a successful join result and shows the network list again with no network picked, so the user can pick another network.
 * The Change network button disappears with the result, so the focus moves to the first row of the list. */
function pickOther(id: PickerKey): void {
  joiningSsid[id].value = '';
  change(id, { open: false, pressed: '', ssidErr: '', passErr: '', chk: '', retry: false });
  requestAnimationFrame(() => (document.querySelector(`#${prefix(id)}Nets .choice`) as HTMLElement | null)?.focus());
}

/* Reopens the join form after a failed join with the typed name and password kept. The error shows under the password field.
 * The What to check list follows the error. err: the firmware Wi-Fi error text, such as "Wrong password" or "Network not found". */
function failJoin(id: PickerKey, err: string): void {
  /* picker: the current state; view: the password error and its What to check list. */
  const picker = pickers[id].value;
  const view = joinErr(err);
  joiningSsid[id].value = '';
  change(id, {
    open: true, retry: true, ssidErr: '', focus: picker.focus + 1, chk: view.chk, passErr: view.passErr,
  });
}

/* A Wi-Fi picker: scan list, manual name, password, and the join status.
 * onJoined: runs once when a join reaches the picked network, so the page can move the focus to its next action. */
export function WifiPicker({ id, onJoined }: { id: PickerKey; onJoined?: () => void }): JSX.Element {
  /* p: the element id prefix; picker: the current state; joining: the SSID that the picker joins. */
  const p = prefix(id);
  const picker = pickers[id].value;
  const joining = joiningSsid[id].value;
  /* c, s: the settings and state documents. */
  const c = cfg.value;
  const s = st.value;
  /* tick: rerenders once a second while a join runs, for the deadline notes; the value itself is unused. */
  const [, setTick] = useState(0);
  useLayoutEffect(() => {
    /* The Device picker that mounts again while a join runs or its join form shows, as after a page change, keeps its state: the
     * wait and the typed form. Otherwise, and always in setup, where a step change mounts it again, it starts fresh with a new scan. */
    if (id === 'dev' && pickerBusy(id)) return;
    reset(id);
    void scanNets(id).then(() => {
      /* The setup picker opens the saved network with a password field when the device reports a join error for it, so the error
       * shows under that field without a tap. The Device picker keeps its list on mount. */
      if (id !== 'su') return;
      /* ssid: the saved network name; saved: its scan row with a password field, or undefined when the scan does not list it or the
       * network is open. Without that row the restored-failure note above the list shows the error. */
      const ssid = cfg.value?.wifi.ssid;
      const saved = !savedNetErr(ssid) ? undefined : (pickers[id].value.nets ?? []).find(n => n.ssid === ssid && n.secure);
      if (!saved) return;
      change(id, { pressed: `net:${saved.ssid}`, net: { ssid: saved.ssid, secure: saved.secure } });
      pickNet(id);
    });
  }, []);
  useEffect(() => {
    if (!joining) return;
    /* h: the 1 s join tick. */
    const h = setInterval(() => setTick(n => n + 1), 1000);
    return () => clearInterval(h);
  }, [joining]);
  useEffect(() => {
    if (!joining || !s || s.wifi.error) return;
    change(id, { cleared: true });
  }, [s?.wifi.error, joining]);
  useEffect(() => {
    if (!picker.focus) return;
    /* el: the field that receives the focus after a pick, or the password field after a failed join. */
    const el = document.getElementById(picker.retry && picker.net?.secure ? `${p}Pass` : picker.net?.other ? `${p}Ssid` : picker.net?.secure ? `${p}Pass` : `${p}Go`);
    el?.focus();
  }, [picker.focus]);
  /* Moves the focus to the wait note when a join starts and scrolls it into view, so the focus does not fall to the page body while
   * the form is hidden. The scroll is instant with reduced motion. */
  useEffect(() => {
    if (!picker.waitFocus) return;
    requestAnimationFrame(() => {
      /* note: the join wait note, which takes tabindex -1. */
      const note = document.getElementById(`${p}Wait`);
      if (!note) return;
      note.focus({ preventScroll: true });
      note.scrollIntoView({ block: 'nearest', behavior: RM.matches ? 'instant' : 'smooth' });
    });
  }, [picker.waitFocus]);
  /* ok: the join reached the picked network on a new link; failed: the device reported a join error that belongs to this join.
   * An error from before the save does not count until it clears or changes. */
  const ok = !!s && joinOk(joining, picker);
  const failed = !!joining && !!s && !ok && !!s.wifi.error && Date.now() - picker.at >= 2000 && (picker.cleared || s.wifi.error !== picker.err0);
  /* retryable: the picked network has a password field, so a failed join reopens the form with the error under that field. */
  const retryable = !!picker.net?.secure;
  useEffect(() => {
    if (failed && retryable && s) failJoin(id, s.wifi.error);
  }, [failed]);
  /* Tells the page once when the join succeeds. */
  useEffect(() => {
    if (ok) onJoined?.();
  }, [ok]);
  /* collapsed: the setup picker hides the network list after a successful join, so only the joined network result shows above Next. */
  const collapsed = id === 'su' && ok;
  /* keep: the picked network has a saved password, so an empty field keeps it. After a failed join, or while the device reports a
   * wrong password for the saved network, the field shows no keep hint. placeholder: the password hint for the picked network. */
  const keep = !picker.retry && savedNetErr(picker.net?.ssid) !== 'Wrong password' && !picker.net?.other && !!c && c.wifi.password_set
    && picker.net?.ssid === c.wifi.ssid;
  const placeholder = picker.net?.other ? t('wifi_pass_open') : keep ? t('pw_keep') : '';
  /* status: the join progress note, or null. */
  const status = (() => {
    if (!joining || !c || !s) return null;
    /* W: the Wi-Fi state; age: milliseconds since the save. */
    const W = s.wifi;
    const age = Date.now() - picker.at;
    /* host: the mDNS link; ap: the numeric hotspot address; the join hint tells the user to stay on the hotspot and use it. */
    const host = `http://${c.device.hostname}.local/`;
    const ap = W.ap_ip ? `http://${W.ap_ip}/` : host;
    /* p2: the setup hint split at its {0} placeholder, so the host name shows as a link like the numeric address. */
    const p2 = t('joining_p2', '\u0000').split('\u0000');
    /* again: the button that reopens the network list. */
    const again = (
      <div class="btns">
        <button class="btn sm" type="button" data-rejoin={p} onClick={() => rejoin(id)}>{t('wifi_again')}</button>
      </div>
    );
    if (ok) {
      /* Every join box note takes tabindex -1: Preact reuses the note element when the wait note turns into a result, so the focus stays on it. */
      return (
        <div class="note ok" role="status" tabIndex={-1}>
          <Icon i={circleCheck} />
          <div>
            <p><b>{t('join_ok', joining)}</b></p>
            <p>
              {t('join_ok_p')} <a class="mono" href={`http://${W.ip}/`}>{`http://${W.ip}/`}</a> · <a class="mono" href={host}>{host}</a>
            </p>
            {id === 'su' ? <p>{t('join_ok_p2')}</p> : null}
            {/* The setup picker hides the network list after the join, so its result offers the way back to the list. */}
            {id === 'su'
              ? (
                <div class="btns">
                  <button class="btn sm" type="button" data-other-net={p} onClick={() => pickOther(id)}>{t('wifi_change')}</button>
                </div>
              )
              : null}
          </div>
        </div>
      );
    }
    /* A failed join of a network with a password reopens the form, which shows the error inline, so no note shows. */
    if (failed && retryable) return null;
    if (failed) {
      /* A network without a password has no form to reopen, so this note shows the error, the action, then the checks that apply. */
      return (
        <div class="note bad" role="alert" tabIndex={-1}>
          <Icon i={circleAlert} />
          <div>
            <p><b>{t('join_bad', joining)}</b></p><p>{wifiErrText(W.error)}</p>
            {again}
            <Checks items={[t('chk_wifi_band'), t('chk_wifi_router')]} />
          </div>
        </div>
      );
    }
    if (picker.lost) {
      return (
        <div class="note bad" role="alert" tabIndex={-1}>
          <Icon i={circleAlert} />
          <div><p><b>{t('join_lost', joining)}</b></p><p>{t('join_lost_p')}</p>{again}</div>
        </div>
      );
    }
    if (age >= JOIN_S * 1000) {
      /* The timeout note names the action, and the collapsed checks after it list the documented causes. */
      return (
        <div class="note bad" role="alert" tabIndex={-1}>
          <Icon i={circleAlert} />
          <div>
            <p><b>{t('join_slow', joining)}</b></p><p>{t('join_slow_p')}</p>
            {again}
            <Checks items={[t('chk_wifi_band'), t('chk_wifi_pass'), t('chk_wifi_router')]} />
          </div>
        </div>
      );
    }
    /* secs: the whole seconds since the save, at most the deadline. The 1 s join tick rerenders the note. */
    const secs = Math.min(JOIN_S, Math.floor(age / 1000));
    /* The wait note takes the focus when the join starts (see the waitFocus effect). The counter is aria-hidden, so the status
     * region speaks only the start and the result; the hidden time limit after it is static and speaks once with the start. */
    return (
      <div class="note info" role="status" id={`${p}Wait`} tabIndex={-1}>
        <Icon i={loaderCircle} spin />
        <div>
          <p>
            <b>{t('joining', joining)}</b> <span class="secs" id={`${p}Secs`} aria-hidden="true">{t('wait_secs', secs, JOIN_S)}</span>
            {/* The leading space separates the hidden time limit from the title for screen readers. */}
            <span class="vh"> {t('wait_limit', JOIN_S)}</span>
          </p>
          <p>{t('joining_p')} <a class="mono" href={ap}>{ap}</a></p>
          {id === 'su' ? <p>{p2[0]}<a class="mono" href={host}>{host}</a>{p2[1] ?? ''}</p> : null}
        </div>
      </div>
    );
  })();
  /* restored: the saved network's join error that the setup picker shows above the list after the scan, while no join runs and no
   * form is open, as after a reload when the scan does not list the saved network or the network has no password field. During the
   * scan it stays hidden, because the scan result can open the saved network's form with the error under its password field. */
  const restored = id === 'su' && picker.nets !== null && !joining && !picker.open ? savedNetErr(c?.wifi.ssid) : '';
  return (
    <>
      {restored
        ? (
          <div class="note bad" role="alert" style={{ 'margin-bottom': '12px' }}>
            <Icon i={circleAlert} />
            <div>
              <p><b>{t('join_bad', c!.wifi.ssid)}</b></p><p>{wifiErrText(restored)}</p>
              <Checks items={chkItems(joinErr(restored).chk)} />
            </div>
          </div>
        )
        : null}
      <div class="panel" id={`${p}Nets`} hidden={collapsed}>
        {picker.nets === null
          ? <div class="row"><Icon i={loaderCircle} spin /><span class="grow">{t('wifi_scanning')}</span></div>
          : (
            <>
              {(picker.nets ?? []).length === 0
                ? <div class="row"><Icon i={wifiOff} /><span class="grow">{t('wifi_none_found')}</span></div>
                : null}
              {(picker.nets ?? []).map(n => (
                <button
                  key={n.ssid}
                  type="button"
                  class="choice"
                  data-net={n.ssid}
                  data-secure={n.secure ? 1 : 0}
                  aria-pressed={picker.pressed === `net:${n.ssid}`}
                  onClick={() => {
                    change(id, { pressed: `net:${n.ssid}`, net: { ssid: n.ssid, secure: n.secure } });
                    pickNet(id);
                  }}
                >
                  {/* The signal bars lead the row in the icon slot, so no Wi-Fi icon repeats them. The lock marks a network with a password. */}
                  <SigBars rssi={n.rssi} />
                  <span class="grow"><b>{n.ssid}</b></span>
                  {n.secure ? <span aria-label={t('secure')} role="img"><Icon i={lock} /></span> : null}
                </button>
              ))}
              <button
                type="button"
                class="choice"
                data-other=""
                aria-pressed={picker.pressed === 'other'}
                onClick={() => {
                  change(id, { pressed: 'other', net: { ssid: '', secure: true, other: true } });
                  pickNet(id);
                }}
              >
                <Icon i={pencil} /><span class="grow">{t('wifi_other')}</span>
              </button>
              <button type="button" class="choice" data-rescan="" onClick={() => { void scanNets(id); }}>
                <Icon i={refreshCw} /><span class="grow">{t('scan_again')}</span>
              </button>
            </>
          )}
      </div>
      <form
        class="panel"
        id={`${p}Join`}
        style={{ 'margin-top': '12px' }}
        noValidate
        hidden={!picker.open}
        onSubmit={e => {
          e.preventDefault();
          void joinNet(id);
        }}
      >
        <label class="field" id={`${p}SsidF`} hidden={picker.net !== null && !picker.net.other}>
          <span>{t('wifi_name')}</span>
          <input
            type="text"
            id={`${p}Ssid`}
            autoComplete="off"
            maxLength={32}
            aria-describedby={`${p}SsidE`}
            aria-invalid={picker.ssidErr ? 'true' : undefined}
            value={picker.ssid}
            onInput={e => change(id, { ssid: e.currentTarget.value })}
          />
          <small class="msg bad" id={`${p}SsidE`} role="alert">{picker.ssidErr}</small>
        </label>
        {/* The label holds only the field name, so the eye button and the hints sit outside it and a tap on them does not focus the input. */}
        <div class="field" id={`${p}PassF`} style={{ 'border-top': '1px solid var(--line)' }} hidden={picker.net !== null && !picker.net.secure}>
          <label class="lbl" for={`${p}Pass`}>{t('wifi_pass')} <b id={`${p}Name`}>{picker.net?.ssid}</b></label>
          <PasswordInput
            id={`${p}Pass`}
            value={picker.pass}
            onInput={v => change(id, { pass: v })}
            placeholder={placeholder}
            autocomplete="current-password"
            describedBy={keep ? `${p}PassH ${p}PassE` : `${p}PassE`}
            invalid={!!picker.passErr}
          />
          {/* The short Saved placeholder needs this hint, which tells that an empty field keeps the saved password. */}
          {keep ? <small class="hint" id={`${p}PassH`} style={{ 'margin-top': '6px' }}>{t('pw_keep_h')}</small> : null}
          <small class="msg bad" id={`${p}PassE`} role="alert">{picker.passErr}</small>
        </div>
        {/* A failed join lists the checks that apply to its error under the password field, before the Join button. */}
        {picker.chk && picker.passErr
          ? <Checks items={chkItems(picker.chk)} />
          : null}
        <div class="btns" style={{ 'border-top': '1px solid var(--line)' }}>
          <button class="btn primary" type="submit" id={`${p}Go`} disabled={picker.saving}>
            {picker.saving ? <><Icon i={loaderCircle} spin /><span>{t('saving')}</span></> : <><Icon i={wifi} /><span>{t('join')}</span></>}
          </button>
        </div>
      </form>
      <div class="joinbox" id={`${p}Box`}>{status}</div>
    </>
  );
}
