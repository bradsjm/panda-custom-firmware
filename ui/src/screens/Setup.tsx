/* The first-use setup flow. Steps: language, Wi-Fi, printer source, light test, done. */
import type { JSX } from 'preact';
import { signal, type Signal } from '@preact/signals';
import { useEffect, useRef } from 'preact/hooks';
import { lang, setLang, t } from '../i18n';
import { bound, cfg, screen, setupStep, st, type Screen } from '../store';
import { cmd, get, saveCfg } from '../api/http';
import {
  blend, chevronLeft, chevronRight, circleCheck, hash, lightbulb, loaderCircle, pencil, printer, refreshCw, search,
  wifi,
} from '../icons';
import { Icon } from '../parts/Icon';
import { PasswordInput } from '../parts/PasswordInput';
import { PrinterAddress, ipError } from '../parts/PrinterAddress';
import { SourcePicker } from '../parts/SourcePicker';
import { HostLink } from '../parts/HostLink';
import { WifiPicker, joiningSsid } from '../parts/WifiPicker';
import { Automation } from '../parts/Automation';
import { checkHa } from '../lib/haCheck';
import { toast } from '../parts/Toast';
import type { FoundPrinter, PrinterScan, Source } from '../api/types';

/* Number of setup steps. */
const STEPS = 5;
/* Colors of the test thirds as seen on the bar. */
const SEEN = ['RGB', 'RBG', 'GRB', 'GBR', 'BRG', 'BGR'];
/* Swatch colors for red, green, and blue. */
const SW = { R: '#ff2a2a', G: '#22d34a', B: '#2f6bff' } as const;
/* Returns the channel order to save when the bar shows the colors in order s while it uses order cur. */
const orderFor = (s: string, cur: string): string => [...cur].map(c => s['RGB'.indexOf(c)]).join('');

/* The setup state that must live while the user is on another tab. */
const suWifiSaved = signal(false);
const suSrc = signal<Source | ''>('');
const suFound = signal<FoundPrinter[] | null>(null);
const suPicked = signal<FoundPrinter | null>(null);
const suBound = signal(false);
const suHaSaved = signal(false);
const suScanning = signal(false);
const suTesting = signal(false);
const suBuilt = signal(false);
/* True once the user picked a printer or asked for the manual fields. */
const suBindOpen = signal(false);
/* True while the bind or broker form waits for the device. */
const suBindBusy = signal(false);
const suNextBusy = signal(false);
/* The typed bind-form values and their inline errors. */
const suName = signal('');
const suSn = signal('');
const suCode = signal('');
const suSnErr = signal('');
const suCodeErr = signal('');
const suBindMsg = signal<{ text: string; tone: '' | 'ok' | 'bad' }>({ text: '', tone: '' });
/* The bind-form address, which starts automatic. */
const suAuto = signal(true);
const suIp = signal('');
const suIpErr = signal('');
/* The typed broker values and their status line. */
const suHaHost = signal('');
const suHaPort = signal('');
const suHaUser = signal('');
const suHaPass = signal('');
const suHaDirty = signal(false);
/* True while the broker form waits for the device. */
const suHaBusy = signal(false);
const suHaMsg = signal<{ text: string; tone: '' | 'ok' | 'bad' }>({ text: '', tone: '' });
/* The LED count of the color test, or null to use the saved one. */
const suLed = signal<number | null>(null);
/* The color-test status line. */
const suOrderMsg = signal<{ text: string; tone: '' | 'ok' | 'bad' }>({ text: '', tone: '' });
/* The finish error line. */
const suFinishMsg = signal('');
/* The timer that saves a changed LED count after the user stops pressing. */
let suLedTimer = 0;
/* The printer settings that the bind form saves. */
interface BindPrinter {
  name: string;
  serial: string;
  ip: string;
  model: string;
  auto_address: boolean;
  access_code?: string;
}

