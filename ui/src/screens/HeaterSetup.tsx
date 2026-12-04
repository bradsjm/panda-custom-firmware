// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The first-use setup flow of a heater product (UI contract 10). Steps: language, Wi-Fi, printer, finish. The shared wizard supplies the
 * step frame, the language and Wi-Fi steps, and the navigation row; this file supplies the printer step, the finish summary, and the
 * navigation rules. The finish saves setup_done and opens the Heater page. Owner: ui/src/screens. */
import type { JSX } from 'preact';
import { signal } from '@preact/signals';
import { t } from '../i18n';
import { deviceCfg, deviceState, heaterCfg, heaterState } from '../store';
import { saveCfg } from '../api/http';
import { flame, info as infoIc, printer, wifi } from '../icons';
import { linkWord } from '../lib/conn';
import { HostLink } from '../parts/HostLink';
import { Icon } from '../parts/Icon';
import { PrinterBind } from '../parts/PrinterBind';
import {
  SetupWizard, SumRow, linkResultTone, setupGo, wifiResult, type SumResult, type WizardNav, type WizardStep,
} from '../parts/SetupWizard';

/* The step count of the heater wizard: language, Wi-Fi, printer, and finish. */
const STEPS = 4;
/* True after the printer link became live in the printer step, so it offers Next. */
const prLive = signal(false);
/* True while the finish step saves setup_done. */
const finBusy = signal(false);
/* The error of the last finish save, or an empty string. */
const finMsg = signal('');

/* The setup page of a heater product. */
export function HeaterSetup(): JSX.Element | null {
  /* c, s: the core settings and state documents. */
  const c = deviceCfg.value, s = deviceState.value;
  if (!c || !s) return null;
  /* W: the Wi-Fi state; wifiRow: the finish Wi-Fi result. */
  const W = s.wifi;
  const wifiRow = wifiResult(W, c.wifi.ssid);
  /* hc, P: the heater settings and printer state; bound: a printer is bound; name: its name. */
  const hc = heaterCfg.value, P = heaterState.value?.printer;
  const bound = !!hc && hc.source === 'bambu' && !!hc.printer.serial;
  const name = hc?.printer.name ?? '';
  /* prRow: the finish printer result: off without a printer, because On and Dry work without one; ok with a live link, named by the
   * data path; else the link state, bad for a lost link or a refused code and warn while it connects. */
  const prRow = ((): SumResult => {
    if (!bound || !P) return { tone: 'off', text: t('hp_empty_t') };
    if (P.link === 'live') return { tone: 'ok', text: P.relay === 'follow' && P.relay_ip ? t('sum_bambu_via', name, P.relay_ip) : t('sum_bambu', name) };
    return { tone: linkResultTone(P.link), text: t('sum_bambu_phase', name, P.link === 'auth_failed' ? t('sum_code_bad') : linkWord(P, P.link, true)) };
  })();
  /* prOk: the printer step is complete, so it offers Next; done: no finish row is incomplete or failed; failed: a finish row failed,
   * so its Fix connection leads and Go to Heater turns into a text link. */
  const prOk = prLive.value || prRow.tone === 'ok';
  const done = [wifiRow, prRow].every(r => r.tone === 'ok' || r.tone === 'off');
  const failed = wifiRow.tone === 'bad' || prRow.tone === 'bad';
  /* nav: the navigation of one setup step. The heater rules hide Next and offer Continue without Wi-Fi, or Continue without a printer
   * (Continue without a connection while a printer is bound), while that step is incomplete; the last step reads Go to Heater, saves
   * setup_done, and opens the Heater page. */
  const nav = (n: number): WizardNav => ({
    skip: n === 2 && wifiRow.tone !== 'ok' ? { id: 'hsSkipWifi', label: t('su_skip_wifi'), hint: t('su_wifi_later_h'), onClick: () => setupGo(3, STEPS) }
      : n === 3 && !prOk ? { id: 'hsSkipPr', label: t(bound ? 'su_nolink' : 'hsu_pr_skip'), onClick: () => setupGo(4, STEPS) }
        : undefined,
    next: {
      label: finBusy.value ? t('saving') : n === STEPS ? t('hx_go_heater') : t('next'),
      hidden: (n === 2 && wifiRow.tone !== 'ok') || (n === 3 && !prOk),
      link: n === STEPS && failed,
      primary: true,
      disabled: finBusy.value,
      onClick: async () => {
        if (n < STEPS) {
          setupGo(n + 1, STEPS);
          return;
        }
        finBusy.value = true;
        finMsg.value = '';
        try {
          await saveCfg({ device: { setup_done: true } });
          location.hash = '#heater';
        } catch (e) {
          finMsg.value = (e as Error).message;
        }
        finBusy.value = false;
      },
    },
  });
  /* steps: the printer step and the finish summary. */
  const steps: [WizardStep, WizardStep] = [
    {
      heading: { title: t('su3_title'), lead: t('hsu_pr_lead') },
      body: (
        <>
          {/* Connect is the primary action until the printer step is complete. Then Next takes the weight. */}
          <PrinterBind primary={!prOk} nextId="hsNext" onLive={() => (prLive.value = true)} codeHint={t('hp_bind_relay_h')} />
        </>
      ),
    },
    {
      heading: {
        title: t(done ? 'su4_title' : 'su4_title_bad'),
        lead: <>{failed ? <>{t('sum_lead_bad')} </> : null}{t('su4_open')} <HostLink />{W.connected && W.ip ? <> · <a class="mono" href={`http://${W.ip}/`}>{`http://${W.ip}/`}</a></> : null}</>,
      },
      body: (
        <>
          <div class="panel">
            <SumRow id="hsSumWifi" icon={wifi} label={t('wifi')} row={wifiRow} step={2} />
            <SumRow id="hsSumPr" icon={printer} label={t('printer')} row={prRow} step={3} />
            {/* The Auto row states a consequence of the printer row, so it has no dot and no button of its own. */}
            <SumRow id="hsSumAuto" icon={flame} label={t('hm_auto')} row={{ text: bound ? t('hsu_auto_ok') : t('hsu_auto_wait') }} step={3} />
          </div>
          {W.ap_on && W.connected
            ? (
              <div class="note info" style={{ 'margin-top': '16px' }}>
                <Icon i={infoIc} />
                <div><p>{t('ps_ap_p', W.ip)}</p></div>
              </div>
            )
            : null}
          <p class="msg bad" role="alert" style={{ 'margin-top': '12px' }}>{finMsg.value}</p>
        </>
      ),
    },
  ];
  return (
    <SetupWizard
      stepMark="pstep"
      labelledBy={() => 'h-hsetup'}
      language={{ titleId: 'h-hsetup', title: t('su1_title') }}
      wifi={{ title: t('su2_title'), lead: t('ps_wifi_lead') }}
      nextId="hsNext"
      nav={nav}
      steps={steps}
    />
  );
}
