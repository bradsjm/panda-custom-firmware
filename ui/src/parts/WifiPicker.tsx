/* The Wi-Fi picker: scan list, manual name, password, and join status. Shared by setup step 2 and Device. */
import type { JSX } from 'preact';
import { signal, type Signal } from '@preact/signals';
import { useEffect, useLayoutEffect, useState } from 'preact/hooks';
import { t } from '../i18n';
import { cfg, st } from '../store';
import { cmd, get, loadCfg, post } from '../api/http';
import {
  circleAlert, circleCheck, loaderCircle, lock, pencil, refreshCw, wifi, wifiOff,
} from '../icons';
import type { SaveAnswer, WifiNet, WifiScan } from '../api/types';
import { toast } from './Toast';
import { Icon } from './Icon';
import { PasswordInput } from './PasswordInput';
import { SigBars } from './SigBars';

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
}

/* Returns a picker in its first state. */
const fresh = (): Picker => ({
  nets: null, scanning: false, net: null, open: false, ssid: '', pass: '',
  ssidErr: '', passErr: '', saving: false, pressed: '', at: 0, old: null, lost: false, cleared: false, err0: '', focus: 0,
});

/* The state of each picker, keyed by the picker id. */
const pickers: Record<PickerKey, Signal<Picker>> = { dev: signal(fresh()), su: signal(fresh()) };
/* The SSID that each picker joins, or an empty string. */
export const joiningSsid: Record<PickerKey, Signal<string>> = { dev: signal(''), su: signal('') };

/* Returns the element id prefix of a picker. */
const prefix = (id: PickerKey): string => (id === 'dev' ? 'dv' : 'su');

