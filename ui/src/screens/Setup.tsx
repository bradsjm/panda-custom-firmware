// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The first-use setup flow of a light product. Steps: language, Wi-Fi, printer source, done. The shared wizard supplies the step
 * frame, the language and Wi-Fi steps, and the navigation row; this file supplies the printer source step, the done step, and
 * their navigation rules. */
import type { JSX } from 'preact';
import { signal } from '@preact/signals';
import { useEffect } from 'preact/hooks';
import { t } from '../i18n';
import { SETUP_STEPS as STEPS, bound, cfg, setupStep, st } from '../store';
import { saveCfg } from '../api/http';
import { lightbulb, printer, radioReceiver, wifi } from '../icons';
import { Icon } from '../parts/Icon';
import { Checks } from '../parts/Note';
import {
  SetupWizard, SumRow, linkResultTone, setupGo, wifiResult, type SumResult, type WizardNav, type WizardStep,
} from '../parts/SetupWizard';
import { PrinterBind, bindBusy, bindLive, bindOpen, bindRefused } from '../parts/PrinterBind';
import { SourcePicker } from '../parts/SourcePicker';
import { HostLink } from '../parts/HostLink';
import { joinFormOpen } from '../parts/WifiPicker';
import { Automation } from '../parts/Automation';
import { useDraft } from '../lib/draft';
import { checkHa } from '../lib/haCheck';
import { connText, linkWord } from '../lib/conn';
import { haErrText } from '../lib/fwError';
import { BrokerFields, ConnectRow, brokerFail, brokerVals, waitUntil, type BrokerErr, type Line, type Wait } from '../parts/HaBroker';
import { toast } from '../parts/Toast';
import type { Source } from '../api/types';

/* The setup state that must live while the user is on another tab. The bind form keeps its own state (parts/PrinterBind.tsx). */
const suSrc = signal<Source | ''>('');
const suHaSaved = signal(false);
const suNextBusy = signal(false);
/* The step 4 finish button that saves: status, lights, or an empty string. Only that button shows the saving text. */
const suFinishTo = signal<'' | 'status' | 'lights'>('');
/* True while the Other data sources disclosure of step 3 is open. It follows the picked source, and the user can toggle it. */
const suMoreOpen = signal(false);
/* True while the broker form waits for the device. */
const suHaBusy = signal(false);
/* The broker status line. */
const suHaMsg = signal<Line>({ text: () => '', tone: '' });
/* The inline errors of the broker address and port fields. The typed broker values are a draft (lib/draft.ts). */
const suHaErr = signal<BrokerErr>({ host: '', port: '' });
/* The broker connect deadline and the first update deadline in seconds. */
const HA_CONN_S = 15;
const HA_STAT_S = 20;
/* The running broker wait: its whole seconds and its deadline, or null outside a wait. The counter beside the broker status shows it. */
const suHaWait = signal<Wait | null>(null);
/* The finish error line. */
const suFinishMsg = signal('');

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