/* Shows a field error and returns true when there is one. The input gets the focus. */
function fieldErr(msg: string, sig: Signal<string>, id: string): boolean {
  sig.value = msg;
  if (msg) document.getElementById(id)?.focus();
  return !!msg;
}

/* Goes to a setup step, clamped to the five steps. */
function suGo(n: number): void {
  setupStep.value = Math.max(1, Math.min(STEPS, n));
}

/* Stops a running color test. */
function suLeave(): void {
  if (suTesting.value || st.value?.light.color_test) {
    cmd('preview_stop').catch(() => {
      /* the test ends by itself after 15 s */
    });
  }
  suTesting.value = false;
}

/* Starts the color test on the bar. */
async function suTest(): Promise<void> {
  suTesting.value = true;
  try {
    await cmd('color_test');
  } catch (e) {
    suOrderMsg.value = { text: (e as Error).message, tone: 'bad' };
  }
}

/* Searches for printers with SSDP and lists them. */
async function findPrinters(): Promise<void> {
  /* j: the search answer. */
  let j: PrinterScan | null = null;
  suScanning.value = true;
  suFound.value = null;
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
  suScanning.value = false;
  suFound.value = (j && j.printers) || [];
}

/* Saves a changed LED count after a short pause, then runs the color test again. */
function stepLed(d: number, cur: number): void {
  /* n: the new LED count. */
  const n = Math.max(1, Math.min(100, (suLed.value ?? cur) + d));
  suLed.value = n;
  clearTimeout(suLedTimer);
  suLedTimer = setTimeout(async () => {
    try {
      await saveCfg({ light: { led_count: n } });
      await suTest();
    } catch (err) {
      toast((err as Error).message);
    }
  }, 700);
}

