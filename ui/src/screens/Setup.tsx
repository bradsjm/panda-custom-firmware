/* The first-use setup flow. Steps: language, Wi-Fi, printer source, done. */
import type { JSX } from 'preact';
import { signal, type Signal } from '@preact/signals';
import { useEffect, useRef } from 'preact/hooks';
import { lang, setLang, t } from '../i18n';
import { SETUP_STEPS as STEPS, bound, cfg, screen, setupStep, st } from '../store';
import { cmd, get, saveCfg } from '../api/http';
import {
  chevronLeft, chevronRight, circleCheck, lightbulb, loaderCircle, pencil, printer, radioReceiver, refreshCw, search, wifi,
} from '../icons';
import { Icon } from '../parts/Icon';
import { Checks } from '../parts/Note';
import { PasswordInput } from '../parts/PasswordInput';
import { PrinterAddress, ipError } from '../parts/PrinterAddress';
import { SourcePicker } from '../parts/SourcePicker';
import { HostLink } from '../parts/HostLink';
import { WifiPicker, joinFormOpen, joiningSsid } from '../parts/WifiPicker';
import { Automation } from '../parts/Automation';
import { checkHa } from '../lib/haCheck';
import { connText, linkWord } from '../lib/conn';
import { haErrText, wifiErrText } from '../lib/fwError';
import { modelName } from '../lib/format';
import { toast } from '../parts/Toast';
import type { FoundPrinter, Link, PrinterScan, Source } from '../api/types';

/* The setup state that must live while the user is on another tab. */
const suSrc = signal<Source | ''>('');
const suFound = signal<FoundPrinter[] | null>(null);
const suPicked = signal<FoundPrinter | null>(null);
const suHaSaved = signal(false);
const suScanning = signal(false);
const suBuilt = signal(false);
/* True once the user picked a printer or asked for the manual fields. */
const suBindOpen = signal(false);
/* True while the bind or broker form waits for the device. */
const suBindBusy = signal(false);
const suNextBusy = signal(false);
/* The step 4 finish button that saves: status, lights, or an empty string. Only that button shows the saving text. */
const suFinishTo = signal<'' | 'status' | 'lights'>('');
/* The bind wait deadline in seconds: the wait polls the link once a second this many times. */
const BIND_S = 20;
/* The whole seconds of the running bind wait, or null outside it. The counter beside the bind status line shows it. */
const suBindSec = signal<number | null>(null);
/* The typed bind-form values and their inline errors. */
const suName = signal('');
const suSn = signal('');
const suCode = signal('');
const suSnErr = signal('');
const suCodeErr = signal('');
const suBindMsg = signal<{ text: string; tone: '' | 'ok' | 'bad' }>({ text: '', tone: '' });
/* True after a bind wait ended without a refused code. The status line then follows the link: live, refused, or the wait result. */
const suBindDone = signal(false);
/* True after the printer refused the saved access code in a bind wait. The saved code is then the refused one, so an empty code
 * field cannot keep it. A bind wait with a new code that ends without a refusal clears it, and a refusal of that code keeps it set,
 * so the field shows no keep hint during the wait either. */
const suCodeRefused = signal(false);
/* True after a bind saved a new access code that no live link has proven yet, as during and after the first Connect. The saved code
 * then is only the typed one, so an empty code field cannot keep it and the field shows no keep hint. A live link of the bound printer
 * clears it. A code that was in the settings before this page session counts as proven. */
const suCodeNew = signal(false);
/* True while the Other data sources disclosure of step 3 is open. It follows the picked source, and the user can toggle it. */
const suMoreOpen = signal(false);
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
/* The broker status line. text builds the line at render time, so a language change also changes a line that already shows. */
const suHaMsg = signal<{ text: () => string; tone: '' | 'ok' | 'bad' }>({ text: () => '', tone: '' });
/* The inline errors of the broker address and port fields. */
const suHaHostErr = signal('');
const suHaPortErr = signal('');
/* The broker connect deadline and the first update deadline in seconds. The broker form polls once a second this many times. */
const HA_CONN_S = 15;
const HA_STAT_S = 20;
/* The running broker wait: its whole seconds and its deadline, or null outside a wait. The counter beside the broker status shows it. */
const suHaWait = signal<{ n: number; of: number } | null>(null);
/* The finish error line. */
const suFinishMsg = signal('');
/* True after the step 2 join succeeded, until Next shows and takes the focus. */
const suFocusNext = signal(false);
/* Matches the reduced motion preference, so a scroll to Next is instant. */
const RM = matchMedia('(prefers-reduced-motion: reduce)');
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

/* Goes to a setup step, clamped to the four steps. */
function suGo(n: number): void {
  setupStep.value = Math.max(1, Math.min(STEPS, n));
}

/* Sets the picked source and moves the focus to the first field of its pane after the next render. A source that the page
 * restores on its own sets no focus and scrolls nowhere. */