/* The setup page. */
export function Setup(): JSX.Element | null {
  /* step: the shown step; c, s: the settings and state documents. */
  const step = setupStep.value;
  const c = cfg.value, s = st.value;
  useEffect(() => {
    if (c && step === 3 && !suSrc.value) suSrc.value = c.source;
  }, [step, cfg.value]);
  /* Opens the Other data sources disclosure when the picked source moves into it, as for a saved DDP or none source, and closes
   * it when a top-level source is picked. */
  useEffect(() => {
    suMoreOpen.value = suSrc.value === 'ddp' || suSrc.value === 'none';
  }, [suSrc.value]);
  if (!c || !s) return null;
  /* haDr: the draft of the broker fields. */
  const haDr = useDraft('suHa', brokerVals(c));
  /* W: the Wi-Fi state; wifiRow: the step 4 Wi-Fi result; wifiOk: the light bar is on the configured network, the only Wi-Fi result
   * that offers Next. */
  const W = s.wifi;
  const wifiRow = wifiResult(W, c.wifi.ssid);
  const wifiOk = wifiRow.tone === 'ok';
  /* P: the printer state; live: the saved Bambu source has a live link to the bound printer. */
  const P = s.printer;
  const live = bindLive.value;
  /* ok3: step 3 is complete. None and the DDP receiver need no printer. The Bambu source needs a live link and no running bind. */
  const ok3 = suSrc.value === 'none' || suSrc.value === 'ddp'
    || (suSrc.value === 'bambu' && live && !bindBusy.value)
    || (suSrc.value === 'ha' && (suHaSaved.value || (c.source === 'ha' && c.ha.enabled)));
  /* noLink: the saved Bambu printer has no live link, so step 3 offers to continue without a connection. */
  const noLink = suSrc.value === 'bambu' && c.source === 'bambu' && bound.value && !live && !bindBusy.value;
  /* magenta: the saved Bambu printer link is offline, refused, or stale, so the bar shows the magenta problem light.
   * A connecting or waiting link shows the dim blue light, as in pd_light.c. */
  const magenta = c.source === 'bambu' && bound.value && (P.link === 'offline' || P.link === 'auth_failed' || P.link === 'stale');
  /* magentaHint: the sentence that explains the magenta light, or null when the bar does not show it. Step 4, the closed bind form,
   * and the other sources show it as a block; the open bind form shows it next to its result (see bindHelp). */
  const magentaHint = magenta
    ? <p class="hint" style={{ 'margin-top': '12px' }}>{t('su_magenta_h')}</p>
    : null;
  /* name: the printer name for the summary. */
  const name = c.printer.name || t('your_printer');
  /* refused: the printer refused the saved access code, in a bind wait or on the saved Bambu link. */
  const refused = bindRefused.value;
  /* refusedStop: the saved printer has no live link because it refused the access code, so the closed bind form shows the What to
   * check list. */
  const refusedStop = noLink && refused;
  /* bindHelp: in the open bind form outside a bind wait, the magenta hint and, after a refusal, the What to check disclosure, or null
   * when neither applies. */
  const bindHelp = bindOpen.value && !bindBusy.value && (magenta || refused)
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
  /* srcRow: the step 4 printer data result: the source, the bound printer, and the link state. */
  const srcRow = ((): SumResult => {
    if (c.source === 'none') return { tone: 'ok', text: t('sum_none') };
    if (c.source === 'ddp') return { tone: 'ok', text: t('sum_ddp') };
    if (c.source === 'ha') {
      if (!s.ha.connected) {
        return { tone: s.ha.error ? 'bad' : 'warn', text: t('sum_bambu_phase', t('sum_ha'), s.ha.error ? haErrText(s.ha.error) : t('l_connecting')) };
      }
      if (P.link === 'live') return { tone: 'ok', text: t('sum_ha') };
      return { tone: linkResultTone(P.link), text: t('sum_bambu_phase', t('sum_ha'), P.link === 'offline' ? t('lh_offline') : linkWord(P, P.link, false)) };
    }
    if (!bound.value) return { tone: 'warn', text: t('sum_nobind') };
    if (live) return { tone: 'ok', text: sumBambu };
    if (P.link === 'auth_failed') return { tone: 'bad', text: t('sum_bambu_phase', name, t('sum_code_bad')) };
    /* A live link of another printer is not a result for the bound printer yet. */
    return { tone: P.link === 'live' ? 'warn' : linkResultTone(P.link), text: t('sum_bambu_phase', name, linkWord(P, P.link, true)) };
  })();
  /* done: every step 4 row succeeded, so the title says that setup is complete. */
  const done = wifiRow.tone === 'ok' && srcRow.tone === 'ok';
  /* failed: a step 4 row failed, so its Fix connection leads and the finish turns into a text link. A row that is only incomplete,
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
  /* nav: the navigation of one setup step. The light rules: step 2 offers Continue without Wi-Fi and hides Next without the
   * configured network, step 3 offers Continue without a connection while the saved printer has no live link and saves the source
   * of a formless choice, step 4 finishes setup, and a failed summary makes its finish a text link. */
  const nav = (n: number): WizardNav => {
    if (n === 2) {
      return {
        skip: wifiOk ? undefined : { id: 'suSkip', label: t('su_skip_wifi'), hint: t('su_wifi_later_h'), onClick: () => setupGo(3) },
        next: {
          label: t('next'),
          hidden: !wifiOk,
          primary: !joinFormOpen('su'),
          disabled: suNextBusy.value,
          onClick: () => setupGo(3),
        },
      };
    }
    if (n === 3) {
      return {
        skip: noLink ? { id: 'suNoLink', label: t('su_nolink'), onClick: () => setupGo(4) } : undefined,
        next: {
          label: t('next'),
          hidden: !ok3,
          primary: true,
          disabled: suNextBusy.value,
          onClick: async () => {
            /* chosen: the source picked in step 3. None and the DDP receiver save when the user goes on, since they have no form. */
            const chosen = suSrc.value;
            if ((chosen === 'none' || chosen === 'ddp') && c.source !== chosen) {
              try {
                await saveCfg({ source: chosen });
              } catch (err) {
                toast((err as Error).message);
                return;
              }
            }
            setupGo(4);
          },
        },
      };
    }
    if (n === STEPS) {
      return {
        extra: toLights
          ? (
            <button class="btn" type="button" id="suStatus" disabled={suNextBusy.value} onClick={() => finish('status')}>
              <span>{suFinishTo.value === 'status' ? t('saving') : t('finish')}</span>
            </button>
          )
          : null,
        next: {
          /* Without Go to Lights the forward button is the status finish, so it shows the saving text of that save too. */
          label: suNextBusy.value && (!toLights || suFinishTo.value !== 'status')
            ? t('saving')
            : !toLights ? t('finish') : c.source === 'none' ? t('su_go_lights') : t('su_pick_theme'),
          link: failed,
          primary: true,
          disabled: suNextBusy.value,
          onClick: () => finish(toLights ? 'lights' : 'status'),
        },
      };
    }
    return {
      next: { label: t('next'), primary: true, disabled: suNextBusy.value, onClick: () => setupGo(n + 1) },
    };
  };
  /* steps: the two light steps, the printer source and the summary. */
  const steps: [WizardStep, WizardStep] = [
    {
      heading: { stepNoId: 'stepno3', titleId: 'h-su3', describedBy: 'stepno3', title: t('su3_title') },
      body: (
        <>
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
            {/* The bind form mounts with the direct source, so its first search starts when the user picks that source. */}
            {suSrc.value === 'bambu' ? <PrinterBind primary={!ok3} nextId="suNext" help={bindHelp} /> : null}
            {/* With the bind form closed, the magenta hint sits under the found printers. After a refusal, a panel with the checks
              * follows it. */}
            {bindOpen.value ? null : magentaHint}
            {!bindOpen.value && refusedStop
              ? (
                <div class="panel" id="suRefused" style={{ 'margin-top': '12px' }}>
                  <Checks items={[t('chk_code_new'), t('chk_lan')]} />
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
              onSubmit={async e => {
                e.preventDefault();
                /* o: the broker settings, or the field that failed. */
                const o = checkHa(haDr.d, true);
                /* A new check replaces the field errors of the last one. */
                suHaErr.value = { host: '', port: '' };
                if (!('ha' in o)) {
                  /* The error shows under the field that failed, which takes the focus. The status line clears, so it does not repeat it. */
                  suHaMsg.value = { text: () => '', tone: '' };
                  suHaErr.value = { host: o.field === 'host' ? o.error : '', port: o.field === 'port' ? o.error : '' };
                  document.getElementById(o.field === 'host' ? 'suHaHost' : 'suHaPort')?.focus();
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
                haDr.reset();
                suHaMsg.value = { text: () => t('ha_connecting'), tone: '' };
                if (!await waitUntil(HA_CONN_S, () => !!st.value?.ha.connected, w => (suHaWait.value = w))) {
                  suHaBusy.value = false;
                  /* herr: the broker error that the device reports, or an empty string. */
                  const herr = st.value?.ha.error ?? '';
                  suHaMsg.value = { text: () => brokerFail(herr), tone: 'bad' };
                  return;
                }
                /* The first update wait counts against its own deadline. */
                suHaMsg.value = { text: () => t('ha_wait_status'), tone: '' };
                /* live: the printer status now arrives through the broker; phase: the printer phase of the first update. */
                const live = await waitUntil(HA_STAT_S, () => st.value?.printer.link === 'live', w => (suHaWait.value = w));
                suHaBusy.value = false;
                const phase = st.value!.printer.phase;
                suHaMsg.value = { text: () => (live ? t('ha_got', t(`ph_${phase}`).toLowerCase()) : t('ha_nostat')), tone: live ? 'ok' : '' };
              }}
            >
              <p class="helptext">{t('su_ha_help')}</p>
              <BrokerFields
                idp="suHa"
                v={haDr.d}
                set={haDr.set}
                err={suHaErr.value}
                clearErr={f => (suHaErr.value = { ...suHaErr.value, [f]: '' })}
                passSet={c.ha.password_set}
              />
              <div><Automation /></div>
              {/* Connect is the primary action until the broker settings are saved. Then Next takes the weight. */}
              <ConnectRow idp="suHa" busy={suHaBusy.value} primary={!ok3} line={suHaMsg.value} wait={suHaWait.value} />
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
        </>
      ),
    },
    {
      heading: {
        stepNoId: 'stepno4',
        titleId: 'h-su4',
        describedBy: 'stepno4',
        title: t(done ? 'su4_title' : 'su4_title_bad'),
        lead: (
          <>
            {/* A complete printer setup states what the bar shows now. */}
            <span id="sumLead">{!done ? t('sum_lead_bad') : c.source === 'none' ? t('sum_lead_none') : c.source === 'ddp' ? t('sum_lead_ddp') : t('sum_lead')}</span> {t('su4_open')} <HostLink />
            {/* The numeric address follows the host name, because some Android browsers do not resolve .local names. */}
            {W.connected && W.ip ? <> · <a class="mono" id="sumIp" href={`http://${W.ip}/`}>{`http://${W.ip}/`}</a></> : null}
          </>
        ),
      },
      body: (
        <>
          <div class="panel">
            <SumRow id="sumWifi" icon={wifi} label={t('wifi')} row={wifiRow} step={2} />
            <SumRow id="sumSrc" icon={printer} label={t('su_sum_src')} row={srcRow} step={3} />
          </div>
          {magentaHint}
          <p class="msg bad" id="finishMsg" role="alert" style={{ 'margin-top': '12px' }}>{suFinishMsg.value}</p>
        </>
      ),
    },
  ];
  return (
    <SetupWizard
      stepMark="step"
      labelledBy={n => `h-su${n}`}
      language={{ stepNoId: 'stepno1', titleId: 'h-su1', describedBy: 'stepno1', title: t('su1_title'), lead: t('su1_lead') }}
      wifi={{ stepNoId: 'stepno2', titleId: 'h-su2', describedBy: 'stepno2', title: t('su2_title'), lead: t('su2_lead') }}
      wifiNowId="suWifiNow"
      wifiBoxId="suWifi"
      nextId="suNext"
      backId="suBack"
      nav={nav}
      steps={steps}
    />
  );
}
