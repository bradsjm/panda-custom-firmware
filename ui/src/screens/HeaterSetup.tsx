/* The first-use setup flow of a heater product. Steps: language, Wi-Fi, finish. It has no Home Assistant or printer step and saves
 * only Wi-Fi and setup_done. The shared wizard supplies the step frame, the language and Wi-Fi steps, and the navigation row; this
 * file supplies the finish step and the navigation rules. Owner: ui/src/screens. */
import type { JSX } from 'preact';
import { signal } from '@preact/signals';
import { t } from '../i18n';
import { deviceCfg, deviceState, screen } from '../store';
import { saveCfg } from '../api/http';
import { info as infoIc, wifi } from '../icons';
import { HostLink } from '../parts/HostLink';
import { Icon } from '../parts/Icon';
import { SetupWizard, setupGo, type WizardNav, type WizardStep } from '../parts/SetupWizard';

/* The step count of the heater wizard: language, Wi-Fi, and finish. */
const STEPS = 3;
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
      label: finBusy.value ? t('saving') : n === STEPS ? t('ps_finish') : n === 2 && !W.configured && !wifiSaved.value ? t('skip') : t('next'),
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
          location.hash = '#device';
        } catch (e) {
          finMsg.value = (e as Error).message;
        }
        finBusy.value = false;
      },
    },
  });
  /* steps: the one heater step, the finish summary. */
  const steps: [WizardStep] = [
    {
      heading: { title: t('su4_title'), lead: <>{t('su4_open')} <HostLink /></> },
      body: (
        <>
          <div class="panel">
            <div class="row"><Icon i={wifi} /><div class="grow">{t('wifi')}</div><span class="val">{W.connected ? W.ssid : c.wifi.ssid || t('wifi_none')}</span></div>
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