/* Applies a change to one picker. */
function change(id: PickerKey, patch: Partial<Picker>): void {
  pickers[id].value = { ...pickers[id].value, ...patch };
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

/* Shows the join form for the picked network. */
function pickNet(id: PickerKey): void {
  /* picker: the current state. */
  const picker = pickers[id].value;
  if (!picker.net) return;
  change(id, { open: true, ssid: '', pass: '', ssidErr: '', passErr: '', focus: picker.focus + 1 });
}

/* Checks the join form and saves the Wi-Fi settings. done runs after the settings are saved. */
async function joinNet(id: PickerKey, done: () => void): Promise<void> {
  /* picker: the current state; n: the picked network; p: the element id prefix. */
  const picker = pickers[id].value;
  const n = picker.net;
  const p = prefix(id);
  if (!n) return;
  /* ssid and pass: the entered values; keep: the stored password stays. */
  const ssid = n.other ? picker.ssid.trim() : n.ssid;
  const pass = picker.pass;
  /* c: the settings document. */
  const c = cfg.value;
  const keep = !pass && !!c && c.wifi.password_set && ssid === c.wifi.ssid;
  change(id, { ssidErr: ssid ? '' : t('wifi_name_need') });
  if (!ssid) {
    document.getElementById(`${p}Ssid`)?.focus();
    return;
  }
  if (n.secure && !n.other && !pass && !keep) {
    change(id, { passErr: t('wifi_pass_need') });
    document.getElementById(`${p}Pass`)?.focus();
    return;
  }
  if (pass && (pass.length < 8 || pass.length > 63)) {
    change(id, { passErr: t('wifi_pass_len') });
    document.getElementById(`${p}Pass`)?.focus();
    return;
  }
  change(id, { passErr: '' });
  /* w: the wifi settings to save; old: start time of the link before the save. */
  const w: { ssid: string; password?: string } = { ssid };
  const old = st.value && st.value.wifi.connected ? st.value.wifi.since_s : null;
  if (pass) w.password = pass;
  change(id, { saving: true });
  joiningSsid[id].value = ssid;
  /* The 20 s join deadline starts now, and the join box shows at once. An error from before the save must not count. */
  change(id, { at: Date.now(), old, lost: false, cleared: false, err0: st.value && !st.value.wifi.connected ? st.value.wifi.error : '', open: false });
  try {
    /* r: the save answer; changed: true when the device took new Wi-Fi settings and rejoins by itself. */
    const r = await post<SaveAnswer>('/api/settings', { wifi: w });
    const changed = (r.changed || []).includes('wifi');
    loadCfg().catch(() => {
      /* the next state update or reconnect reloads it */
    });
    /* An unchanged save does not rejoin, so a link that exists counts as the join. Without a link, ask for one attempt. */
    change(id, { old: changed ? old : null });
    if (!changed && !(st.value && st.value.wifi.connected)) {
      cmd('wifi_retry').catch(() => {
        /* the deadline shows the result */
      });
    }
    done();
  } catch (e) {
    change(id, { lost: true });
    toast((e as Error).message); /* The save may or may not have arrived. */
  }
  change(id, { saving: false });
}

/* Clears the join result and reopens the network list. */
function rejoin(id: PickerKey): void {
  joiningSsid[id].value = '';
  pickNet(id);
}

/* A Wi-Fi picker: scan list, manual name, password, and the join status. */
export function WifiPicker({ id, onDone }: { id: PickerKey; onDone: () => void }): JSX.Element {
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
    reset(id);
    void scanNets(id);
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
    /* el: the field that receives the focus after a pick. */
    const el = document.getElementById(picker.net?.other ? `${p}Ssid` : picker.net?.secure ? `${p}Pass` : `${p}Go`);
    el?.focus();
  }, [picker.focus]);
  /* placeholder: the password hint for the picked network. */
  const placeholder = picker.net?.other ? t('wifi_pass_open') : c && c.wifi.password_set && picker.net?.ssid === c.wifi.ssid ? t('pw_keep') : '';
  /* status: the join progress note, or null. */
  const status = (() => {
    if (!joining || !c || !s) return null;
    /* W: the Wi-Fi state; fresh: a link other than the one before the save; age: milliseconds since the save. */
    const W = s.wifi;
    const freshLink = W.since_s != null && W.since_s !== picker.old;
    const age = Date.now() - picker.at;
    /* host: the mDNS link; ap: the numeric hotspot address; the join hint tells the user to stay on the hotspot and use it. */
    const host = `http://${c.device.hostname}.local/`;
    const ap = W.ap_ip ? `http://${W.ap_ip}/` : host;
    /* again: the button that reopens the network list. */
    const again = (
      <div class="btns">
        <button class="btn sm" type="button" data-rejoin={p} onClick={() => rejoin(id)}>{t('wifi_again')}</button>
      </div>
    );
    if (W.connected && W.ssid === joining && W.ip && freshLink) {
      return (
        <div class="note ok" role="status">
          <Icon i={circleCheck} />
          <div>
            <p><b>{t('join_ok', joining)}</b></p>
            <p>
              {t('join_ok_p')} <a class="mono" href={`http://${W.ip}/`}>{`http://${W.ip}/`}</a> · <a class="mono" href={host}>{host}</a>
            </p>
            {id === 'su' ? <p>{t('join_ok_p2')}</p> : null}
          </div>
        </div>
      );
    }
    if (W.error && age >= 2000 && (picker.cleared || W.error !== picker.err0)) {
      return (
        <div class="note bad" role="alert">
          <Icon i={circleAlert} />
          <div><p><b>{t('join_bad', joining)}</b></p><p>{W.error}</p>{again}</div>
        </div>
      );
    }
    if (picker.lost) {
      return (
        <div class="note bad" role="alert">
          <Icon i={circleAlert} />
          <div><p><b>{t('join_lost', joining)}</b></p><p>{t('join_lost_p')}</p>{again}</div>
        </div>
      );
    }
    if (age >= 20000) {
      return (
        <div class="note bad" role="alert">
          <Icon i={circleAlert} />
          <div><p><b>{t('join_slow', joining)}</b></p><p>{t('join_slow_p')}</p>{again}</div>
        </div>
      );
    }
    return (
      <div class="note info" role="status">
        <Icon i={loaderCircle} spin />
        <div><p><b>{t('joining', joining)}</b></p><p>{t('joining_p')} <a class="mono" href={ap}>{ap}</a></p>{id === 'su' ? <p>{t('joining_p2', host)}</p> : null}</div>
      </div>
    );
  })();
  return (
    <>
      <div class="panel" id={`${p}Nets`}>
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
                  <Icon i={wifi} />
                  <span class="grow"><b>{n.ssid}</b></span>
                  {n.secure ? <span aria-label={t('secure')} role="img"><Icon i={lock} /></span> : null}
                  <SigBars rssi={n.rssi} />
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
          void joinNet(id, onDone);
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
        <label class="field" id={`${p}PassF`} style={{ 'border-top': '1px solid var(--line)' }} hidden={picker.net !== null && !picker.net.secure}>
          <span>{t('wifi_pass')} <b id={`${p}Name`}>{picker.net?.ssid}</b></span>
          <PasswordInput
            id={`${p}Pass`}
            value={picker.pass}
            onInput={v => change(id, { pass: v })}
            placeholder={placeholder}
            autocomplete="current-password"
            describedBy={`${p}PassE`}
            invalid={!!picker.passErr}
          />
          <small class="msg bad" id={`${p}PassE`} role="alert">{picker.passErr}</small>
        </label>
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
