// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The first-use setup flow of a heater product (UI contract 10). Steps: language, Wi-Fi, printer, finish. The shared wizard supplies the
 * step frame, the language and Wi-Fi steps, and the navigation row; this file supplies the printer step, the finish summary, and the
 * navigation rules. The finish saves setup_done and opens the Heater page. Owner: ui/src/screens. */
import type { JSX } from 'preact';
import { signal } from '@preact/signals';
import { t } from '../i18n';
import { deviceCfg, deviceState, heaterCfg, heaterState, screen } from '../store';
import { saveCfg } from '../api/http';
import { flame, info as infoIc, printer, wifi } from '../icons';
import { HeaterBind } from '../parts/HeaterBind';
import { HostLink } from '../parts/HostLink';
import { Icon } from '../parts/Icon';
import { SetupWizard, setupGo, type WizardNav, type WizardStep } from '../parts/SetupWizard';

/* The step count of the heater wizard: language, Wi-Fi, printer, and finish. */
const STEPS = 4;
/* True after the printer link became live in the printer step, so it offers Next. */
const prLive = signal(false);
/* True after a join reached the picked network, so the Wi-Fi step offers Next instead of Skip. */
const wifiSaved = signal(false);
/* True while the finish step saves setup_done. */
const finBusy = signal(false);
/* The error of the last finish save, or an empty string. */
const finMsg = signal('');

/* The setup page of a heater product. */
export function HeaterSetup(): JSX.Element | null {
  /* c, s: the core settings and state documents. */
  const c = deviceCfg.value, s = deviceState.value;
  if (!c || !s) return null;
  /* W: the Wi-Fi state. */
  const W = s.wifi;
  /* nav: the navigation of one setup step. The forward button reads Skip on an unconfigured Wi-Fi step and Finish on the last step,
   * which saves setup_done and opens the Settings page. */
  const nav = (n: number): WizardNav => ({
    next: {
      label: finBusy.value ? t('saving') : n === STEPS ? t('hx_go_heater') : n === 2 && !W.configured && !wifiSaved.value ? t('skip') : t('next'),
      primary: true,
      disabled: finBusy.value || (n === 3 && !prLive.value),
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
  /* hc, P: the heater settings and printer state; bound: a printer is bound. */
  const hc = heaterCfg.value, P = heaterState.value?.printer;
  const bound = !!hc && hc.source === 'bambu' && !!hc.printer.serial;
  /* steps: the printer step and the finish summary. */
  const steps: [WizardStep, WizardStep] = [
    {
      heading: { title: t('su3_title'), lead: t('hsu_pr_lead') },
      body: (
        <>
          {screen.value === 'setup' ? <HeaterBind onLive={() => (prLive.value = true)} /> : null}
          <p class="lnkrow" style={{ 'margin-top': '12px' }}><button type="button" class="lnk" onClick={() => setupGo(4, STEPS)}>{t('hsu_pr_skip')}</button></p>
        </>
      ),
    },
    {
      heading: { title: bound && W.connected ? t('su4_title') : t('hsu_sum_title'), lead: <>{t('su4_open')} <HostLink />{W.connected && W.ip ? <> · <a class="mono" href={`http://${W.ip}/`}>{`http://${W.ip}/`}</a></> : null}</> },
      body: (
        <>
          <div class="panel">
            <div class="row"><Icon i={wifi} /><div class="grow">{t('wifi')}</div><span class="val">{W.connected ? W.ssid : c.wifi.ssid || t('wifi_none')}</span></div>
            <div class="row"><Icon i={printer} /><div class="grow">{t('printer')}</div><span class="val">{!bound ? t('hp_empty_t') : P?.link === 'auth_failed' ? t('sum_code_bad') : P?.relay === 'follow' && P.relay_ip ? t('sum_bambu_via', hc?.printer.name ?? '', P.relay_ip) : t('sum_bambu', hc?.printer.name ?? '')}</span></div>
            <div class="row"><Icon i={flame} /><div class="grow">{t('hm_auto')}</div><span class="val">{bound ? t('hsu_auto_ok') : t('hsu_auto_wait')}</span></div>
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
      wifiMounted={screen.value === 'setup'}
      onJoined={() => (wifiSaved.value = true)}
      nextId="hsNext"
      nav={nav}
      steps={steps}
    />
  );
}