function pickSrc(v: Source): void {
  suSrc.value = v;
  requestAnimationFrame(() => {
    /* The first input or button of the shown pane takes the focus. The broker host field comes first in the Home Assistant pane. */
    /* fields: the inputs and buttons of the shown pane; a field inside a hidden part of the pane has no layout box and is skipped. */
    const fields = document.querySelector(`[data-src-pane="${v}"]:not([hidden])`)?.querySelectorAll<HTMLElement>('input, button') ?? [];
    Array.from(fields).find(el => el.getClientRects().length > 0)?.focus();
  });
}

/* A status dot tone from the status semantics: ok is a confirmed good outcome, warn is incomplete, bad is failed. */
type Tone = 'ok' | 'warn' | 'bad';

/* One summary row of step 4: its dot tone and its plain result. */
interface SumRow {
  tone: Tone;
  text: string;
}

/* Returns the dot tone of a printer link: live is ok, a lost link or a refused code is bad, and a link on its way is warn. */
function linkTone(l: Link): Tone {
  if (l === 'live') return 'ok';
  return l === 'offline' || l === 'stale' || l === 'auth_failed' ? 'bad' : 'warn';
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

/* The setup page. */
export function Setup(): JSX.Element | null {
  /* step: the shown step; c, s: the settings and state documents. */
  const step = setupStep.value;
  const c = cfg.value, s = st.value;
  /* shown: the step that the title focus last followed. */
  const shown = useRef(step);
  useEffect(() => {
    if (screen.value !== 'setup' || !c) return;
    suBuilt.value = true;
    if (step === 3 && !suSrc.value) suSrc.value = c.source;
  }, [step, screen.value, cfg.value]);
  /* Opens the Other data sources disclosure when the picked source moves into it, as for a saved DDP or none source, and closes
   * it when a top-level source is picked. */
  useEffect(() => {
    suMoreOpen.value = suSrc.value === 'ddp' || suSrc.value === 'none';
  }, [suSrc.value]);
  /* Searches for printers as soon as the printed-data step shows the direct source. */
  useEffect(() => {
    if (screen.value !== 'setup' || step !== 3) return;
    if (suSrc.value === 'bambu' && !suFound.value && !suScanning.value) findPrinters();
  }, [suSrc.value, step, screen.value]);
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
    if (!c || suHaDirty.value) return;
    suHaHost.value = c.ha.host;
    suHaPort.value = String(c.ha.port);
    suHaUser.value = c.ha.user;
  }, [cfg.value]);
  /* nextShows: step 2 offers Next, because the light bar is on the configured network (the wifiOk rule below). */
  const nextShows = !!c && !!s && s.wifi.connected && !!c.wifi.ssid && s.wifi.ssid === c.wifi.ssid;
  /* After a successful join, Next takes the focus once it shows, and scrolls into view. */
  useEffect(() => {
    if (!suFocusNext.value || !nextShows) return;
    /* A join result from a step that the user already left moves no focus. */
    suFocusNext.value = false;
    if (step !== 2) return;
    requestAnimationFrame(() => {
      /* next: the Next button of the navigation row. */
      const next = document.getElementById('suNext');
      if (!next) return;
      next.focus({ preventScroll: true });
      next.scrollIntoView({ block: 'nearest', behavior: RM.matches ? 'instant' : 'smooth' });
    });
  }, [suFocusNext.value, nextShows, step]);
  /* A live link of the bound printer outside a bind wait proves the saved access code. A bind wait sets the result itself, because an
   * old live link can last into the wait. */
  useEffect(() => {
    if (!c || !s || suBindBusy.value || !suCodeNew.value) return;
    /* pr: the printer state. */
    const pr = s.printer;
    if (c.source === 'bambu' && bound.value && pr.link === 'live' && (!pr.serial || pr.serial === c.printer.serial)) suCodeNew.value = false;
  }, [st.value, cfg.value, bound.value, suBindBusy.value, suCodeNew.value]);
  if (!c || !s) return null;
  /* W: the Wi-Fi state; wifiOk: the light bar is on the configured network, the only Wi-Fi result that offers Next. */
  const W = s.wifi;
  const wifiOk = W.connected && !!c.wifi.ssid && W.ssid === c.wifi.ssid;
  /* P: the printer state; live: the saved Bambu source has a live link to the bound printer. */
  const P = s.printer;
  const live = c.source === 'bambu' && bound.value && P.link === 'live' && (!P.serial || P.serial === c.printer.serial);
  /* ok3: step 3 is complete. None and the DDP receiver need no printer. The Bambu source needs a live link and no running bind. */
  const ok3 = suSrc.value === 'none' || suSrc.value === 'ddp'
    || (suSrc.value === 'bambu' && live && !suBindBusy.value)
    || (suSrc.value === 'ha' && (suHaSaved.value || (c.source === 'ha' && c.ha.enabled)));
  /* noLink: the saved Bambu printer has no live link, so step 3 offers to continue without a connection. */
  const noLink = suSrc.value === 'bambu' && c.source === 'bambu' && bound.value && !live && !suBindBusy.value;
  /* magenta: the saved Bambu printer link is offline, refused, or stale, so the bar shows the magenta problem light.
   * A connecting or waiting link shows the dim blue light, as in pd_light.c. */
  const magenta = c.source === 'bambu' && bound.value && (P.link === 'offline' || P.link === 'auth_failed' || P.link === 'stale');
  /* magentaHint: the sentence that explains the magenta light, or null when the bar does not show it. Step 4, the closed bind form,
   * and the other sources show it as a block; the open bind form shows it next to its result (see bindHelp). */
  const magentaHint = magenta
    ? <p class="hint" style={{ 'margin-top': '12px' }}>{t('su_magenta_h')}</p>
    : null;
  /* bindMsg: the bind status line. After a bind it follows the link, so a wait result turns into the live or refused result later. */
  const bindMsg = suBindDone.value && !suBindBusy.value && suSrc.value === 'bambu'
    ? (live ? { text: t('pr_ok', c.printer.name || c.printer.serial), tone: 'ok' as const }
      : P.link === 'auth_failed' ? { text: t('code_refused'), tone: 'bad' as const }
        : { text: t('pr_wait'), tone: '' as const })
    : suBindMsg.value;
  /* name: the printer name for the summary. */
  const name = c.printer.name || t('your_printer');
  /* refused: the printer refused the saved access code, in a bind wait or on the saved Bambu link. */
  const refused = suCodeRefused.value || (c.source === 'bambu' && P.link === 'auth_failed');
  /* refusedStop: the saved printer has no live link because it refused the access code. Step 3 then offers to continue without a
   * connection only as a text link under the What to check list; a timeout or an offline link keeps the secondary navigation button. */
  const refusedStop = noLink && refused;
  /* codeKeep: the bind form targets the saved printer, which has a saved access code that was in the settings before this page session
   * or that a live link proved, and that was not refused. An empty code field then keeps that code. During and after the first Connect,
   * and after a refusal, the field shows no Saved placeholder and no keep hint. The submit uses the same rule. */
  const codeKeep = !refused && !suCodeNew.value && c.printer.access_code_set
    && (suPicked.value ? suPicked.value.serial : suSn.value.trim().toUpperCase()) === c.printer.serial;
  /* inForm: the bind form shows and no bind runs, so the magenta hint and the refusal checks sit in the form. */
  const inForm = suSrc.value === 'bambu' && suBindOpen.value && !suBindBusy.value;
  /* errHere: the code error line shows the refusal, so the help sits under the access code field; otherwise it sits under the status line. */
  const errHere = inForm && refused && !!suCodeErr.value;
  /* noLinkLink: the quiet text link that continues without a connection after a refusal. It ends the bind form, or the refusal panel
   * when the bind form is closed, so the retry with a new access code stays the main path. */
  const noLinkLink = refusedStop
    ? <p class="lnkrow"><button type="button" class="lnk" id="suNoLink" onClick={() => suGo(4)}>{t('su_nolink')}</button></p>
    : null;
  /* bindHelp: the magenta hint and, after a refusal, the What to check disclosure, or null when neither applies. */
  const bindHelp = inForm && (magenta || refused)
    ? (
      <>
        {magenta ? <p class="hint" id="bindMagenta" style={{ padding: '0 16px 8px' }}>{t('su_magenta_h')}</p> : null}
        {refused ? <Checks items={[t('chk_code_new'), t('chk_lan')]} /> : null}
      </>
    )
    : null;
  /* sumBambu: the summary of a bound Bambu printer, named by the sharing role: direct, through a Panda device, or the current relay phase. */
  const sumBambu = ((): string => {
    if (P.relay === 'direct') return t('sum_bambu', name);
    if (P.relay === 'follow') return P.relay_ip ? t('sum_bambu_via', name, P.relay_ip) : t('sum_bambu_any', name);
    /* A relay phase uses the title of the Status screen Connection row. */
    return t('sum_bambu_phase', name, connText(P, bound.value, P.ip || c.printer.ip, 'status').pre);
  })();
  /* wifiRow: the step 4 Wi-Fi result. The firmware sends its join error in English, so the row shows the localized text. */
  const wifiRow = ((): SumRow => {
    if (wifiOk) return { tone: 'ok', text: W.ssid };
    if (!c.wifi.ssid) return { tone: 'warn', text: t('wifi_none') };
    if (!W.error) return { tone: 'warn', text: t('sum_wifi_wait', c.wifi.ssid) };
    return { tone: 'bad', text: t('sum_wifi_bad', c.wifi.ssid, wifiErrText(W.error)) };
  })();
  /* srcRow: the step 4 printer data result: the source, the bound printer, and the link state. */
  const srcRow = ((): SumRow => {
    if (c.source === 'none') return { tone: 'ok', text: t('sum_none') };
    if (c.source === 'ddp') return { tone: 'ok', text: t('sum_ddp') };
    if (c.source === 'ha') {
      if (!s.ha.connected) {
        return { tone: s.ha.error ? 'bad' : 'warn', text: t('sum_bambu_phase', t('sum_ha'), s.ha.error ? haErrText(s.ha.error) : t('l_connecting')) };
      }
      if (P.link === 'live') return { tone: 'ok', text: t('sum_ha') };
      return { tone: linkTone(P.link), text: t('sum_bambu_phase', t('sum_ha'), P.link === 'offline' ? t('lh_offline') : linkWord(P, P.link, false)) };
    }
    if (!bound.value) return { tone: 'warn', text: t('sum_nobind') };
    if (live) return { tone: 'ok', text: sumBambu };
    if (P.link === 'auth_failed') return { tone: 'bad', text: t('sum_bambu_phase', name, t('sum_code_bad')) };
    /* A live link of another printer is not a result for the bound printer yet. */
    return { tone: P.link === 'live' ? 'warn' : linkTone(P.link), text: t('sum_bambu_phase', name, linkWord(P, P.link, true)) };
  })();
  /* done: every step 4 row succeeded, so the title says that setup is complete. */
  const done = wifiRow.tone === 'ok' && srcRow.tone === 'ok';
  /* failed: a step 4 row failed, so its Fix connection leads and Go to status turns into a text link. A row that is only incomplete,
   * such as a skipped Wi-Fi, keeps the primary finish button. */
  const failed = wifiRow.tone === 'bad' || srcRow.tone === 'bad';
  /* toLights: the complete setup lead points to the Lights page, as it does for a printer source and for no source, so the step 4
   * primary button opens it and Go to status becomes the secondary button. The DDP lead names no page, so Go to status stays primary. */
  const toLights = done && c.source !== 'ddp';
  /* finish: saves the end of setup, then opens the given page. A failed save shows its error under the summary. */
  const finish = async (to: 'status' | 'lights'): Promise<void> => {
    suNextBusy.value = true;
    suFinishTo.value = to;
    try {
      await saveCfg({ device: { setup_done: true } });
      location.hash = '#' + to;
    } catch (err) {
      suFinishMsg.value = (err as Error).message;
    }
    suNextBusy.value = false;
    suFinishTo.value = '';
  };
  /* sumRow: one step 4 row with its icon, label, dot, result, and a button back to its step. A failed row gets the primary fix
   * action and its result in --bad-text; the fail class lets that wider button wrap below the text on a narrow screen. A row that
   * is not failed keeps the small Change button on the label line, so the result text wraps instead of the button. */
  const sumRow = (id: string, icon: string, label: string, row: SumRow, back: number): JSX.Element => (
    <div class={`row sumrow${row.tone === 'bad' ? ' fail' : ''}`}>
      <Icon i={icon} />
      {/* The label is bold like every other row title. */}
      <div class="grow" id={`${id}T`}><b>{label}</b><small class={row.tone === 'bad' ? 'sumbad' : undefined} id={id}>{row.text}</small></div>
      <span class={`dot ${row.tone}`} aria-hidden="true" />
      {row.tone === 'ok'
        ? null
        : (
          <button class={row.tone === 'bad' ? 'btn primary' : 'btn sm'} type="button" aria-describedby={`${id}T`} onClick={() => suGo(back)}>
            {t(row.tone === 'bad' ? 'su_fix' : 'change')}
          </button>
        )}
    </div>
  );
  /* pick: selects a search result, or the manual fields for null. */
  const pick = (i: number | null): void => {
    suPicked.value = i === null ? null : suFound.value?.[i] ?? null;
    suBindOpen.value = true;
    suBindMsg.value = { text: '', tone: '' };
    suBindDone.value = false;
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
    <section class="screen" data-screen="setup" aria-labelledby={`h-su${step}`} hidden={screen.value !== 'setup'}>
      <div class="setup">
        <div data-step="1" hidden={step !== 1}>
          <p class="stepno" id="stepno1">{t('step_of', step, STEPS)}</p>
          <h1 id="h-su1" tabIndex={-1} aria-describedby="stepno1">{t('su1_title')}</h1>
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
          <p class="stepno" id="stepno2">{t('step_of', step, STEPS)}</p>
          <h1 id="h-su2" tabIndex={-1} aria-describedby="stepno2">{t('su2_title')}</h1>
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
          <div id="suWifi">
            {suBuilt.value ? <WifiPicker id="su" onJoined={() => (suFocusNext.value = true)} /> : null}
          </div>
        </div>

        <div data-step="3" hidden={step !== 3}>
          <p class="stepno" id="stepno3">{t('step_of', step, STEPS)}</p>
          <h1 id="h-su3" tabIndex={-1} aria-describedby="stepno3">{t('su3_title')}</h1>
          <p class="lead">{t('su3_lead')}</p>
          {/* One fieldset holds all four source radios: the direct printer and Home Assistant at the top, the DDP receiver and
           * none in the disclosure. The pane of the picked source follows the group, so its form shows directly under the rows. */}
          <fieldset class="srcs" id="suSrcGroup">
            <legend class="vh">{t('src_legend')}</legend>
            <div class="panel" id="suSrc">
              <SourcePicker name="src-setup" value={suSrc.value} onPick={pickSrc} only={['bambu', 'ha']} bare />
            </div>
            <details class="srcmore" id="suSrcMore" open={suMoreOpen.value} onToggle={e => (suMoreOpen.value = e.currentTarget.open)}>
              <summary>{t('src_other')}</summary>
              <div class="panel">
                <SourcePicker name="src-setup" value={suSrc.value} onPick={pickSrc} only={['ddp', 'none']} bare />
              </div>
            </details>
          </fieldset>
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
                        {/* The model shows by its product name, such as P1S, not the reported code. */}
                        <span class="grow"><b>{p.name || p.serial}</b><small class="mono">{[modelName(p.model), p.ip, p.serial].filter(Boolean).join(' · ')}</small></span>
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
                /* keep: the stored code stays for the same printer, unless the printer refused it. Then an empty field asks for the code. */
                const keep = !code && !refused && !suCodeNew.value && c.printer.access_code_set && p.serial === c.printer.serial;
                if (!keep && fieldErr(code.length === 8 ? '' : t('code_len'), suCodeErr, 'bCode')) return;
                suCodeErr.value = '';
                if (code) p.access_code = code;
                suBindBusy.value = true;
                suBindDone.value = false;
                /* codeNew0: the proof flag before this bind. A typed code sets it before the save, so the settings reload of the save
                 * shows no keep hint for the unproven code, and a failed save restores it. */
                const codeNew0 = suCodeNew.value;
                if (code) suCodeNew.value = true;
                try {
                  await saveCfg({ source: 'bambu', printer: p });
                } catch (err) {
                  suBindBusy.value = false;
                  suCodeNew.value = codeNew0;
                  suBindMsg.value = { text: (err as Error).message, tone: 'bad' };
                  return;
                }
                suBindMsg.value = { text: t('pr_connecting', p.name), tone: '' };
                /* r: the result of waiting: "live", "auth", or "" after the timeout. */
                let r = '';
                suBindSec.value = 0;
                for (let i = 0; i < BIND_S && !r; i++) {
                  await new Promise(done => setTimeout(done, 1000));
                  suBindSec.value = i + 1;
                  if (st.value?.printer.link === 'auth_failed') r = 'auth';
                  else if (st.value?.printer.link === 'live' && (!st.value?.printer.serial || st.value.printer.serial === p.serial)) r = 'live';
                }
                suBindSec.value = null;
                suBindBusy.value = false;
                if (r === 'auth') {
                  suBindMsg.value = { text: '', tone: '' };
                  suCodeRefused.value = true;
                  /* The disabled Connect button lost the focus, so the code field takes it with the error. */
                  fieldErr(t('code_refused'), suCodeErr, 'bCode');
                  return;
                }
                /* A live link proves the saved code, and a new code that the wait did not refuse is no longer the refused one.
                 * The flag stays set during the wait, so a retry after a refusal shows no keep hint. */
                if (r === 'live' || code) suCodeRefused.value = false;
                /* A live link proves the saved code, so a later Connect may keep it with an empty field. */
                if (r === 'live') suCodeNew.value = false;
                /* The status line follows the link from now on. A wait without a live link is no success and offers no Next. */
                suBindMsg.value = { text: '', tone: '' };
                suBindDone.value = true;
                /* The disabled Connect button lost the focus. After the next render it moves to Next on a live link, else back to Connect. */
                requestAnimationFrame(() => document.getElementById(r === 'live' ? 'suNext' : 'bindGo')?.focus());
              }}
            >
              <div class="row" id="bPicked" hidden={!suPicked.value}>
                {suPicked.value
                  ? (
                    <>
                      <Icon i={printer} />
                      {/* The model shows by its product name, as in the found list. */}
                      <div class="grow"><b>{suPicked.value.name || suPicked.value.serial}</b><small class="mono">{[modelName(suPicked.value.model), suPicked.value.ip].filter(Boolean).join(' · ')}</small></div>
                    </>
                  )
                  : null}
              </div>
              <div id="manual" hidden={!!suPicked.value}>
                <label class="field">
                  <span>{t('pr_name')}</span>
                  <input type="text" id="bName" autoComplete="off" maxLength={40} value={suName.value} onInput={e => (suName.value = e.currentTarget.value)} />
                </label>
                {/* The label element holds only the field name; the error sits outside it and describes the field. */}
                <div class="field" style={{ 'border-top': '1px solid var(--line)' }}>
                  <label class="lbl" for="bSn">{t('pr_serial')}</label>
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
                    onInput={e => {
                      suSn.value = e.currentTarget.value;
                      suSnErr.value = '';
                    }}
                  />
                  <small class="msg bad" id="bSnE" role="alert">{suSnErr.value}</small>
                </div>
                <div id="bAddr">
                  <PrinterAddress
                    id="b"
                    auto={suAuto.value}
                    onAuto={v => {
                      suAuto.value = v;
                      suIpErr.value = '';
                    }}
                    ip={suIp.value}
                    onIp={v => {
                      suIp.value = v;
                      suIpErr.value = '';
                    }}
                    error={suIpErr.value}
                  />
                </div>
              </div>
              {/* The label element holds only the field name; the hints and the error sit outside it and describe the field. */}
              <div class="field" style={{ 'border-top': '1px solid var(--line)' }}>
                <label class="lbl" for="bCode">{t('code')}</label>
                <input
                  type="text"
                  id="bCode"
                  class="mono"
                  maxLength={8}
                  autoComplete="off"
                  placeholder={codeKeep ? t('pw_keep') : t('code_ph')}
                  aria-describedby={codeKeep ? 'codeHelp codeKeep codeErr' : 'codeHelp codeErr'}
                  aria-invalid={suCodeErr.value ? 'true' : undefined}
                  value={suCode.value}
                  onInput={e => {
                    suCode.value = e.currentTarget.value;
                    /* A typed code clears a length error. A refusal stays until the next Connect, because it states what the printer answered and places the help. */
                    if (!suCodeRefused.value) suCodeErr.value = '';
                  }}
                />
                <small class="hint" id="codeHelp" style={{ 'margin-top': '6px' }}>{t('code_help')}</small>
                {/* The short Saved placeholder needs this hint, which tells that an empty field keeps the saved access code. */}
                {codeKeep ? <small class="hint" id="codeKeep">{t('code_keep_h')}</small> : null}
                <small id="codeErr" class="msg bad" role="alert">{suCodeErr.value}</small>
              </div>
              {errHere ? bindHelp : null}
              <div class="btns">
                {/* Connect is the primary action until the link is live. Then Next takes the weight. */}
                <button class={`btn${ok3 ? '' : ' primary'}`} type="submit" id="bindGo" disabled={suBindBusy.value}>
                  {suBindBusy.value ? <Icon i={loaderCircle} spin /> : null}
                  <span>{suBindBusy.value ? t('connecting') : t('connect')}</span>
                </button>
                {/* The status region speaks the wait start with its static time limit, then the result. The counter sits outside it. */}
                <span class={`msg${bindMsg.tone ? ' ' + bindMsg.tone : ''}`} id="bindMsg" role="status">
                  {bindMsg.text}
                  {suBindSec.value !== null ? <span class="vh"> {t('wait_limit', BIND_S)}</span> : null}
                </span>
                {/* The elapsed seconds of the bind wait against its deadline. It is aria-hidden, so the count is not announced. */}
                {suBindSec.value !== null ? <span class="msg secs" id="bindSecs" aria-hidden="true">{t('wait_secs', suBindSec.value, BIND_S)}</span> : null}
              </div>
              {errHere ? null : bindHelp}
              {inForm ? noLinkLink : null}
            </form>
            {/* With the bind form closed, the magenta hint sits under the found printers. After a refusal, a panel with the checks and the
              * text link that continues without a connection follows it. */}
            {suBindOpen.value ? null : magentaHint}
            {!suBindOpen.value && refusedStop
              ? (
                <div class="panel" id="suRefused" style={{ 'margin-top': '12px' }}>
                  <Checks items={[t('chk_code_new'), t('chk_lan')]} />
                  {noLinkLink}
                </div>
              )
              : null}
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
                /* A new check replaces the field errors of the last one. */
                suHaHostErr.value = '';
                suHaPortErr.value = '';
                if (!('ha' in o)) {
                  /* The error shows under the field that failed, which takes the focus. The status line clears, so it does not repeat it. */
                  suHaMsg.value = { text: () => '', tone: '' };
                  if (o.field === 'port') fieldErr(o.error, suHaPortErr, 'suHaPort');
                  else fieldErr(o.error, suHaHostErr, 'suHaHost');
                  return;
                }
                suHaBusy.value = true;
                suHaMsg.value = { text: () => '', tone: '' };
                try {
                  await saveCfg({ source: 'ha', ha: o.ha });
                } catch (err) {
                  suHaBusy.value = false;
                  /* msg: the request error of the failed save. */
                  const msg = (err as Error).message;
                  suHaMsg.value = { text: () => msg, tone: 'bad' };
                  return;
                }
                suHaSaved.value = true;
                suHaDirty.value = false;
                suHaMsg.value = { text: () => t('ha_connecting'), tone: '' };
                /* ok: the broker connection is up. */
                let ok = false;
                suHaWait.value = { n: 0, of: HA_CONN_S };
                for (let i = 0; i < HA_CONN_S && !ok; i++) {
                  await new Promise(r => setTimeout(r, 1000));
                  suHaWait.value = { n: i + 1, of: HA_CONN_S };
                  ok = !!st.value?.ha.connected;
                }
                if (!ok) {
                  suHaWait.value = null;
                  suHaBusy.value = false;
                  /* herr: the broker error that the device reports, or an empty string. */
                  const herr = st.value?.ha.error ?? '';
                  suHaMsg.value = { text: () => (herr ? t('ha_line_bad', haErrText(herr)) : t('ha_cant')), tone: 'bad' };
                  return;
                }
                suHaMsg.value = { text: () => t('ha_wait_status'), tone: '' };
                /* The first update wait counts against its own deadline. */
                suHaWait.value = { n: 0, of: HA_STAT_S };
                for (let i = 0; i < HA_STAT_S && st.value?.printer.link !== 'live'; i++) {
                  await new Promise(r => setTimeout(r, 1000));
                  suHaWait.value = { n: i + 1, of: HA_STAT_S };
                }
                suHaWait.value = null;
                suHaBusy.value = false;
                /* live: the printer status now arrives through the broker. */
                const live = st.value?.printer.link === 'live';
                /* phase: the printer phase of the first update. */
                const phase = st.value!.printer.phase;
                suHaMsg.value = { text: () => (live ? t('ha_got', t(`ph_${phase}`).toLowerCase()) : t('ha_nostat')), tone: live ? 'ok' : '' };
              }}
            >
              <p class="helptext">{t('su_ha_help')}</p>
              {/* The label element holds only the field name; the error sits outside it and describes the field. */}
              <div class="field">
                <label class="lbl" for="suHaHost">{t('ha_host')}</label>
                <input
                  type="text"
                  id="suHaHost"
                  inputMode="url"
                  autoComplete="off"
                  placeholder={t('ha_host_ph')}
                  aria-describedby="suHaHostE"
                  aria-invalid={suHaHostErr.value ? 'true' : undefined}
                  value={suHaHost.value}
                  onInput={e => {
                    suHaHost.value = e.currentTarget.value;
                    suHaHostErr.value = '';
                  }}
                />
                <small class="msg bad" id="suHaHostE" role="alert">{suHaHostErr.value}</small>
              </div>
              {/* The port error spans the pair under both fields and describes the port field. */}
              <div class="pair">
                <label>
                  <span class="lbl">{t('port')}</span>
                  <input
                    type="number"
                    id="suHaPort"
                    min={1}
                    max={65535}
                    aria-describedby="suHaPortE"
                    aria-invalid={suHaPortErr.value ? 'true' : undefined}
                    value={suHaPort.value}
                    onInput={e => {
                      suHaPort.value = e.currentTarget.value;
                      suHaPortErr.value = '';
                    }}
                  />
                </label>
                <label><span class="lbl">{t('user')}</span><input type="text" id="suHaUser" autoComplete="off" value={suHaUser.value} onInput={e => (suHaUser.value = e.currentTarget.value)} /></label>
                <small class="msg bad" id="suHaPortE" role="alert">{suHaPortErr.value}</small>
              </div>
              {/* The label holds only the field name, so the eye button and the hint sit outside it. */}
              <div class="field" style={{ 'border-top': '1px solid var(--line)' }}>
                <label class="lbl" for="suHaPass">{t('password')}</label>
                <PasswordInput
                  id="suHaPass"
                  value={suHaPass.value}
                  onInput={v => (suHaPass.value = v)}
                  autocomplete="new-password"
                  placeholder={c.ha.password_set ? t('pw_keep') : ''}
                  describedBy={c.ha.password_set ? 'suHaPassH' : undefined}
                />
                {/* The short Saved placeholder needs this hint, which tells that an empty field keeps the saved broker password. */}
                {c.ha.password_set ? <small class="hint fieldhint" id="suHaPassH">{t('pw_keep_h')}</small> : null}
              </div>
              <div><Automation /></div>
              <div class="btns" style={{ 'border-top': '1px solid var(--line)' }}>
                {/* Connect is the primary action until the broker settings are saved. Then Next takes the weight. */}
                <button class={`btn${ok3 ? '' : ' primary'}`} type="submit" id="suHaGo" disabled={suHaBusy.value}>
                  {suHaBusy.value ? <Icon i={loaderCircle} spin /> : null}
                  <span>{suHaBusy.value ? t('connecting') : t('connect')}</span>
                </button>
                {/* The status region speaks each wait start with its static time limit, then the result. The counter sits outside it. */}
                <span class={`msg${suHaMsg.value.tone ? ' ' + suHaMsg.value.tone : ''}`} id="suHaMsg" role="status">
                  {suHaMsg.value.text()}
                  {suHaWait.value ? <span class="vh"> {t('wait_limit', suHaWait.value.of)}</span> : null}
                </span>
                {/* The elapsed seconds of the broker wait against its deadline. It is aria-hidden, so the count is not announced. */}
                {suHaWait.value ? <span class="msg secs" id="suHaSecs" aria-hidden="true">{t('wait_secs', suHaWait.value.n, suHaWait.value.of)}</span> : null}
              </div>
              {/* A broker failure shows the documented causes under its status line, collapsed so the failure text and Connect stay first. */}
              {suHaMsg.value.tone === 'bad'
                ? <Checks items={[t('chk_ha_addr'), t('chk_ha_run'), t('chk_ha_user'), t('chk_ha_lan')]} />
                : null}
            </form>
          </div>
          <div data-src-pane="none" hidden={suSrc.value !== 'none'}>
            <div class="note info" style={{ 'margin-top': '16px' }}>
              <Icon i={lightbulb} />
              <div><p><b>{t('su_none_t')}</b></p><p>{t('su_none_p')}</p></div>
            </div>
          </div>
          <div data-src-pane="ddp" hidden={suSrc.value !== 'ddp'}>
            <div class="note info" style={{ 'margin-top': '16px' }}>
              <Icon i={radioReceiver} />
              <div><p><b>{t('su_ddp_t')}</b></p><p>{t('su_ddp_p')}</p></div>
            </div>
          </div>
          {/* The direct printer pane places the magenta hint itself; with another source picked, it ends the step. */}
          {suSrc.value === 'bambu' ? null : magentaHint}
        </div>

        <div data-step="4" hidden={step !== 4}>
          <p class="stepno" id="stepno4">{t('step_of', step, STEPS)}</p>
          <h1 id="h-su4" tabIndex={-1} aria-describedby="stepno4">{t(done ? 'su4_title' : 'su4_title_bad')}</h1>
          <p class="lead">
            {/* A complete printer setup states what the bar shows now. */}
            <span id="sumLead">{!done ? t('sum_lead_bad') : c.source === 'none' ? t('sum_lead_none') : c.source === 'ddp' ? t('sum_lead_ddp') : t('sum_lead')}</span> {t('su4_open')} <HostLink />
            {/* The numeric address follows the host name, because some Android browsers do not resolve .local names. */}
            {W.connected && W.ip ? <> · <a class="mono" id="sumIp" href={`http://${W.ip}/`}>{`http://${W.ip}/`}</a></> : null}
          </p>
          <div class="panel">
            {sumRow('sumWifi', wifi, t('wifi'), wifiRow, 2)}
            {sumRow('sumSrc', printer, t('su_sum_src'), srcRow, 3)}
          </div>
          {magentaHint}
          <p class="msg bad" id="finishMsg" role="alert" style={{ 'margin-top': '12px' }}>{suFinishMsg.value}</p>
        </div>

        {/* While Set up Wi-Fi later shows, its consequence shows above the navigation row and describes the button. */}
        {step === 2 && !wifiOk ? <p class="hint navhint" id="suSkipH">{t('su_wifi_later_h')}</p> : null}
        <div class="navrow">
          <button class="btn" type="button" id="suBack" style={{ visibility: step === 1 ? 'hidden' : undefined }} onClick={() => suGo(step - 1)}>
            <Icon i={chevronLeft} /><span>{t('back')}</span>
          </button>
          {/* The forward buttons share one group at the right, which wraps into stacked buttons when two do not fit beside Back. */}
          <div class="navend">
            {/* Without a joined network, step 2 offers a secondary Set up Wi-Fi later in place of Next. */}
            {step === 2 && !wifiOk
              ? (
                <button class="btn" type="button" id="suSkip" aria-describedby="suSkipH" onClick={() => suGo(3)}>
                  <span>{t('su_wifi_later')}</span><Icon i={chevronRight} />
                </button>
              )
              : null}
            {/* Without a live link, step 3 offers a secondary button that continues without a connection. After a refusal the text link
              * under the What to check list replaces it. */}
            {step === 3 && noLink && !refusedStop
              ? (
                <button class="btn" type="button" id="suNoLink" onClick={() => suGo(4)}>
                  <span>{t('su_nolink')}</span><Icon i={chevronRight} />
                </button>
              )
              : null}
            {/* When the step 4 lead points to the Lights page, Go to status is the secondary finish button before the primary one. */}
            {step === STEPS && toLights
              ? (
                <button class="btn" type="button" id="suStatus" disabled={suNextBusy.value} onClick={() => finish('status')}>
                  <span>{suFinishTo.value === 'status' ? t('saving') : t('finish')}</span>
                </button>
              )
              : null}
            {/* After a failed setup, Go to status is a text link, so the primary Fix connection in the failed row leads. */}
            {step === STEPS && failed
              ? (
                <p class="lnkrow">
                  <button class="lnk" type="button" id="suStatus" disabled={suNextBusy.value} onClick={() => finish('status')}>
                    {suFinishTo.value === 'status' ? t('saving') : t('finish')}
                  </button>
                </p>
              )
              : null}
            {/* Next is secondary while the step 2 join form shows. After a complete setup it opens the Lights page when the lead points
              * there, else the Status page. */}
            <button
              class={`btn${step === 2 && joinFormOpen('su') ? '' : ' primary'}`}
              type="button"
              id="suNext"
              hidden={(step === 2 && !wifiOk) || (step === 3 && !ok3) || (step === STEPS && failed)}
              disabled={suNextBusy.value}
              onClick={async () => {
                /* chosen: the source picked in step 3. None and the DDP receiver save when the user goes on, since they have no form. */
                const chosen = suSrc.value;
                if (step === 3 && (chosen === 'none' || chosen === 'ddp') && c.source !== chosen) {
                  try {
                    await saveCfg({ source: chosen });
                  } catch (err) {
                    toast((err as Error).message);
                    return;
                  }
                }
                if (step === STEPS) {
                  await finish(toLights ? 'lights' : 'status');
                  return;
                }
                suGo(step + 1);
              }}
            >
              {/* label: the saving text while this button saves, else Next or the finish label of the step 4 destination. */}
              <span>
                {suNextBusy.value && suFinishTo.value !== 'status'
                  ? t('saving')
                  : step !== STEPS ? t('next') : !toLights ? t('finish') : c.source === 'none' ? t('su_go_lights') : t('su_pick_theme')}
              </span>
              <Icon i={chevronRight} />
            </button>
          </div>
        </div>
      </div>
    </section>
  );
}