/* The setup page. */
export function Setup(): JSX.Element | null {
  /* step: the shown step; c, s: the settings and state documents. */
  const step = setupStep.value;
  const c = cfg.value, s = st.value;
  /* prev: the screen that showed before, to stop a running test on the way out. */
  const prev = useRef<Screen | ''>('');
  /* shown: the step that the title focus last followed. */
  const shown = useRef(step);
  useEffect(() => {
    if (screen.value !== 'setup' || !c) return;
    suBuilt.value = true;
    if (step === 3 && !suSrc.value) suSrc.value = c.source;
    if (step === 4 && !suTesting.value) suTest();
  }, [step, screen.value, cfg.value]);
  /* Searches for printers as soon as the printed-data step shows the direct source. */
  useEffect(() => {
    if (screen.value !== 'setup' || step !== 3) return;
    if (suSrc.value === 'bambu' && !suFound.value && !suScanning.value) findPrinters();
  }, [suSrc.value, step, screen.value]);
  useEffect(() => {
    if (prev.current === 'setup' && screen.value !== 'setup') suLeave();
    prev.current = screen.value;
  }, [screen.value]);
  useEffect(() => {
    /* moved: true when the step changed while setup was already showing. Opening setup does not take the focus. */
    const moved = shown.current !== step && screen.value === 'setup';
    shown.current = step;
    if (!moved) return;
    /* h: the title of the shown step. */
    const h = document.querySelector(`[data-step="${step}"] h1`) as HTMLElement | null;
    h?.focus();
    scrollTo(0, 0);
  }, [step]);
  useEffect(() => {
    if (!suBindOpen.value) return;
    document.getElementById(suPicked.value ? 'bCode' : 'bName')?.focus();
  }, [suBindOpen.value, suPicked.value]);
  useEffect(() => {
    suLed.value = null;
  }, [cfg.value]);
  useEffect(() => {
    if (!c || suHaDirty.value) return;
    suHaHost.value = c.ha.host;
    suHaPort.value = String(c.ha.port);
    suHaUser.value = c.ha.user;
  }, [cfg.value]);
  if (!c || !s) return null;
  /* W: the Wi-Fi state; ok3: step 3 is complete; led: the shown LED count; cur: the color order. */
  const W = s.wifi;
  const ok3 = suSrc.value === 'none'
    || (suSrc.value === 'bambu' && (suBound.value || (c.source === 'bambu' && bound.value)))
    || (suSrc.value === 'ha' && (suHaSaved.value || (c.source === 'ha' && c.ha.enabled)));
  const led = suLed.value ?? c.light.led_count;
  const cur = c.light.color_order;
  /* name: the printer name for the summary. */
  const name = c.printer.name || t('your_printer');
  /* pick: selects a search result, or the manual fields for null. */
  const pick = (i: number | null): void => {
    suPicked.value = i === null ? null : suFound.value?.[i] ?? null;
    suBindOpen.value = true;
    suBindMsg.value = { text: '', tone: '' };
    suCodeErr.value = '';
    if (suPicked.value) {
      suCode.value = '';
    } else {
      suName.value = c.printer.name;
      suSn.value = c.printer.serial;
      suAuto.value = c.printer.auto_address;
      suIp.value = c.printer.auto_address ? '' : c.printer.ip;
      suIpErr.value = '';
    }
  };
  return (
    <section class="screen" data-screen="setup" aria-labelledby="h-setup" hidden={screen.value !== 'setup'}>
      <div class="setup">
        <div data-step="1" hidden={step !== 1}>
          <p class="stepno">{t('step_of', step, STEPS)}</p>
          <h1 id="h-setup" tabIndex={-1}>{t('su1_title')}</h1>
          <p class="lead">{t('su1_lead')}</p>
          <div class="big2" role="group" aria-label={t('language')}>
            <button
              type="button"
              aria-pressed={lang.value === 'en'}
              onClick={() => {
                setLang('en', true);
                setTimeout(() => suGo(2), 250);
              }}
            >
              English
            </button>
            <button
              type="button"
              lang="zh"
              aria-pressed={lang.value === 'zh'}
              onClick={() => {
                setLang('zh', true);
                setTimeout(() => suGo(2), 250);
              }}
            >
              中文
            </button>
          </div>
        </div>

        <div data-step="2" hidden={step !== 2}>
          <p class="stepno">{t('step_of', step, STEPS)}</p>
          <h1 tabIndex={-1}>{t('su2_title')}</h1>
          <p class="lead">{t('su2_lead')}</p>
          <div id="suWifiNow">
            {W.connected && !joiningSsid.su.value
              ? (
                <div class="note ok" role="status">
                  <Icon i={circleCheck} />
                  <div><p><b>{t('wifi_now', W.ssid)}</b></p><p>{t('wifi_now_p', W.ip)}</p></div>
                </div>
              )
              : null}
          </div>
          <div id="suWifi">{suBuilt.value ? <WifiPicker id="su" onDone={() => (suWifiSaved.value = true)} /> : null}</div>
        </div>

        <div data-step="3" hidden={step !== 3}>
          <p class="stepno">{t('step_of', step, STEPS)}</p>
          <h1 tabIndex={-1}>{t('su3_title')}</h1>
          <p class="lead">{t('su3_lead')}</p>
          <div class="panel" id="suSrc">
            <SourcePicker name="src-setup" value={suSrc.value} onPick={v => (suSrc.value = v)} />
          </div>
          <div data-src-pane="bambu" hidden={suSrc.value !== 'bambu'}>
            <p class="sub">{t('su_found')}</p>
            <div class="panel" id="found">
              {suScanning.value
                ? <div class="row"><Icon i={loaderCircle} spin /><span class="grow">{t('pr_scanning')}<small>{t('pr_scanning_h')}</small></span></div>
                : (
                  <>
                    {(suFound.value ?? []).length === 0
                      ? <div class="row"><Icon i={search} /><span class="grow">{t('pr_none_found')}<small>{t('pr_none_found_h')}</small></span></div>
                      : null}
                    {(suFound.value ?? []).map((p, i) => (
                      <button key={i} type="button" class="choice" aria-pressed={suPicked.value === p} onClick={() => pick(i)}>
                        <Icon i={printer} />
                        <span class="grow"><b>{p.name || p.serial}</b><small class="mono">{[p.model, p.ip, p.serial].filter(Boolean).join(' · ')}</small></span>
                      </button>
                    ))}
                    <button type="button" class="choice" aria-pressed={suBindOpen.value && !suPicked.value} onClick={() => pick(null)}>
                      <Icon i={pencil} /><span class="grow">{t('pr_manual')}</span>
                    </button>
                    <button type="button" class="choice" onClick={() => findPrinters()}>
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
              hidden={!suBindOpen.value}
              onSubmit={async e => {
                e.preventDefault();
                /* manual: the details are typed; code: the access code; p: the printer settings to save. */
                const manual = !suPicked.value;
                const code = suCode.value.trim();
                let p: BindPrinter;
                if (manual) {
                  /* sn: the serial number. */
                  const sn = suSn.value.trim().toUpperCase();
                  if (fieldErr(/^[A-Z0-9]{6,20}$/.test(sn) ? '' : t('sn_bad'), suSnErr, 'bSn')) return;
                  if (fieldErr(ipError(suIp.value, suAuto.value), suIpErr, 'bIp')) return;
                  p = { name: suName.value.trim() || sn, serial: sn, ip: suAuto.value ? '' : suIp.value.trim(), model: sn === c.printer.serial ? c.printer.model : '', auto_address: suAuto.value };
                } else {
                  p = { name: suPicked.value!.name || suPicked.value!.serial, serial: suPicked.value!.serial, ip: suPicked.value!.ip, model: suPicked.value!.model || '', auto_address: true };
                }
                /* keep: the stored code stays for the same printer. */
                const keep = !code && c.printer.access_code_set && p.serial === c.printer.serial;
                if (!keep && fieldErr(code.length === 8 ? '' : t('code_len'), suCodeErr, 'bCode')) return;
                suCodeErr.value = '';
                if (code) p.access_code = code;
                suBindBusy.value = true;
                try {
                  await saveCfg({ source: 'bambu', printer: p });
                } catch (err) {
                  suBindBusy.value = false;
                  suBindMsg.value = { text: (err as Error).message, tone: 'bad' };
                  return;
                }
                suBindMsg.value = { text: t('pr_connecting', p.name), tone: '' };
                /* r: the result of waiting: "live", "auth", or "" after the timeout. */
                let r = '';
                for (let i = 0; i < 20 && !r; i++) {
                  await new Promise(done => setTimeout(done, 1000));
                  if (st.value?.printer.link === 'auth_failed') r = 'auth';
                  else if (st.value?.printer.link === 'live' && (!st.value?.printer.serial || st.value.printer.serial === p.serial)) r = 'live';
                }
                suBindBusy.value = false;
                if (r === 'auth') {
                  suCodeErr.value = t('code_refused');
                  suBindMsg.value = { text: '', tone: '' };
                  return;
                }
                suBound.value = true;
                suBindMsg.value = { text: r === 'live' ? t('pr_ok', p.name) : t('pr_wait'), tone: r === 'live' ? 'ok' : '' };
              }}
            >
              <div class="row" id="bPicked" hidden={!suPicked.value}>
                {suPicked.value
                  ? (
                    <>
                      <Icon i={printer} />
                      <div class="grow"><b>{suPicked.value.name || suPicked.value.serial}</b><small class="mono">{[suPicked.value.model, suPicked.value.ip].filter(Boolean).join(' · ')}</small></div>
                    </>
                  )
                  : null}
              </div>
              <div id="manual" hidden={!!suPicked.value}>
                <label class="field">
                  <span>{t('pr_name')}</span>
                  <input type="text" id="bName" autoComplete="off" maxLength={40} value={suName.value} onInput={e => (suName.value = e.currentTarget.value)} />
                </label>
                <label class="field" style={{ 'border-top': '1px solid var(--line)' }}>
                  <span>{t('pr_serial')}</span>
                  <input
                    type="text"
                    id="bSn"
                    class="mono"
                    autoComplete="off"
                    maxLength={20}
                    placeholder={t('pr_serial_ph')}
                    aria-describedby="bSnE"
                    aria-invalid={suSnErr.value ? 'true' : undefined}
                    value={suSn.value}
                    onInput={e => (suSn.value = e.currentTarget.value)}
                  />
                  <small class="msg bad" id="bSnE" role="alert">{suSnErr.value}</small>
                </label>
                <div id="bAddr">
                  <PrinterAddress
                    id="b"
                    auto={suAuto.value}
                    onAuto={v => {
                      suAuto.value = v;
                      suIpErr.value = '';
                    }}
                    ip={suIp.value}
                    onIp={v => (suIp.value = v)}
                    error={suIpErr.value}
                  />
                </div>
              </div>
              <label class="field" style={{ 'border-top': '1px solid var(--line)' }}>
                <span>{t('code')}</span>
                <input
                  type="text"
                  id="bCode"
                  class="mono"
                  maxLength={8}
                  autoComplete="off"
                  placeholder={c.printer.access_code_set ? t('pw_keep') : t('code_ph')}
                  aria-describedby="codeHelp codeErr"
                  aria-invalid={suCodeErr.value ? 'true' : undefined}
                  value={suCode.value}
                  onInput={e => (suCode.value = e.currentTarget.value)}
                />
                <small class="hint" id="codeHelp" style={{ 'margin-top': '6px' }}>{t('code_help')}</small>
                <small id="codeErr" class="msg bad" role="alert">{suCodeErr.value}</small>
              </label>
              <div class="btns">
                <button class="btn primary" type="submit" id="bindGo" disabled={suBindBusy.value}>
                  {suBindBusy.value ? <Icon i={loaderCircle} spin /> : null}
                  <span>{suBindBusy.value ? t('connecting') : t('connect')}</span>
                </button>
                <span class={`msg${suBindMsg.value.tone ? ' ' + suBindMsg.value.tone : ''}`} id="bindMsg" role="status">{suBindMsg.value.text}</span>
              </div>
            </form>
          </div>
          <div data-src-pane="ha" hidden={suSrc.value !== 'ha'}>
            <p class="sub">{t('nav_ha')}</p>
            <form
              class="panel"
              id="suHaForm"
              noValidate
              onInput={() => (suHaDirty.value = true)}
              onSubmit={async e => {
                e.preventDefault();
                /* o: the broker settings, or the field that failed. */
                const o = checkHa({ host: suHaHost.value, port: suHaPort.value, user: suHaUser.value, pass: suHaPass.value }, true);
                if (!('ha' in o)) {
                  if (o.field === 'port') toast(t('port_bad'));
                  suHaMsg.value = { text: t('ha_host_need'), tone: 'bad' };
                  return;
                }
                suHaBusy.value = true;
                suHaMsg.value = { text: '', tone: '' };
                try {
                  await saveCfg({ source: 'ha', ha: o.ha });
                } catch (err) {
                  suHaBusy.value = false;
                  suHaMsg.value = { text: (err as Error).message, tone: 'bad' };
                  return;
                }
                suHaSaved.value = true;
                suHaDirty.value = false;
                suHaMsg.value = { text: t('ha_connecting'), tone: '' };
                /* ok: the broker connection is up. */
                let ok = false;
                for (let i = 0; i < 15 && !ok; i++) {
                  await new Promise(r => setTimeout(r, 1000));
                  ok = !!st.value?.ha.connected;
                }
                if (!ok) {
                  suHaBusy.value = false;
                  suHaMsg.value = { text: st.value?.ha.error || t('ha_cant'), tone: 'bad' };
                  return;
                }
                suHaMsg.value = { text: t('ha_wait_status'), tone: '' };
                for (let i = 0; i < 20 && st.value?.printer.link !== 'live'; i++) await new Promise(r => setTimeout(r, 1000));
                suHaBusy.value = false;
                /* live: the printer status now arrives through the broker. */
                const live = st.value?.printer.link === 'live';
                suHaMsg.value = { text: live ? t('ha_got', t(`ph_${st.value!.printer.phase}`).toLowerCase()) : t('ha_nostat'), tone: live ? 'ok' : '' };
              }}
            >
              <p class="helptext">{t('su_ha_help')}</p>
              <label class="field">
                <span>{t('ha_host')}</span>
                <input type="text" id="suHaHost" inputMode="url" autoComplete="off" placeholder={t('ha_host_ph')} value={suHaHost.value} onInput={e => (suHaHost.value = e.currentTarget.value)} />
              </label>
              <div class="pair">
                <label><span class="lbl">{t('port')}</span><input type="number" id="suHaPort" min={1} max={65535} value={suHaPort.value} onInput={e => (suHaPort.value = e.currentTarget.value)} /></label>
                <label><span class="lbl">{t('user')}</span><input type="text" id="suHaUser" autoComplete="off" value={suHaUser.value} onInput={e => (suHaUser.value = e.currentTarget.value)} /></label>
              </div>
              <label class="field" style={{ 'border-top': '1px solid var(--line)' }}>
                <span>{t('password')}</span>
                <PasswordInput id="suHaPass" value={suHaPass.value} onInput={v => (suHaPass.value = v)} autocomplete="new-password" placeholder={c.ha.password_set ? t('pw_keep') : ''} />
              </label>
              <div><Automation /></div>
              <div class="btns" style={{ 'border-top': '1px solid var(--line)' }}>
                <button class="btn primary" type="submit" id="suHaGo" disabled={suHaBusy.value}>
                  {suHaBusy.value ? <Icon i={loaderCircle} spin /> : null}
                  <span>{suHaBusy.value ? t('connecting') : t('connect')}</span>
                </button>
                <span class={`msg${suHaMsg.value.tone ? ' ' + suHaMsg.value.tone : ''}`} id="suHaMsg" role="status">{suHaMsg.value.text}</span>
              </div>
            </form>
          </div>
          <div data-src-pane="none" hidden={suSrc.value !== 'none'}>
            <div class="note info" style={{ 'margin-top': '16px' }}>
              <Icon i={lightbulb} />
              <div><p><b>{t('su_none_t')}</b></p><p>{t('su_none_p')}</p></div>
            </div>
          </div>
        </div>

        <div data-step="4" hidden={step !== 4}>
          <p class="stepno">{t('step_of', step, STEPS)}</p>
          <h1 tabIndex={-1}>{t('su4_title')}</h1>
          <p class="lead">{t('su4_lead')}</p>
          <div class="panel">
            <div class="orders" id="orders" role="group" aria-label={t('su4_q')}>
              {SEEN.map(seen => {
                /* o: the order this answer saves. */
                const o = orderFor(seen, cur);
                return (
                  <button
                    key={seen}
                    type="button"
                    class="order"
                    data-order={o}
                    aria-pressed={o === cur}
                    onClick={async () => {
                      if (o === cur) {
                        suOrderMsg.value = { text: t('order_same'), tone: 'ok' };
                        return;
                      }
                      try {
                        await saveCfg({ light: { color_order: o } });
                        await suTest();
                        suOrderMsg.value = { text: t('order_saved', o), tone: 'ok' };
                      } catch (err) {
                        suOrderMsg.value = { text: (err as Error).message, tone: 'bad' };
                      }
                    }}
                  >
                    <span class="tri" aria-hidden="true">{[...seen].map(ch => <i key={ch} style={{ background: SW[ch as 'R' | 'G' | 'B'] }} />)}</span>
                    <small>{[...seen].map(ch => t(`c_${ch as 'R' | 'G' | 'B'}`)).join(', ')}</small>
                    <small class="mono">{o}</small>
                  </button>
                );
              })}
            </div>
            <div class="btns" style={{ 'border-top': '1px solid var(--line)' }}>
              <button
                class="btn sm"
                type="button"
                id="testAgain"
                onClick={() => {
                  suOrderMsg.value = { text: '', tone: '' };
                  suTest();
                }}
              >
                <Icon i={refreshCw} /><span>{t('test_again')}</span>
              </button>
              <span class={`msg${suOrderMsg.value.tone ? ' ' + suOrderMsg.value.tone : ''}`} id="orderMsg" role="status">{suOrderMsg.value.text}</span>
            </div>
            <div class="row">
              <Icon i={hash} />
              <div class="grow"><b>{t('led_count')}</b><small>{t('su_led_hint')}</small></div>
              <div class="stepper" data-stepper="su">
                <button type="button" aria-label={t('led_fewer')} title={t('led_fewer')} onClick={() => stepLed(-1, c.light.led_count)}>−</button>
                <output aria-live="polite">{led}</output>
                <button type="button" aria-label={t('led_more')} title={t('led_more')} onClick={() => stepLed(1, c.light.led_count)}>+</button>
              </div>
            </div>
          </div>
        </div>

        <div data-step="5" hidden={step !== 5}>
          <p class="stepno">{t('step_of', step, STEPS)}</p>
          <h1 tabIndex={-1}>{t('su5_title')}</h1>
          <p class="lead">
            <span id="sumLead">{c.source === 'none' ? t('sum_lead_none') : t('sum_lead', c.source === 'ha' ? t('src_ha') : name)}</span> {t('su5_open')} <HostLink />
          </p>
          <div class="panel">
            <div class="row"><Icon i={wifi} /><div class="grow">{t('wifi')}</div><span class="val" id="sumWifi">{W.connected ? W.ssid : c.wifi.ssid || t('wifi_none')}</span></div>
            <div class="row"><Icon i={printer} /><div class="grow">{t('su_sum_src')}</div><span class="val" id="sumSrc">{c.source === 'bambu' ? (bound.value ? t('sum_bambu', name) : t('sum_nobind')) : t(c.source === 'ha' ? 'sum_ha' : 'sum_none')}</span></div>
            <div class="row"><Icon i={blend} /><div class="grow">{t('order')}</div><span class="val mono" id="sumOrder">{cur}</span></div>
          </div>
          <p class="msg bad" id="finishMsg" role="alert" style={{ 'margin-top': '12px' }}>{suFinishMsg.value}</p>
        </div>

        <div class="navrow">
          <button class="btn" type="button" id="suBack" style={{ visibility: step === 1 ? 'hidden' : undefined }} onClick={() => suGo(step - 1)}>
            <Icon i={chevronLeft} /><span>{t('back')}</span>
          </button>
          <button
            class="btn primary"
            type="button"
            id="suNext"
            hidden={step === 3 && !ok3}
            disabled={suNextBusy.value}
            onClick={async () => {
              if (step === 3 && suSrc.value === 'none' && c.source !== 'none') {
                try {
                  await saveCfg({ source: 'none' });
                } catch (err) {
                  toast((err as Error).message);
                  return;
                }
              }
              if (step === 4) suLeave();
              if (step === STEPS) {
                suNextBusy.value = true;
                try {
                  await saveCfg({ device: { setup_done: true } });
                  suNextBusy.value = false;
                  location.hash = '#status';
                } catch (err) {
                  suNextBusy.value = false;
                  suFinishMsg.value = (err as Error).message;
                }
                return;
              }
              suGo(step + 1);
            }}
          >
            <span>{suNextBusy.value ? t('saving') : t(step === STEPS ? 'finish' : step === 2 && !W.configured && !suWifiSaved.value ? 'skip' : 'next')}</span>
            <Icon i={chevronRight} />
          </button>
        </div>
      </div>
    </section>
  );
}
